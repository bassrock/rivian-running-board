import Compression
import CryptoKit
import Foundation

/// Minimal ZIP reader (stored and deflate entries, no ZIP64), enough for release bundles.
public enum ZipArchive {
    public enum Error: Swift.Error, Equatable, Sendable {
        case notAZip
        case unsupportedCompression(UInt16)
        case corrupt(String)
        case crcMismatch(String)
    }

    /// Returns all file entries keyed by name (directories skipped).
    public static func entries(_ data: [UInt8]) throws -> [String: [UInt8]] {
        guard data.count >= 22 else { throw Error.notAZip }
        // End of central directory: search backwards (comment ≤ 65535).
        var eocd = -1
        var i = data.count - 22
        let lowest = max(0, data.count - 22 - 65535)
        while i >= lowest {
            if data[i] == 0x50, data[i + 1] == 0x4B, data[i + 2] == 0x05, data[i + 3] == 0x06 { eocd = i; break }
            i -= 1
        }
        guard eocd >= 0 else { throw Error.notAZip }
        var r = ByteReader(Array(data[eocd..<(eocd + 22)]))
        try r.skip(10)
        let count = Int(try r.u16())
        _ = try r.u32() // cd size
        let cdOffset = Int(try r.u32())
        guard cdOffset < data.count else { throw Error.corrupt("central directory offset") }

        var out: [String: [UInt8]] = [:]
        var p = cdOffset
        for _ in 0..<count {
            guard p + 46 <= data.count else { throw Error.corrupt("central directory") }
            var h = ByteReader(Array(data[p..<(p + 46)]))
            guard try h.u32() == 0x0201_4B50 else { throw Error.corrupt("central header signature") }
            try h.skip(6)
            let method = try h.u16()
            try h.skip(4)
            let crc = try h.u32()
            let compSize = Int(try h.u32())
            let size = Int(try h.u32())
            let nameLen = Int(try h.u16()), extraLen = Int(try h.u16()), commentLen = Int(try h.u16())
            try h.skip(8)
            let localOffset = Int(try h.u32())
            guard p + 46 + nameLen <= data.count else { throw Error.corrupt("name") }
            let name = String(decoding: data[(p + 46)..<(p + 46 + nameLen)], as: UTF8.self)
            p += 46 + nameLen + extraLen + commentLen
            if name.hasSuffix("/") { continue }

            guard localOffset + 30 <= data.count else { throw Error.corrupt("local header") }
            var l = ByteReader(Array(data[localOffset..<(localOffset + 30)]))
            guard try l.u32() == 0x0403_4B50 else { throw Error.corrupt("local header signature") }
            try l.skip(22)
            let lName = Int(try l.u16()), lExtra = Int(try l.u16())
            let start = localOffset + 30 + lName + lExtra
            guard start + compSize <= data.count else { throw Error.corrupt("entry data") }
            let comp = Array(data[start..<(start + compSize)])
            let content: [UInt8]
            switch method {
            case 0: content = comp
            case 8: content = try inflate(comp, expectedSize: size)
            default: throw Error.unsupportedCompression(method)
            }
            guard content.count == size, CRC32.checksum(content) == crc else { throw Error.crcMismatch(name) }
            out[name] = content
        }
        return out
    }

    /// Raw DEFLATE (RFC 1951) via the Compression framework.
    static func inflate(_ input: [UInt8], expectedSize: Int) throws -> [UInt8] {
        if expectedSize == 0 { return [] }
        var dst = [UInt8](repeating: 0, count: expectedSize + 64)
        let n = dst.withUnsafeMutableBufferPointer { d in
            input.withUnsafeBufferPointer { s in
                compression_decode_buffer(d.baseAddress!, d.count, s.baseAddress!, s.count, nil, COMPRESSION_ZLIB)
            }
        }
        guard n == expectedSize else { throw Error.corrupt("inflate produced \(n) of \(expectedSize) B") }
        return Array(dst.prefix(n))
    }
}

