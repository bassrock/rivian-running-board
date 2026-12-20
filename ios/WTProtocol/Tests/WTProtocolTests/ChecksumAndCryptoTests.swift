import Testing
@testable import WTProtocol

@Suite struct ChecksumTests {
    let check = Array("123456789".utf8)

    @Test func crc16CheckValue() { #expect(CRC16.ccittFalse(check) == 0x29B1) }
    @Test func crc16Empty() { #expect(CRC16.ccittFalse([UInt8]()) == 0xFFFF) }
    @Test func crc32CheckValue() { #expect(CRC32.checksum(check) == 0xCBF4_3926) }
    @Test func crc32Empty() { #expect(CRC32.checksum([UInt8]()) == 0) }
    @Test func crc32AllFF1K() {
        // zlib.crc32(b'\xff' * 1024) — a blank flash page.
        #expect(CRC32.checksum([UInt8](repeating: 0xFF, count: 1024)) == 0xB83A_FFF4)
    }

    @Test func rivianCRC8KnownFrame() {
        // CRC-8 poly 0x1D init 0 over [id lo, id hi, data[1...]] — checked against a bitwise reference.
        func reference(_ bytes: [UInt8]) -> UInt8 {
            var crc: UInt16 = 0
            for b in bytes {
                crc ^= UInt16(b)
                for _ in 0..<8 { crc = (crc & 0x80) != 0 ? ((crc << 1) ^ 0x1D) & 0xFF : (crc << 1) & 0xFF }
            }
            return UInt8(crc)
        }
        let data: [UInt8] = [0x00, 0x03, 0xAA, 0x00, 0x00]
        #expect(RivianCRC8.compute(id: 0x245, data: data) == reference([0x45, 0x02, 0x03, 0xAA, 0x00, 0x00]))
    }
}

@Suite struct HMACTests {
    // RFC 4231 test vectors for HMAC-SHA256.
    @Test func case1() {
        let key = [UInt8](repeating: 0x0B, count: 20)
        #expect(HMACSHA256.mac(key: key, Array("Hi There".utf8)).hex
            == "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7")
    }

    @Test func case2() {
        #expect(HMACSHA256.mac(key: Array("Jefe".utf8), Array("what do ya want for nothing?".utf8)).hex
            == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843")
    }

    @Test func case3() {
        let key = [UInt8](repeating: 0xAA, count: 20)
        let data = [UInt8](repeating: 0xDD, count: 50)
        #expect(HMACSHA256.mac(key: key, data).hex
            == "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe")
    }

    @Test func case4() {
        let key = [UInt8](1...25)
        let data = [UInt8](repeating: 0xCD, count: 50)
        #expect(HMACSHA256.mac(key: key, data).hex
            == "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b")
    }

    @Test func case5Truncated() {
        let key = [UInt8](repeating: 0x0C, count: 20)
        #expect(HMACSHA256.mac(key: key, Array("Test With Truncation".utf8)).prefix(16).map { $0 }.hex
            == "a3b6167473100ee06e0c796c2955552b")
    }

    @Test func case6LargeKey() {
        let key = [UInt8](repeating: 0xAA, count: 131)
        #expect(HMACSHA256.mac(key: key, Array("Test Using Larger Than Block-Size Key - Hash Key First".utf8)).hex
            == "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54")
    }

    @Test func case7LargeKeyAndData() {
        let key = [UInt8](repeating: 0xAA, count: 131)
        let msg = "This is a test using a larger than block-size key and a larger than block-size data. The key needs to be hashed before being used by the HMAC algorithm."
        #expect(HMACSHA256.mac(key: key, Array(msg.utf8)).hex
            == "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2")
    }

    @Test func incrementalMatchesOneShot() {
        let key = [UInt8](repeating: 7, count: 16)
        let data = (0..<5000).map { UInt8(truncatingIfNeeded: $0 * 31) }
        let chunks = stride(from: 0, to: data.count, by: 777).map { Array(data[$0..<min($0 + 777, data.count)]) }
        #expect(HMACSHA256.mac(key: key, chunks: chunks) == HMACSHA256.mac(key: key, data))
    }

    @Test func deviceKeyParsing() {
        #expect(DeviceKey(hex: "000102030405060708090a0b0c0d0e0f")?.bytes == Array(0...15))
        #expect(DeviceKey(hex: "00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F") != nil)
        #expect(DeviceKey(hex: "00:01:02:03:04:05:06:07:08:09:0a:0b:0c:0d:0e:0f") != nil)
        #expect(DeviceKey(hex: "000102") == nil)
        #expect(DeviceKey(hex: "zz0102030405060708090a0b0c0d0e0f") == nil)
        #expect(DeviceKey(hex: "000102030405060708090a0b0c0d0e0f00") == nil)
    }
}

