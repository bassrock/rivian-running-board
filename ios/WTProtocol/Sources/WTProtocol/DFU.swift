import Foundation

public enum DFU {
    public static let pageSize = 1024
    public static let fragmentSize = 128
    public static let fragmentsPerPage = 8
    public static let maxPages = 50
    public static let maxImage = 51200
    public static let minImage = 0x220
    public static let descriptorOffset = 0x200
    public static let descriptorMagic: UInt32 = 0x4D49_5457 // 'WTIM'
    public static let hwID: UInt16 = 0x0D75
    public static let maxPageCRCsPerRequest = 32
}

/// Image descriptor at image offset 0x200 (32 B).
public struct ImageDescriptor: Equatable, Sendable {
    public var magic: UInt32
    public var hwID: UInt16
    public var rawSlot: UInt8
    public var version: FirmwareVersion
    public var git: UInt32
    public var size: UInt32

    public var slot: Slot? { Slot(rawValue: rawSlot) }

    public init(magic: UInt32 = DFU.descriptorMagic, hwID: UInt16 = DFU.hwID, slot: Slot, version: FirmwareVersion,
                git: UInt32, size: UInt32) {
        self.magic = magic; self.hwID = hwID; self.rawSlot = slot.rawValue; self.version = version; self.git = git; self.size = size
    }

    public init(image: [UInt8]) throws {
        guard image.count >= DFU.descriptorOffset + 32 else { throw ProtocolError.badLength("image too small for descriptor") }
        var r = ByteReader(Array(image[DFU.descriptorOffset..<(DFU.descriptorOffset + 32)]))
        magic = try r.u32(); hwID = try r.u16(); rawSlot = try r.u8(); _ = try r.u8()
        version = FirmwareVersion(raw: try r.u32()); git = try r.u32(); size = try r.u32()
    }

    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u32(magic); w.u16(hwID); w.u8(rawSlot); w.u8(0); w.u32(version.raw); w.u32(git); w.u32(size); w.zeros(12)
        return w.bytes
    }
}

public enum FirmwareImageError: Error, Equatable, Sendable, CustomStringConvertible {
    case badSize(Int)
    case badMagic
    case wrongHardware(UInt16)
    case sizeMismatch(descriptor: UInt32, actual: Int)
    case wrongSlot(image: UInt8, target: Slot)

    public var description: String {
        switch self {
        case let .badSize(n): "image size \(n) B is outside \(DFU.minImage)…\(DFU.maxImage)"
        case .badMagic: "no 'WTIM' descriptor at 0x200"
        case let .wrongHardware(h): String(format: "hardware id 0x%04X is not 0x0D75", h)
        case let .sizeMismatch(d, a): "descriptor size \(d) ≠ file size \(a)"
        case let .wrongSlot(i, t): "image is built for slot \(i == 0 ? "A" : i == 1 ? "B" : "?"), target is \(t)"
        }
    }
}

/// A slot image ready for transfer: page splitting, page CRCs, fragments, HMAC tag.
public struct FirmwareImage: Equatable, Sendable {
    public let bytes: [UInt8]
    public let descriptor: ImageDescriptor

    /// Validates the descriptor the same way FINISH will (magic, hw id, size range, size field).
    public init(bytes: [UInt8]) throws {
        guard (DFU.minImage...DFU.maxImage).contains(bytes.count) else { throw FirmwareImageError.badSize(bytes.count) }
        let d = try ImageDescriptor(image: bytes)
        guard d.magic == DFU.descriptorMagic else { throw FirmwareImageError.badMagic }
        guard d.hwID == DFU.hwID else { throw FirmwareImageError.wrongHardware(d.hwID) }
        guard Int(d.size) == bytes.count else { throw FirmwareImageError.sizeMismatch(descriptor: d.size, actual: bytes.count) }
        self.bytes = bytes
        self.descriptor = d
    }

    public func check(target: Slot) throws {
        guard descriptor.rawSlot == target.rawValue else { throw FirmwareImageError.wrongSlot(image: descriptor.rawSlot, target: target) }
    }

    public var size: Int { bytes.count }
    public var pageCount: Int { (bytes.count + DFU.pageSize - 1) / DFU.pageSize }

    /// Page `i`, padded with 0xFF to 1024 B.
    public func page(_ i: Int) -> [UInt8] {
        let start = i * DFU.pageSize
        let end = min(start + DFU.pageSize, bytes.count)
        var p = Array(bytes[start..<end])
        if p.count < DFU.pageSize { p.append(contentsOf: repeatElement(0xFF, count: DFU.pageSize - p.count)) }
        return p
    }

    public func pageCRC(_ i: Int) -> UInt32 { CRC32.checksum(page(i)) }

    public var pageCRCs: [UInt32] { (0..<pageCount).map(pageCRC) }

    /// The 8 DATA requests for page `i`.
    public func fragments(page i: Int) -> [Request] {
        let p = page(i)
        return (0..<DFU.fragmentsPerPage).map { f in
            .data(page: UInt16(i), frag: UInt8(f), bytes: Array(p[(f * DFU.fragmentSize)..<((f + 1) * DFU.fragmentSize)]))
        }
    }

    /// `HMAC-SHA256(K, image[0:size])` for FINISH.
    public func tag(key: DeviceKey) -> [UInt8] { HMACSHA256.mac(key: key.bytes, bytes) }

    /// Pages whose device CRC differs from ours (resume = skip identical pages).
    public func pagesToSend(deviceCRCs: [UInt32]) -> [Int] {
        (0..<pageCount).filter { i in i >= deviceCRCs.count || deviceCRCs[i] != pageCRC(i) }
    }

    /// PAGE_CRCS requests covering pages 0..pageCount-1 (≤ 32 per request).
    public var pageCRCRequests: [Request] {
        stride(from: 0, to: pageCount, by: DFU.maxPageCRCsPerRequest).map { first in
            .pageCRCs(first: UInt16(first), count: UInt8(min(DFU.maxPageCRCsPerRequest, pageCount - first)))
        }
    }
}
