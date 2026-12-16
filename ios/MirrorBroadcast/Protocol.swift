import Foundation

/// MRP/1 video packet framing (prototype, USB/TCP).
///
/// Every encoded frame is sent as one 24-byte header followed by the Annex-B
/// payload. All integers are little-endian (both ends are little-endian CPUs).
///
/// | offset | size | field                                             |
/// |--------|------|---------------------------------------------------|
/// | 0      | 4    | magic "MRP1"                                      |
/// | 4      | 1    | version (1)                                       |
/// | 5      | 1    | codec: 0 = HEVC, 1 = H.264                        |
/// | 6      | 1    | flags: bit0 = keyframe                            |
/// | 7      | 1    | orientation: clockwise quarter turns (0...3)      |
/// | 8      | 4    | frame id                                          |
/// | 12     | 8    | capture timestamp, microseconds (device uptime)   |
/// | 20     | 4    | payload length in bytes                           |
enum MRP {
    static let headerSize = 24
    static let port: UInt16 = 47800

    static func makePacket(codec: UInt8, isKey: Bool, orientation: UInt8,
                           frameId: UInt32, captureUs: UInt64, payload: Data) -> Data {
        var out = Data(capacity: headerSize + payload.count)
        out.append(contentsOf: [0x4D, 0x52, 0x50, 0x31]) // "MRP1"
        out.append(1)
        out.append(codec)
        out.append(isKey ? 1 : 0)
        out.append(orientation)
        appendLE(&out, frameId)
        appendLE(&out, captureUs)
        appendLE(&out, UInt32(payload.count))
        out.append(payload)
        return out
    }

    private static func appendLE<T: FixedWidthInteger>(_ data: inout Data, _ value: T) {
        withUnsafeBytes(of: value.littleEndian) { data.append(contentsOf: $0) }
    }
}
