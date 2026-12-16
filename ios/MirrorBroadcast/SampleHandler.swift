import CoreMedia
import ImageIO
import ReplayKit

/// Broadcast Upload Extension entry point. Capture -> encode -> send all run
/// here; the memory limit is 50 MB, so nothing keeps frames around.
final class SampleHandler: RPBroadcastSampleHandler {
    private let server = MirrorServer(port: MRP.port)
    private var encoder: VideoEncoder?

    override func broadcastStarted(withSetupInfo setupInfo: [String: NSObject]?) {
        let server = self.server
        let encoder = VideoEncoder(codec: .hevc) { packet, isKey in
            server.send(packet, isKey: isKey)
        }
        self.encoder = encoder
        server.onClientConnected = { [weak encoder] in encoder?.requestKeyFrame() }
        server.onFrameDropped = { [weak encoder] in encoder?.requestKeyFrame() }
        do {
            try server.start()
        } catch {
            finishBroadcastWithError(NSError(
                domain: "iPhoneMirror", code: 1,
                userInfo: [NSLocalizedDescriptionKey: "Port \(MRP.port) ochilmadi: \(error.localizedDescription)"]))
        }
    }

    override func broadcastPaused() {}

    override func broadcastResumed() {
        encoder?.requestKeyFrame()
    }

    override func broadcastFinished() {
        server.stop()
        encoder?.invalidate()
        encoder = nil
    }

    override func processSampleBuffer(_ sampleBuffer: CMSampleBuffer,
                                      with sampleBufferType: RPSampleBufferType) {
        // Audio comes in a later stage; nothing to encode without a viewer.
        guard sampleBufferType == .video, server.hasClient, let encoder,
              let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        var quarterTurns: UInt8 = 0
        if let value = CMGetAttachment(sampleBuffer,
                                       key: RPVideoSampleOrientationKey as CFString,
                                       attachmentModeOut: nil) as? NSNumber,
           let orientation = CGImagePropertyOrientation(rawValue: value.uint32Value) {
            switch orientation {
            case .right, .rightMirrored: quarterTurns = 1
            case .down, .downMirrored: quarterTurns = 2
            case .left, .leftMirrored: quarterTurns = 3
            default: quarterTurns = 0
            }
        }

        encoder.encode(pixelBuffer: pixelBuffer,
                       pts: CMSampleBufferGetPresentationTimeStamp(sampleBuffer),
                       orientation: quarterTurns)
    }
}
