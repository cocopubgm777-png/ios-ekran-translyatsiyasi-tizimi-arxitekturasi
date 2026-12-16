import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

/// Real-time hardware encoder: no B-frames, one frame in flight at most.
final class VideoEncoder {
    enum Codec: UInt8 { case hevc = 0, h264 = 1 }

    private(set) var codec: Codec
    var bitrate = 20_000_000          // bits/s, plenty for USB
    var frameRate = 60

    private let output: (_ packet: Data, _ isKey: Bool) -> Void
    private let lock = NSLock()
    private var session: VTCompressionSession?
    private var width: Int32 = 0
    private var height: Int32 = 0
    private var forceKey = true
    private var inFlight = 0
    private var frameId: UInt32 = 0
    private static let startCode: [UInt8] = [0, 0, 0, 1]

    init(codec: Codec = .hevc, output: @escaping (_ packet: Data, _ isKey: Bool) -> Void) {
        self.codec = codec
        self.output = output
    }

    deinit { invalidate() }

    func requestKeyFrame() {
        lock.lock(); forceKey = true; lock.unlock()
    }

    func invalidate() {
        lock.lock()
        let s = session
        session = nil
        lock.unlock()
        if let s { VTCompressionSessionInvalidate(s) }
    }

    func encode(pixelBuffer: CVPixelBuffer, pts: CMTime, orientation: UInt8) {
        let w = Int32(CVPixelBufferGetWidth(pixelBuffer))
        let h = Int32(CVPixelBufferGetHeight(pixelBuffer))

        lock.lock()
        if inFlight > 0 {            // encoder still busy: drop, never queue
            lock.unlock()
            return
        }
        lock.unlock()

        if session == nil || w != width || h != height {
            invalidate()
            createSession(width: w, height: h)
            requestKeyFrame()
        }
        guard let session else { return }

        lock.lock()
        inFlight += 1
        let key = forceKey
        forceKey = false
        frameId &+= 1
        let fid = frameId
        let codecByte = codec.rawValue
        lock.unlock()

        let captureUs = DispatchTime.now().uptimeNanoseconds / 1_000
        let props: CFDictionary? = key
            ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary
            : nil

        let status = VTCompressionSessionEncodeFrame(
            session,
            imageBuffer: pixelBuffer,
            presentationTimeStamp: pts,
            duration: .invalid,
            frameProperties: props,
            infoFlagsOut: nil
        ) { [weak self] status, _, sample in
            self?.handleOutput(status: status, sample: sample, frameId: fid,
                               codecByte: codecByte, orientation: orientation,
                               captureUs: captureUs)
        }

        if status != noErr {
            lock.lock(); inFlight -= 1; forceKey = true; lock.unlock()
        }
    }

    // MARK: - Session

    private func createSession(width w: Int32, height h: Int32) {
        width = w
        height = h
        if let s = makeSession(codec: codec, width: w, height: h) {
            session = s
            return
        }
        // HEVC unavailable for some reason: fall back to H.264.
        if codec == .hevc, let s = makeSession(codec: .h264, width: w, height: h) {
            codec = .h264
            session = s
        }
    }

    private func makeSession(codec: Codec, width w: Int32, height h: Int32) -> VTCompressionSession? {
        var spec: [CFString: Any] = [:]
        if codec == .h264 {
            spec[kVTVideoEncoderSpecification_EnableLowLatencyRateControl] = true
        }
        var created: VTCompressionSession?
        let status = VTCompressionSessionCreate(
            allocator: nil,
            width: w,
            height: h,
            codecType: codec == .hevc ? kCMVideoCodecType_HEVC : kCMVideoCodecType_H264,
            encoderSpecification: spec as CFDictionary,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: nil,
            refcon: nil,
            compressionSessionOut: &created
        )
        guard status == noErr, let s = created else { return nil }

        func set(_ key: CFString, _ value: CFTypeRef) {
            _ = VTSessionSetProperty(s, key: key, value: value)
        }
        set(kVTCompressionPropertyKey_RealTime, kCFBooleanTrue)
        set(kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse)
        set(kVTCompressionPropertyKey_ProfileLevel,
            codec == .hevc ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel)
        set(kVTCompressionPropertyKey_AverageBitRate, NSNumber(value: bitrate))
        // Cap bursts at 1.5x the average per second.
        set(kVTCompressionPropertyKey_DataRateLimits,
            [NSNumber(value: bitrate * 3 / 2 / 8), NSNumber(value: 1)] as CFArray)
        set(kVTCompressionPropertyKey_ExpectedFrameRate, NSNumber(value: frameRate))
        set(kVTCompressionPropertyKey_MaxKeyFrameInterval, NSNumber(value: frameRate * 10))
        set(kVTCompressionPropertyKey_MaxFrameDelayCount, NSNumber(value: 0))
        set(kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue)

        VTCompressionSessionPrepareToEncodeFrames(s)
        return s
    }

