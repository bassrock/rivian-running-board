import Foundation

/// Errors raised while decoding wire data.
public enum ProtocolError: Error, Equatable, Sendable {
    case truncated(needed: Int, available: Int)
    case badLength(String)
    case badValue(String)
    case badCOBS
    case badCRC
    case payloadTooLong(Int)
    case unknownType(UInt8)
}

/// Little-endian byte builder.
public struct ByteWriter: Sendable {
    public private(set) var bytes: [UInt8] = []

    public init() {}

    public mutating func u8(_ v: UInt8) { bytes.append(v) }
    public mutating func i8(_ v: Int8) { bytes.append(UInt8(bitPattern: v)) }
    public mutating func bool(_ v: Bool) { bytes.append(v ? 1 : 0) }
    public mutating func u16(_ v: UInt16) {
        bytes.append(UInt8(truncatingIfNeeded: v))
        bytes.append(UInt8(truncatingIfNeeded: v >> 8))
    }
    public mutating func u32(_ v: UInt32) {
        for i in 0..<4 { bytes.append(UInt8(truncatingIfNeeded: v >> (8 * UInt32(i)))) }
    }
    public mutating func raw(_ b: [UInt8]) { bytes.append(contentsOf: b) }
    /// Writes exactly `count` bytes: `b` truncated or padded with `pad`.
    public mutating func fixed(_ b: [UInt8], count: Int, pad: UInt8 = 0) {
        let n = min(b.count, count)
        bytes.append(contentsOf: b.prefix(n))
        if n < count { bytes.append(contentsOf: repeatElement(pad, count: count - n)) }
    }
    public mutating func zeros(_ count: Int) { bytes.append(contentsOf: repeatElement(0, count: count)) }
}

/// Little-endian byte reader. Reading past the end throws `ProtocolError.truncated`.
public struct ByteReader: Sendable {
    public let bytes: [UInt8]
    public private(set) var offset: Int = 0

    public init(_ bytes: [UInt8]) { self.bytes = bytes }

    public var remaining: Int { bytes.count - offset }

    private mutating func need(_ n: Int) throws {
        if remaining < n { throw ProtocolError.truncated(needed: offset + n, available: bytes.count) }
    }
    public mutating func u8() throws -> UInt8 {
        try need(1); defer { offset += 1 }
        return bytes[offset]
    }
    public mutating func i8() throws -> Int8 { Int8(bitPattern: try u8()) }
    public mutating func bool() throws -> Bool { try u8() != 0 }
    public mutating func u16() throws -> UInt16 {
        try need(2); defer { offset += 2 }
        return UInt16(bytes[offset]) | UInt16(bytes[offset + 1]) << 8
    }
    public mutating func u32() throws -> UInt32 {
        try need(4); defer { offset += 4 }
        var v: UInt32 = 0
        for i in 0..<4 { v |= UInt32(bytes[offset + i]) << (8 * UInt32(i)) }
        return v
    }
    public mutating func raw(_ n: Int) throws -> [UInt8] {
        try need(n); defer { offset += n }
        return Array(bytes[offset..<(offset + n)])
    }
    public mutating func rest() -> [UInt8] {
        defer { offset = bytes.count }
        return Array(bytes[offset...])
    }
    public mutating func skip(_ n: Int) throws { try need(n); offset += n }
}

public extension Array where Element == UInt8 {
    var hex: String { map { String(format: "%02x", $0) }.joined() }

    /// Parses hex, ignoring whitespace, ':' and '-'. Returns nil on odd length or bad digits.
    init?(hex: String) {
        let clean = hex.filter { !$0.isWhitespace && $0 != ":" && $0 != "-" }
        guard clean.count % 2 == 0 else { return nil }
        var out: [UInt8] = []
        out.reserveCapacity(clean.count / 2)
        var it = clean.makeIterator()
        while let a = it.next(), let b = it.next() {
            guard let v = UInt8(String([a, b]), radix: 16) else { return nil }
            out.append(v)
        }
        self = out
    }
}

/// Decodes a fixed, NUL-padded ASCII field.
func nulPaddedString(_ b: [UInt8]) -> String {
    let trimmed = b.prefix { $0 != 0 }
    return String(decoding: trimmed, as: UTF8.self)
}
