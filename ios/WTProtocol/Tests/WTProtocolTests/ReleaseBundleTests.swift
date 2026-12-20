import Compression
import CryptoKit
import Foundation
import Testing
@testable import WTProtocol

/// Minimal ZIP writer for tests (stored or raw-deflate entries).
enum TestZip {
    static func deflate(_ input: [UInt8]) -> [UInt8] {
        var dst = [UInt8](repeating: 0, count: input.count + 1024)
        let n = dst.withUnsafeMutableBufferPointer { d in
            input.withUnsafeBufferPointer { s in
                compression_encode_buffer(d.baseAddress!, d.count, s.baseAddress!, s.count, nil, COMPRESSION_ZLIB)
            }
        }
        return Array(dst.prefix(n))
    }

    static func make(_ files: [(String, [UInt8])], deflated: Bool) -> [UInt8] {
        var out: [UInt8] = []
        var central: [UInt8] = []
        for (name, content) in files {
            let comp = deflated ? deflate(content) : content
            let method: UInt16 = deflated ? 8 : 0
            let crc = CRC32.checksum(content)
            let offset = UInt32(out.count)
            var l = ByteWriter()
            l.u32(0x0403_4B50); l.u16(20); l.u16(0); l.u16(method); l.u16(0); l.u16(0)
            l.u32(crc); l.u32(UInt32(comp.count)); l.u32(UInt32(content.count))
            l.u16(UInt16(name.utf8.count)); l.u16(0); l.raw(Array(name.utf8))
            out += l.bytes + comp
            var c = ByteWriter()
            c.u32(0x0201_4B50); c.u16(20); c.u16(20); c.u16(0); c.u16(method); c.u16(0); c.u16(0)
            c.u32(crc); c.u32(UInt32(comp.count)); c.u32(UInt32(content.count))
            c.u16(UInt16(name.utf8.count)); c.u16(0); c.u16(0); c.u16(0); c.u16(0); c.u32(0); c.u32(offset)
            c.raw(Array(name.utf8))
            central += c.bytes
        }
        let cdOffset = UInt32(out.count)
        out += central
        var e = ByteWriter()
        e.u32(0x0605_4B50); e.u16(0); e.u16(0); e.u16(UInt16(files.count)); e.u16(UInt16(files.count))
        e.u32(UInt32(central.count)); e.u32(cdOffset); e.u16(0)
        return out + e.bytes
    }

    static func image(slot: Slot, version: FirmwareVersion, size: Int) -> [UInt8] {
        var b = (0..<size).map { UInt8(truncatingIfNeeded: $0 &* 7 &+ Int(slot.rawValue)) }
        b.replaceSubrange(0x200..<0x220, with: ImageDescriptor(slot: slot, version: version, git: 0x1234, size: UInt32(size)).encode())
        return b
    }

    static func sha(_ b: [UInt8]) -> String { SHA256.hash(data: b).map { String(format: "%02x", $0) }.joined() }

    static func bundle(version: String = "0.2.0", deflated: Bool = true, tamper: Bool = false, hwID: Int = 3445) -> [UInt8] {
        let v = FirmwareVersion(string: version)!
        let a = image(slot: .a, version: v, size: 4000)
        let b = image(slot: .b, version: v, size: 4100)
        let manifest = """
        {"version": "\(version)", "git": "abc1234", "hw_id": \(hwID),
         "slots": {"A": {"file": "app_slotA.bin", "size": \(a.count), "sha256": "\(sha(a))"},
                   "B": {"file": "app_slotB.bin", "size": \(b.count), "sha256": "\(tamper ? String(repeating: "0", count: 64) : sha(b))"}}}
        """
        return make([("manifest.json", Array(manifest.utf8)), ("app_slotA.bin", a), ("app_slotB.bin", b)], deflated: deflated)
    }
}

@Suite struct ReleaseBundleTests {
    @Test(arguments: [true, false]) func parsesBundle(deflated: Bool) throws {
        let r = try ReleaseBundle(fileData: TestZip.bundle(deflated: deflated))
        #expect(r.version.description == "0.2.0")
        #expect(r.gitDescription == "abc1234")
        #expect(try r.image(for: .a).size == 4000)
        #expect(try r.image(for: .b).descriptor.slot == .b)
    }

    @Test func zipEntries() throws {
        let content = Array(String(repeating: "hello running boards ", count: 200).utf8)
        let z = TestZip.make([("a.txt", content), ("dir/", []), ("b.bin", [0, 1, 2])], deflated: true)
        let e = try ZipArchive.entries(z)
        #expect(e["a.txt"] == content)
        #expect(e["b.bin"] == [0, 1, 2])
        #expect(e["dir/"] == nil)
        #expect(throws: ZipArchive.Error.notAZip) { try ZipArchive.entries([1, 2, 3]) }
    }

    @Test func rejectsHashMismatch() {
        #expect(throws: ReleaseBundleError.hashMismatch("app_slotB.bin")) { try ReleaseBundle(fileData: TestZip.bundle(tamper: true)) }
    }

    @Test func rejectsOtherHardware() {
        #expect(throws: ReleaseBundleError.wrongHardware(1)) { try ReleaseBundle(fileData: TestZip.bundle(hwID: 1)) }
    }

    @Test func singleBin() throws {
        let raw = TestZip.image(slot: .a, version: .init(major: 0, minor: 3, patch: 0), size: 2000)
        let r = try ReleaseBundle(fileData: raw)
        #expect(r.images.keys.sorted { $0.rawValue < $1.rawValue } == [.a])
        #expect(throws: ReleaseBundleError.missingSlot(.b)) { try r.image(for: .b) }
    }
}