    // MARK: - Output

    private func handleOutput(status: OSStatus, sample: CMSampleBuffer?, frameId: UInt32,
                              codecByte: UInt8, orientation: UInt8, captureUs: UInt64) {
        defer { lock.lock(); inFlight -= 1; lock.unlock() }

        guard status == noErr, let sample, CMSampleBufferDataIsReady(sample),
              let block = CMSampleBufferGetDataBuffer(sample) else {
            requestKeyFrame()
            return
        }

        var isKey = true
        if let attachments = CMSampleBufferGetSampleAttachmentsArray(sample, createIfNecessary: false) as NSArray?,
           let dict = attachments.firstObject as? NSDictionary,
           let notSync = dict[kCMSampleAttachmentKey_NotSync] as? Bool {
            isKey = !notSync
        }

        var payload = Data()
        if isKey, let format = CMSampleBufferGetFormatDescription(sample) {
            appendParameterSets(format, codec: codecByte, to: &payload)
        }

        // AVCC (4-byte length prefixes) -> Annex-B (start codes).
        let total = CMBlockBufferGetDataLength(block)
        var bytes = [UInt8](repeating: 0, count: total)
        guard CMBlockBufferCopyDataBytes(block, atOffset: 0, dataLength: total,
                                         destination: &bytes) == kCMBlockBufferNoErr else {
            requestKeyFrame()
            return
        }
        payload.reserveCapacity(payload.count + total + 16)
        var offset = 0
        while offset + 4 <= total {
            let len = Int(bytes[offset]) << 24 | Int(bytes[offset + 1]) << 16
                    | Int(bytes[offset + 2]) << 8 | Int(bytes[offset + 3])
            offset += 4
            guard len > 0, offset + len <= total else { break }
            payload.append(contentsOf: Self.startCode)
            payload.append(contentsOf: bytes[offset..<(offset + len)])
            offset += len
        }

        let packet = MRP.makePacket(codec: codecByte, isKey: isKey, orientation: orientation,
                                    frameId: frameId, captureUs: captureUs, payload: payload)
        output(packet, isKey)
    }

    private func appendParameterSets(_ format: CMFormatDescription, codec: UInt8, to out: inout Data) {
        var count = 0
        if codec == Codec.hevc.rawValue {
            _ = CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                format, parameterSetIndex: 0, parameterSetPointerOut: nil,
                parameterSetSizeOut: nil, parameterSetCountOut: &count, nalUnitHeaderLengthOut: nil)
            for i in 0..<count {
                var ptr: UnsafePointer<UInt8>?
                var size = 0
                if CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                    format, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                    parameterSetSizeOut: &size, parameterSetCountOut: nil,
                    nalUnitHeaderLengthOut: nil) == noErr, let ptr {
                    out.append(contentsOf: Self.startCode)
                    out.append(ptr, count: size)
                }
            }
        } else {
            _ = CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                format, parameterSetIndex: 0, parameterSetPointerOut: nil,
                parameterSetSizeOut: nil, parameterSetCountOut: &count, nalUnitHeaderLengthOut: nil)
            for i in 0..<count {
                var ptr: UnsafePointer<UInt8>?
                var size = 0
                if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    format, parameterSetIndex: i, parameterSetPointerOut: &ptr,
                    parameterSetSizeOut: &size, parameterSetCountOut: nil,
                    nalUnitHeaderLengthOut: nil) == noErr, let ptr {
                    out.append(contentsOf: Self.startCode)
                    out.append(ptr, count: size)
                }
            }
        }
    }
}
