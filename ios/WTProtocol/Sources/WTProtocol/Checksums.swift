import Foundation

/// CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, no xorout. Check("123456789") = 0x29B1.
public enum CRC16 {
    private static let table: [UInt16] = (0..<256).map { i -> UInt16 in
        var c = UInt16(i) << 8
        for _ in 0..<8 { c = (c & 0x8000) != 0 ? (c << 1) ^ 0x1021 : c << 1 }
        return c
    }

    public static func ccittFalse<S: Sequence>(_ data: S, initial: UInt16 = 0xFFFF) -> UInt16 where S.Element == UInt8 {
        var crc = initial
        for b in data { crc = (crc << 8) ^ table[Int(UInt8(truncatingIfNeeded: crc >> 8) ^ b)] }
        return crc
    }
}

/// CRC-32/ISO-HDLC (zlib crc32): reflected, poly 0xEDB88320, init and xorout 0xFFFFFFFF. Check = 0xCBF43926.
public enum CRC32 {
    private static let table: [UInt32] = (0..<256).map { i -> UInt32 in
        var c = UInt32(i)
        for _ in 0..<8 { c = (c & 1) != 0 ? 0xEDB8_8320 ^ (c >> 1) : c >> 1 }
        return c
    }

    public static func checksum<S: Sequence>(_ data: S) -> UInt32 where S.Element == UInt8 {
        var crc: UInt32 = 0xFFFF_FFFF
        for b in data { crc = table[Int(UInt8(truncatingIfNeeded: crc) ^ b)] ^ (crc >> 8) }
        return crc ^ 0xFFFF_FFFF
    }
}

/// Rivian CAN CRC-8 (poly 0x1D, init 0, no xorout) over [id lo, id hi, data[1...]]; stored in data[0].
/// Used only for display/diagnostics on the CAN tools screen.
public enum RivianCRC8 {
    public static func compute(id: UInt16, data: [UInt8]) -> UInt8 {
        var crc: UInt8 = 0
        let input = [UInt8(truncatingIfNeeded: id), UInt8(truncatingIfNeeded: id >> 8)] + data.dropFirst()
        for b in input {
            crc ^= b
            for _ in 0..<8 { crc = (crc & 0x80) != 0 ? (crc << 1) ^ 0x1D : crc << 1 }
        }
        return crc
    }
}