public struct ReleaseManifest: Codable, Equatable, Sendable {
    public struct SlotFile: Codable, Equatable, Sendable {
        public var file: String
        public var size: Int
        public var sha256: String
    }
    public var version: String
    public var git: String
    public var hw_id: Int
    public var slots: [String: SlotFile]
}

public enum ReleaseBundleError: Error, Equatable, Sendable, CustomStringConvertible {
    case missingManifest
    case badManifest(String)
    case wrongHardware(Int)
    case missingSlot(Slot)
    case missingFile(String)
    case sizeMismatch(String)
    case hashMismatch(String)
    case versionMismatch(String)

    public var description: String {
        switch self {
        case .missingManifest: "manifest.json missing"
        case let .badManifest(m): "manifest.json: \(m)"
        case let .wrongHardware(h): "bundle is for hardware id \(h), not 3445"
        case let .missingSlot(s): "no image for slot \(s)"
        case let .missingFile(f): "\(f) missing from bundle"
        case let .sizeMismatch(f): "\(f): size differs from manifest"
        case let .hashMismatch(f): "\(f): SHA-256 differs from manifest"
        case let .versionMismatch(f): "\(f): descriptor version differs from manifest"
        }
    }
}

/// A firmware release: either a `wt-fw-<version>.zip` bundle with images for both slots, or a single `.bin`
/// (valid only when its descriptor slot equals the device's target slot).
public struct ReleaseBundle: Equatable, Sendable {
    public var version: FirmwareVersion
    public var gitDescription: String
    public var images: [Slot: FirmwareImage]

    public init(zip data: [UInt8]) throws {
        let files = try ZipArchive.entries(data)
        // Accept files at the root or inside a single top-level folder.
        func find(_ name: String) -> [UInt8]? {
            files[name] ?? files.first { $0.key.hasSuffix("/" + name) }?.value
        }
        guard let mjson = find("manifest.json") else { throw ReleaseBundleError.missingManifest }
        let manifest: ReleaseManifest
        do { manifest = try JSONDecoder().decode(ReleaseManifest.self, from: Data(mjson)) } catch {
            throw ReleaseBundleError.badManifest(String(describing: error))
        }
        guard manifest.hw_id == Int(DFU.hwID) else { throw ReleaseBundleError.wrongHardware(manifest.hw_id) }
        guard let v = FirmwareVersion(string: manifest.version) else { throw ReleaseBundleError.badManifest("version") }
        var images: [Slot: FirmwareImage] = [:]
        for slot in Slot.allCases {
            guard let entry = manifest.slots[slot.description] else { continue }
            guard let bin = find(entry.file) else { throw ReleaseBundleError.missingFile(entry.file) }
            guard bin.count == entry.size else { throw ReleaseBundleError.sizeMismatch(entry.file) }
            let digest = SHA256.hash(data: bin).map { String(format: "%02x", $0) }.joined()
            guard digest == entry.sha256.lowercased() else { throw ReleaseBundleError.hashMismatch(entry.file) }
            let img = try FirmwareImage(bytes: bin)
            try img.check(target: slot)
            guard img.descriptor.version == v else { throw ReleaseBundleError.versionMismatch(entry.file) }
            images[slot] = img
        }
        guard !images.isEmpty else { throw ReleaseBundleError.badManifest("no slots") }
        self.version = v
        self.gitDescription = manifest.git
        self.images = images
    }

    public init(bin data: [UInt8]) throws {
        let img = try FirmwareImage(bytes: data)
        guard let slot = img.descriptor.slot else { throw FirmwareImageError.wrongSlot(image: img.descriptor.rawSlot, target: .a) }
        self.version = img.descriptor.version
        self.gitDescription = String(format: "%08x", img.descriptor.git)
        self.images = [slot: img]
    }

    /// Detects ZIP vs raw binary by the "PK\x03\x04" signature.
    public init(fileData data: [UInt8]) throws {
        if data.starts(with: [0x50, 0x4B, 0x03, 0x04]) { try self.init(zip: data) } else { try self.init(bin: data) }
    }

    public func image(for slot: Slot) throws -> FirmwareImage {
        guard let i = images[slot] else { throw ReleaseBundleError.missingSlot(slot) }
        return i
    }
}
