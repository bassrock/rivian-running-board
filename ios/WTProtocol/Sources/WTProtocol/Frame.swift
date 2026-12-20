import Foundation

/// One protocol frame: `type | seq | payload | tag[4] | crc16` (spec section 2).
public struct Frame: Equatable, Sendable {
    public static let maxPayload = 136
    public static let minRaw = 8
    public static let maxRaw = 144
    public static let zeroTag: [UInt8] = [0, 0, 0, 0]

    public var type: UInt8
    public var seq: UInt8
    public var payload: [UInt8]
    public var tag: [UInt8]

    public init(type: UInt8, seq: UInt8, payload: [UInt8], tag: [UInt8] = Frame.zeroTag) {
        precondition(tag.count == 4, "tag must be 4 bytes")
        self.type = type
        self.seq = seq
        self.payload = payload
        self.tag = tag
    }

    public var isZeroTag: Bool { tag == Frame.zeroTag }

    /// `type..tag` followed by CRC16 (LE). Throws if the payload is too long.
    public func raw() throws -> [UInt8] {
        guard payload.count <= Frame.maxPayload else { throw ProtocolError.payloadTooLong(payload.count) }
        var b: [UInt8] = [type, seq]
        b.append(contentsOf: payload)
        b.append(contentsOf: tag)
        let crc = CRC16.ccittFalse(b)
        b.append(UInt8(truncatingIfNeeded: crc))
        b.append(UInt8(truncatingIfNeeded: crc >> 8))
        return b
    }

    /// COBS(raw) followed by the 0x00 delimiter.
    public func wire() throws -> [UInt8] {
        var w = COBS.encode(try raw())
        w.append(0)
        return w
    }

    /// Parses a decoded raw frame: length bounds 8..144, then CRC.
    public static func parse(raw: [UInt8]) throws -> Frame {
        guard raw.count >= minRaw, raw.count <= maxRaw else { throw ProtocolError.badLength("raw frame \(raw.count) B") }
        let body = raw[0..<(raw.count - 2)]
        let crc = UInt16(raw[raw.count - 2]) | UInt16(raw[raw.count - 1]) << 8
        guard CRC16.ccittFalse(body) == crc else { throw ProtocolError.badCRC }
        let tagStart = raw.count - 6
        return Frame(type: raw[0], seq: raw[1], payload: Array(raw[2..<tagStart]), tag: Array(raw[tagStart..<(tagStart + 4)]))
    }

    /// Parses one COBS-encoded block (without the delimiter).
    public static func parse(cobs: [UInt8]) throws -> Frame {
        try parse(raw: try COBS.decode(cobs))
    }
}

/// Stream reassembler: feed arbitrary chunks, get complete frames. Bad frames are dropped and counted.
public struct FrameDecoder: Sendable {
    /// Largest encoded block we buffer before discarding (wire ≤ 146 incl. delimiter).
    public static let maxEncoded = 160

    private var buffer: [UInt8] = []
    private var overflowed = false
    public private(set) var droppedFrames = 0

    public init() {}

    public mutating func reset() {
        buffer.removeAll(keepingCapacity: true)
        overflowed = false
    }

    public mutating func feed<S: Sequence>(_ bytes: S) -> [Frame] where S.Element == UInt8 {
        var frames: [Frame] = []
        for b in bytes {
            if b == 0 {
                if overflowed {
                    droppedFrames += 1
                } else if !buffer.isEmpty {
                    if let f = try? Frame.parse(cobs: buffer) { frames.append(f) } else { droppedFrames += 1 }
                }
                buffer.removeAll(keepingCapacity: true)
                overflowed = false
            } else if !overflowed {
                buffer.append(b)
                if buffer.count > FrameDecoder.maxEncoded {
                    overflowed = true
                    buffer.removeAll(keepingCapacity: true)
                }
            }
        }
        return frames
    }
}
