import Testing
@testable import WTProtocol

@Suite struct FrameTests {
    @Test func rawLayoutAndCRC() throws {
        let f = Frame(type: 0x03, seq: 7, payload: [], tag: [1, 2, 3, 4])
        let raw = try f.raw()
        #expect(raw.count == 8)
        #expect(Array(raw[0..<6]) == [0x03, 7, 1, 2, 3, 4])
        let crc = CRC16.ccittFalse(raw[0..<6])
        #expect(raw[6] == UInt8(crc & 0xFF) && raw[7] == UInt8(crc >> 8))
        #expect(try Frame.parse(raw: raw) == f)
    }

    @Test func wireRoundTripAllSizes() throws {
        for n in 0...Frame.maxPayload {
            let f = Frame(type: 0x22, seq: UInt8(n & 0xFF), payload: (0..<n).map { UInt8(truncatingIfNeeded: $0 * 7) },
                          tag: [0, 0xFF, 0, 1])
            let w = try f.wire()
            #expect(w.last == 0)
            #expect(!w.dropLast().contains(0))
            #expect(w.count <= 146)
            var d = FrameDecoder()
            #expect(d.feed(w) == [f])
        }
    }

    @Test func payloadTooLong() {
        #expect(throws: ProtocolError.payloadTooLong(137)) {
            try Frame(type: 1, seq: 0, payload: [UInt8](repeating: 1, count: 137)).raw()
        }
    }

    @Test func parseRejectsBadCRC() throws {
        var raw = try Frame(type: 1, seq: 2, payload: [9, 9]).raw()
        raw[2] ^= 0x01
        #expect(throws: ProtocolError.badCRC) { try Frame.parse(raw: raw) }
    }

    @Test func parseRejectsBadLength() {
        #expect(throws: ProtocolError.self) { try Frame.parse(raw: [1, 2, 3, 4, 5, 6, 7]) }
        #expect(throws: ProtocolError.self) { try Frame.parse(raw: [UInt8](repeating: 1, count: 145)) }
    }

    @Test func decoderReassemblesArbitrarySplits() throws {
        let frames = (0..<20).map { i in Frame(type: 0x81, seq: UInt8(i), payload: [UInt8](repeating: UInt8(i), count: i * 5)) }
        var stream: [UInt8] = [0, 0]
        for f in frames { stream += try f.wire() }
        for chunk in [1, 2, 3, 7, 19, 20, 64, 500] {
            var d = FrameDecoder()
            var got: [Frame] = []
            var i = 0
            while i < stream.count {
                got += d.feed(stream[i..<min(i + chunk, stream.count)])
                i += chunk
            }
            #expect(got == frames)
            #expect(d.droppedFrames == 0)
        }
    }

    @Test func decoderDropsGarbageAndResyncs() throws {
        let good = Frame(type: 0x83, seq: 1, payload: [1, 2, 3])
        var d = FrameDecoder()
        let garbage = Array("+CONNECTED\r\n".utf8)
        let out = d.feed(garbage + [0] + (try good.wire()))
        #expect(out == [good])
        #expect(d.droppedFrames == 1)
    }

    @Test func decoderDropsCorruptedFrame() throws {
        var w = try Frame(type: 0x83, seq: 1, payload: [1, 2, 3]).wire()
        w[3] ^= 0x40
        var d = FrameDecoder()
        #expect(d.feed(w).isEmpty)
        #expect(d.droppedFrames == 1)
    }

    @Test func decoderDropsOverlongBlock() throws {
        var d = FrameDecoder()
        let good = Frame(type: 0x83, seq: 1, payload: [])
        let out = d.feed([UInt8](repeating: 0x55, count: 400) + [0] + (try good.wire()))
        #expect(out == [good])
        #expect(d.droppedFrames == 1)
    }
}

@Suite struct SessionTests {
    let key = DeviceKey(hex: "00112233445566778899aabbccddeeff")!
    let cn: [UInt8] = [1, 2, 3, 4, 5, 6, 7, 8]
    let dn: [UInt8] = [8, 7, 6, 5, 4, 3, 2, 1]

    func pair() -> (SessionCrypto, SessionCrypto) {
        (SessionCrypto(key: key, clientNonce: cn, deviceNonce: dn, localDirection: .client),
         SessionCrypto(key: key, clientNonce: cn, deviceNonce: dn, localDirection: .device))
    }

