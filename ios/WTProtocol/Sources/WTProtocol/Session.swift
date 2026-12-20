import CryptoKit
import Foundation

public enum HMACSHA256 {
    public static func mac(key: [UInt8], _ message: [UInt8]) -> [UInt8] {
        Array(HMAC<SHA256>.authenticationCode(for: message, using: SymmetricKey(data: key)))
    }

    /// Incremental HMAC for large inputs (firmware image tag).
    public static func mac<S: Sequence>(key: [UInt8], chunks: S) -> [UInt8] where S.Element == [UInt8] {
        var h = HMAC<SHA256>(key: SymmetricKey(data: key))
        for c in chunks { h.update(data: c) }
        return Array(h.finalize())
    }
}

/// Which side sends a frame; the byte is mixed into every tag.
public enum Direction: UInt8, Sendable {
    case client = 0x43 // 'C'
    case device = 0x44 // 'D'

    public var opposite: Direction { self == .client ? .device : .client }
}

/// A 16-byte device key `K`.
public struct DeviceKey: Equatable, Hashable, Sendable {
    public let bytes: [UInt8]

    public init?(bytes: [UInt8]) {
        guard bytes.count == 16 else { return nil }
        self.bytes = bytes
    }

    /// Accepts 32 hex characters (whitespace, ':' and '-' ignored).
    public init?(hex: String) {
        guard let b = [UInt8](hex: hex), b.count == 16 else { return nil }
        self.bytes = b
    }

    public var hex: String { bytes.hex }
}

/// Result of checking an incoming frame against the session.
public enum TagCheck: Equatable, Sendable {
    case accepted(counter: UInt32)
    case zeroTag
    case rejected
}

/// Per-session HMAC tagging state for one endpoint (spec section 3).
public struct SessionCrypto: Sendable {
    public static let window: UInt32 = 16

    public let sessionKey: [UInt8]
    public let localDirection: Direction
    /// Counter used for the last tagged frame sent (0 = none yet).
    public private(set) var txCounter: UInt32 = 0
    /// Counter of the last accepted incoming frame.
    public private(set) var lastRx: UInt32 = 0

    public init(sessionKey: [UInt8], localDirection: Direction) {
        self.sessionKey = sessionKey
        self.localDirection = localDirection
    }

    /// `Ks = HMAC-SHA256(K, "s" | cn | dn)`.
    public static func deriveSessionKey(key: DeviceKey, clientNonce cn: [UInt8], deviceNonce dn: [UInt8]) -> [UInt8] {
        HMACSHA256.mac(key: key.bytes, [0x73] + cn + dn)
    }

    public init(key: DeviceKey, clientNonce: [UInt8], deviceNonce: [UInt8], localDirection: Direction) {
        self.init(sessionKey: Self.deriveSessionKey(key: key, clientNonce: clientNonce, deviceNonce: deviceNonce),
                  localDirection: localDirection)
    }

    /// `HMAC-SHA256(Ks, dir | ctr:u32 LE | type | seq | payload)[0:4]`.
    public static func tag(sessionKey: [UInt8], direction: Direction, counter: UInt32,
                           type: UInt8, seq: UInt8, payload: [UInt8]) -> [UInt8] {
        var w = ByteWriter()
        w.u8(direction.rawValue)
        w.u32(counter)
        w.u8(type)
        w.u8(seq)
        w.raw(payload)
        return Array(HMACSHA256.mac(key: sessionKey, w.bytes).prefix(4))
    }

    /// Tags a frame with the next send counter (each call, retransmissions included, consumes one).
    public mutating func seal(type: UInt8, seq: UInt8, payload: [UInt8]) -> Frame {
        txCounter &+= 1
        let t = Self.tag(sessionKey: sessionKey, direction: localDirection, counter: txCounter,
                         type: type, seq: seq, payload: payload)
        return Frame(type: type, seq: seq, payload: payload, tag: t)
    }

    /// Accepts counters `lastRx+1 ... lastRx+16`; on success advances `lastRx`.
    public mutating func open(_ frame: Frame) -> TagCheck {
        if frame.isZeroTag { return .zeroTag }
        let dir = localDirection.opposite
        for d in 1...Self.window {
            let ctr = lastRx &+ d
            let expect = Self.tag(sessionKey: sessionKey, direction: dir, counter: ctr,
                                  type: frame.type, seq: frame.seq, payload: frame.payload)
            if expect == frame.tag {
                lastRx = ctr
                return .accepted(counter: ctr)
            }
        }
        return .rejected
    }
}