@Suite struct COBSTests {
    func roundTrip(_ raw: [UInt8], _ encoded: [UInt8], sourceLocation: SourceLocation = #_sourceLocation) throws {
        #expect(COBS.encode(raw) == encoded, sourceLocation: sourceLocation)
        #expect(try COBS.decode(encoded) == raw, sourceLocation: sourceLocation)
        #expect(!COBS.encode(raw).contains(0), sourceLocation: sourceLocation)
    }

    // Wikipedia examples.
    @Test func empty() throws { try roundTrip([], [0x01]) }
    @Test func singleZero() throws { try roundTrip([0x00], [0x01, 0x01]) }
    @Test func twoZeros() throws { try roundTrip([0x00, 0x00], [0x01, 0x01, 0x01]) }
    @Test func zeroInMiddle() throws { try roundTrip([0x00, 0x11, 0x00], [0x01, 0x02, 0x11, 0x01]) }
    @Test func mixed() throws { try roundTrip([0x11, 0x22, 0x00, 0x33], [0x03, 0x11, 0x22, 0x02, 0x33]) }
    @Test func noZeros() throws { try roundTrip([0x11, 0x22, 0x33, 0x44], [0x05, 0x11, 0x22, 0x33, 0x44]) }
    @Test func trailingZeros() throws { try roundTrip([0x11, 0x00, 0x00, 0x00], [0x02, 0x11, 0x01, 0x01, 0x01]) }

    @Test func run254() throws {
        let raw = [UInt8](1...254)
        try roundTrip(raw, [0xFF] + raw)
    }

    @Test func zeroThen254() throws {
        let run = [UInt8](1...254)
        try roundTrip([0x00] + run, [0x01, 0xFF] + run)
    }

    @Test func run255() throws {
        let raw = [UInt8](1...255)
        try roundTrip(raw, [0xFF] + [UInt8](1...254) + [0x02, 0xFF])
    }

    @Test func run254ThenZero() throws {
        let run = [UInt8](1...254)
        try roundTrip(run + [0x00], [0xFF] + run + [0x01, 0x01])
    }

    @Test func decodeAcceptsTrailingEmptyBlock() throws {
        let run = [UInt8](1...254)
        #expect(try COBS.decode([0xFF] + run + [0x01]) == run)
    }

    @Test func decodeRejectsZeroCode() {
        #expect(throws: ProtocolError.badCOBS) { try COBS.decode([0x02, 0x11, 0x00]) }
        #expect(throws: ProtocolError.badCOBS) { try COBS.decode([0x00]) }
    }

    @Test func decodeRejectsOverrun() {
        #expect(throws: ProtocolError.badCOBS) { try COBS.decode([0x05, 0x11, 0x22]) }
    }

    @Test func randomRoundTrips() throws {
        var g = SystemRandomNumberGenerator()
        for _ in 0..<500 {
            let n = Int.random(in: 0...600, using: &g)
            let raw = (0..<n).map { _ in Bool.random(using: &g) ? 0 : UInt8.random(in: 0...255, using: &g) }
            let enc = COBS.encode(raw)
            #expect(!enc.contains(0))
            #expect(try COBS.decode(enc) == raw)
            #expect(enc.count <= raw.count + raw.count / 254 + 1)
        }
    }
}