    @Test func sessionKeyDerivation() {
        let ks = SessionCrypto.deriveSessionKey(key: key, clientNonce: cn, deviceNonce: dn)
        #expect(ks == HMACSHA256.mac(key: key.bytes, [0x73] + cn + dn))
        #expect(ks.count == 32)
    }

    @Test func tagInputLayout() {
        let ks = [UInt8](repeating: 0x42, count: 32)
        let t = SessionCrypto.tag(sessionKey: ks, direction: .client, counter: 0x0102_0304, type: 0x03, seq: 9, payload: [0xAA])
        #expect(t == Array(HMACSHA256.mac(key: ks, [0x43, 0x04, 0x03, 0x02, 0x01, 0x03, 9, 0xAA]).prefix(4)))
    }

    @Test func countersStartAtOneAndIncrement() {
        var (c, d) = pair()
        for i in 1...5 {
            let f = c.seal(type: 3, seq: UInt8(i), payload: [])
            #expect(c.txCounter == UInt32(i))
            #expect(d.open(f) == .accepted(counter: UInt32(i)))
        }
    }

    @Test func bothDirections() {
        var (c, d) = pair()
        let req = c.seal(type: 2, seq: 1, payload: [])
        #expect(d.open(req) == .accepted(counter: 1))
        let resp = d.seal(type: 0x82, seq: 1, payload: [0])
        #expect(c.open(resp) == .accepted(counter: 1))
    }

    @Test func reflectedFrameRejected() {
        var (c, _) = pair()
        var c2 = c
        let f = c.seal(type: 2, seq: 1, payload: [])
        // A client frame bounced back to the client must not verify (direction byte differs).
        #expect(c2.open(f) == .rejected)
    }

    @Test func replayRejected() {
        var (c, d) = pair()
        let f1 = c.seal(type: 4, seq: 1, payload: [1, 1, 0])
        #expect(d.open(f1) == .accepted(counter: 1))
        #expect(d.open(f1) == .rejected)
        let f2 = c.seal(type: 4, seq: 2, payload: [1, 1, 0])
        #expect(d.open(f2) == .accepted(counter: 2))
        #expect(d.open(f1) == .rejected)
    }

    @Test func windowToleratesUpTo15LostFrames() {
        var (c, d) = pair()
        for _ in 0..<15 { _ = c.seal(type: 3, seq: 0, payload: []) }
        let f = c.seal(type: 3, seq: 0, payload: [])
        #expect(d.open(f) == .accepted(counter: 16))
        #expect(d.lastRx == 16)
    }

    @Test func windowRejectsSeventeenAhead() {
        var (c, d) = pair()
        for _ in 0..<16 { _ = c.seal(type: 3, seq: 0, payload: []) }
        let f = c.seal(type: 3, seq: 0, payload: []) // ctr 17 = lastRx + 17
        #expect(d.open(f) == .rejected)
        #expect(d.lastRx == 0)
    }

    @Test func retransmissionUsesNewCounter() {
        var (c, d) = pair()
        let a = c.seal(type: 3, seq: 5, payload: [])
        let b = c.seal(type: 3, seq: 5, payload: [])
        #expect(a.tag != b.tag)
        #expect(d.open(b) == .accepted(counter: 2)) // first copy lost
        #expect(d.open(a) == .rejected)            // late copy is now a replay
    }

    @Test func wrongKeyRejected() {
        var (c, _) = pair()
        var other = SessionCrypto(key: DeviceKey(bytes: [UInt8](repeating: 1, count: 16))!, clientNonce: cn,
                                  deviceNonce: dn, localDirection: .device)
        #expect(other.open(c.seal(type: 2, seq: 1, payload: [])) == .rejected)
    }

    @Test func modifiedPayloadRejected() {
        var (c, d) = pair()
        var f = c.seal(type: 4, seq: 1, payload: [1, 1, 0])
        f.payload[1] = 2
        #expect(d.open(f) == .rejected)
    }

    @Test func zeroTagReported() {
        var (_, d) = pair()
        #expect(d.open(Frame(type: 0xFF, seq: 0, payload: [2, 2])) == .zeroTag)
    }
}
