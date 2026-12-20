import Testing
@testable import WTProtocol

@Suite struct RequestTests {
    static let all: [Request] = [
        .hello(clientNonce: [1, 2, 3, 4, 5, 6, 7, 8]),
        .auth, .status,
        .move(sides: .left, direction: .deploy, force: false),
        .move(sides: .both, direction: .retract, force: true),
        .stop(sides: .right),
        .setMode(.observe),
        .cfgGet(offset: 128, length: 128),
        .cfgSet(offset: 0, bytes: [UInt8](repeating: 0xAB, count: 128)),
        .cfgSet(offset: 252, bytes: [1, 2, 3, 4]),
        .cfgCommit(.validateAndWrite), .cfgCommit(.discard), .cfgCommit(.factoryDefaults),
        .logRead(from: 0xDEAD_BEEF, max: 7),
        .busHealth,
        .canCensus(start: 14),
        .canSubscribe([]),
        .canSubscribe((0..<8).map { CanSubscription(id: 0x245 + UInt16($0), changeMask: [UInt8](repeating: UInt8($0), count: 8), minIntervalMs: 100) }),
        .canSnapshotArm(triggerID: 0xFFFF, pre: 255),
        .canSnapshotStatus,
        .canSnapshotRead(index: 300, max: 8),
        .canSnapshotClear,
        .fwInfo, .confirm, .enterDFU, .reboot,
        .subscribeStatus(true), .subscribeStatus(false),
        .dfuInfo,
        .pageCRCs(first: 32, count: 18),
        .data(page: 49, frag: 7, bytes: [UInt8](repeating: 0x5A, count: 128)),
        .pageEnd(page: 3, crc32: 0x1234_5678),
        .finish(size: 40000, tag: [UInt8](0..<32)),
        .boot,
    ]

    @Test(arguments: all) func roundTrip(_ r: Request) throws {
        let p = try r.payload()
        #expect(p.count <= Frame.maxPayload)
        #expect(try Request.decode(type: r.type.rawValue, payload: p) == r)
        // And through a full frame.
        let f = Frame(type: r.type.rawValue, seq: 1, payload: p)
        var d = FrameDecoder()
        let back = d.feed(try f.wire())
        #expect(back.count == 1)
        #expect(try Request.decode(type: back[0].type, payload: back[0].payload) == r)
    }

    @Test func exactPayloadLayouts() throws {
        #expect(try Request.move(sides: .right, direction: .deploy, force: true).payload() == [2, 1, 1])
        #expect(try Request.cfgGet(offset: 0x00F1, length: 5).payload() == [0xF1, 0x00, 5])
        #expect(try Request.logRead(from: 1, max: 7).payload() == [1, 0, 0, 0, 7])
        #expect(try Request.canSnapshotArm(triggerID: 0x245, pre: 10).payload() == [0, 0x45, 0x02, 10])
        #expect(try Request.canSnapshotRead(index: 2, max: 8).payload() == [2, 2, 0, 8])
        #expect(try Request.canSnapshotClear.payload() == [3])
        #expect(Request.canSnapshotClear.type == .canSnapshot)
        #expect(try Request.pageEnd(page: 1, crc32: 0xAABBCCDD).payload() == [1, 0, 0xDD, 0xCC, 0xBB, 0xAA])
        #expect(try Request.canSubscribe([CanSubscription(id: 0x208, changeMask: [0, 0, 0, 0, 0, 0, 0xFF, 0xFF], minIntervalMs: 250)]).payload()
            == [1, 0x08, 0x02, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, 250, 0])
        #expect(try Request.data(page: 0, frag: 0, bytes: [UInt8](repeating: 0, count: 128)).payload().count == 131)
        #expect(try Request.finish(size: 1, tag: [UInt8](repeating: 0, count: 32)).payload().count == 36)
    }

    @Test func timeouts() {
        #expect(MessageType.status.timeout == .milliseconds(1500))
        for t in [MessageType.cfgCommit, .setMode, .confirm, .pageEnd, .pageCRCs] { #expect(t.timeout == .seconds(3)) }
        #expect(MessageType.finish.timeout == .seconds(6))
        #expect(!MessageType.data.expectsResponse)
        #expect(MessageType.status.responseType == 0x83)
    }

    @Test func boundsEnforced() {
        #expect(throws: ProtocolError.self) { try Request.hello(clientNonce: [1, 2, 3]).payload() }
        #expect(throws: ProtocolError.self) { try Request.cfgGet(offset: 200, length: 100).payload() }
        #expect(throws: ProtocolError.self) { try Request.cfgGet(offset: 0, length: 129).payload() }
        #expect(throws: ProtocolError.self) { try Request.cfgSet(offset: 0, bytes: []).payload() }
        #expect(throws: ProtocolError.self) { try Request.cfgSet(offset: 200, bytes: [UInt8](repeating: 0, count: 57)).payload() }
        #expect(throws: ProtocolError.self) { try Request.logRead(from: 0, max: 8).payload() }
        #expect(throws: ProtocolError.self) { try Request.canSubscribe(Array(repeating: CanSubscription(id: 1), count: 9)).payload() }
        #expect(throws: ProtocolError.self) { try Request.canSnapshotRead(index: 0, max: 9).payload() }
        #expect(throws: ProtocolError.self) { try Request.pageCRCs(first: 40, count: 11).payload() }
        #expect(throws: ProtocolError.self) { try Request.pageCRCs(first: 0, count: 0).payload() }
        #expect(throws: ProtocolError.self) { try Request.data(page: 50, frag: 0, bytes: [UInt8](repeating: 0, count: 128)).payload() }
        #expect(throws: ProtocolError.self) { try Request.data(page: 0, frag: 8, bytes: [UInt8](repeating: 0, count: 128)).payload() }
        #expect(throws: ProtocolError.self) { try Request.data(page: 0, frag: 0, bytes: [1]).payload() }
        #expect(throws: ProtocolError.self) { try Request.finish(size: 1, tag: [1]).payload() }
    }

    @Test func decodeRejectsTrailingBytesAndUnknownType() {
        #expect(throws: ProtocolError.self) { try Request.decode(type: 0x03, payload: [0]) }
        #expect(throws: ProtocolError.unknownType(0x0A)) { try Request.decode(type: 0x0A, payload: []) }
        #expect(throws: ProtocolError.self) { try Request.decode(type: 0x06, payload: [4]) }
    }
}

@Suite struct ResponseTests {
    func rt<T: WirePayload>(_ v: T, size: Int? = nil, sourceLocation: SourceLocation = #_sourceLocation) throws {
        let p = v.encode()
        if let size { #expect(p.count == size, sourceLocation: sourceLocation) }
        #expect(p.count <= Frame.maxPayload, sourceLocation: sourceLocation)
        #expect(try T(payload: p) == v, sourceLocation: sourceLocation)
        // Append-only: longer payloads must still decode.
        #expect(try T(payload: p + [1, 2, 3, 4]) == v || T.self == CanRecordsNotification.self || T.self == CfgGetResponse.self,
                sourceLocation: sourceLocation)
    }

    @Test func hello() throws {
        let h = HelloResponse(deviceNonce: [9, 8, 7, 6, 5, 4, 3, 2], mode: .bootloader, caps: [.appProtocol, .dfu, .eventLog],
                              fwVersion: FirmwareVersion(major: 1, minor: 2, patch: 3), git: 0xCAFEBABE, serial: "WTTB01234567890")
        try rt(h, size: 41)
        let p = h.encode()
        #expect(p[8] == 2 && p[9] == 0 && p[10] == 1)
        #expect(Array(p[15...16]) == [0x75, 0x0D])
        #expect(Array(p[17...20]) == [3, 2, 1, 0])
        #expect(try HelloResponse(payload: p).serial == "WTTB01234567890")
        #expect(p.last == 0) // NUL padding
    }

    @Test func fwInfo() throws {
        let a = SlotInfo(valid: true, confirmed: true, triesLeft: 3, bad: false, seq: 4, version: .init(major: 0, minor: 3, patch: 1), git: 0xAA, size: 40000)
        let b = SlotInfo(valid: true, confirmed: false, triesLeft: 1, bad: false, seq: 5, version: .init(major: 0, minor: 4, patch: 0), git: 0xBB, size: 41000)
        let f = FwInfo(runningSlot: .b, bootVersion: .init(major: 1, minor: 0, patch: 0), slotA: a, slotB: b, resetReason: 2, bootCount: 77)
        try rt(f, size: 50)
        #expect(f[.b].triesLeft == 1)
        let boot = FwInfo(runningSlot: nil, bootVersion: .init(raw: 1), slotA: SlotInfo(), slotB: SlotInfo())
        #expect(try FwInfo(payload: boot.encode()).inBootloader)
        #expect(boot.encode()[0] == 0xFF)
    }

    @Test func statusDecodesSpecOffsets() throws {
        var b = [UInt8](repeating: 0, count: 64)
        func put16(_ o: Int, _ v: UInt16) { b[o] = UInt8(v & 0xFF); b[o + 1] = UInt8(v >> 8) }
        func put32(_ o: Int, _ v: UInt32) { for i in 0..<4 { b[o + i] = UInt8((v >> (8 * UInt32(i))) & 0xFF) } }
        put32(0, 3600); b[4] = 1; b[5] = 0b0101_0001; b[6] = 0x6A
        b[7] = 2; b[8] = 4; b[9] = 1; b[10] = 0; b[11] = 2; b[12] = 1
        b[13] = 7; put16(14, 127); b[16] = 0xF6 // -10 °C
        put16(18, 11); put16(20, 12); put16(22, 2300); put16(24, 2400)
        put32(26, 1000); put32(30, 1001); put32(34, 5); put32(38, 6)
        put16(42, 800); put16(44, 65535); b[46] = 3; b[47] = 4; put16(48, 1234)
        put32(50, 0x0001_0203); put32(54, 99); b[58] = 1
        let s = try DeviceStatus(payload: b)
        #expect(s.uptimeS == 3600)
        #expect(s.mode == .manual)
        #expect(s.flags.contains(.canAlive) && s.flags.contains(.sessionAuth) && s.flags.contains(.imageUnconfirmed))
        #expect(!s.flags.contains(.inhibit))
        #expect(s.doors[.frontLeft] == .open)   // 0x6A = 01 10 10 10: driver open, others closed
        #expect(s.doors[.frontRight] == .closed)
        #expect(s.doors[.rearLeft] == .closed)
        #expect(s.doors[.rearRight] == .closed)
        #expect(s.stateL == .deployed && s.stateR == .retracted)
        #expect(s.faultL == .weld && s.faultR == MotorFault.none)
        #expect(s.endL == .overcurrent && s.endR == .timer)
        #expect(s.supplyDv == 127 && s.supplyVolts == 12.7)
        #expect(s.tempC == -10)
        #expect(s.currentL == 11 && s.currentR == 12 && s.peakL == 2300 && s.peakR == 2400)
        #expect(s.runsL == 1000 && s.runsR == 1001 && s.timeoutsL == 5 && s.timeoutsR == 6)
        #expect(s.canFps == 800 && s.canLastAgeMs == 65535 && s.canRec == 3 && s.canLec == 4)
        #expect(s.speedKphX100 == 1234 && s.speedKph == 12.34)
        #expect(s.fwVersion.description == "1.2.3")
        #expect(s.logHead == 99 && s.bitrateIdx == 1)
        #expect(s.adcRestarts == 7)
        #expect(s.hasFault)
        #expect(s.encode() == b)
        // Append-only.
        #expect(try DeviceStatus(payload: b + [0xEE, 0xEE]) == s)
        #expect(throws: ProtocolError.self) { try DeviceStatus(payload: Array(b.prefix(63))) }
    }

    @Test func doorsAllClosed() {
        let d = Doors(raw: 0xAA)
        #expect(Door.allCases.allSatisfy { d[$0] == .closed })
        let d2 = Doors(raw: 0x5A) // driver and passenger open
        #expect(d2[.frontLeft] == .open && d2[.frontRight] == .open && d2[.rearLeft] == .closed)
        #expect(Doors(raw: 0xFF)[.frontLeft] == .invalid) // field value 3 is invalid
        var m = Doors(raw: 0xAA)
        m[.rearRight] = .open
        #expect(m.raw == 0xA9)
    }

    @Test func misc() throws {
        try rt(OkResponse(), size: 1)
        try rt(ErrorResponse(requestType: 0x04, code: .busy), size: 2)
        try rt(CfgGetResponse(offset: 128, bytes: [UInt8](repeating: 7, count: 128)), size: 130)
        try rt(CfgCommitResponse(reason: .range), size: 2)
        try rt(DfuInfoResponse(targetSlot: .b, slotBase: 0x0801_0000), size: 11)
        try rt(PageCRCsResponse(first: 32, crcs: (0..<18).map { UInt32($0) * 0x0101_0101 }), size: 3 + 72)
        try rt(PageCRCsResponse(first: 0, crcs: (0..<32).map { UInt32($0) }), size: 131)
        try rt(PageEndResponse(page: 9, status: .missingFrags, missing: 0b1010_0000), size: 4)
        try rt(FinishResponse(status: .descriptor), size: 1)
    }

    @Test func logRead() throws {
        let recs = (0..<7).map { LogRecord(timeS: UInt32($0) * 10, seq: 100 + UInt32($0), type: .moveEnd, side: 1, a: 2, b: 2400 << 16 | 1400) }
        try rt(LogReadResponse(head: 107, oldest: 3, records: recs), size: 121)
        try rt(recs[0], size: 16)
        #expect(recs[0].summary.contains("Overcurrent"))
    }

    @Test func eventTypesAndSummaries() throws {
        func rec(_ t: UInt8, side: UInt8 = 0, a: UInt16 = 0, b: UInt32 = 0) -> LogRecord {
            LogRecord(timeS: 1, seq: 2, rawType: t, side: side, a: a, b: b)
        }
        // MOVE_START cause
        let ms = rec(3, side: 1, a: 1, b: 2)
        #expect(ms.moveCause == .canSilent && ms.summary == "Move start right: deploy (CAN-silent rule)")
        #expect(rec(3, a: 2, b: 4).summary.contains("retract (boot recovery)"))
        #expect(rec(3, a: 1, b: 9).summary.contains("cause 9"))
        // CAN_SILENT last raw door bytes
        let cs = rec(6, a: 1, b: 0x8040_2010)
        #expect(cs.silentRawDoorBytes == [0x10, 0x20, 0x40, 0x80])
        #expect(cs.summary == "CAN silent, last door bytes 10 20 40 80")
        #expect(rec(6, a: 0).summary.hasPrefix("CAN back"))
        // OTA slot + seq
        #expect(rec(9, side: 1, a: 1, b: 7).summary == "OTA rollback, slot B, seq 7")
        // SLEEP
        let sl = rec(10, a: 1, b: 30_123)
        #expect(sl.type == .sleep && sl.sleepIdleMs == 30_123 && sl.summary == "Sleep (bus idle), 30123 ms since last CAN frame")
        // WAKE: b = first frame (low) | first door (high)
        let wk = rec(11, a: 3, b: 450 << 16 | 12)
        #expect(wk.wakeSource == .canRxEdge && wk.wakeFirstFrameMs == 12 && wk.wakeFirstDoorMs == 450)
        #expect(wk.summary == "Wake (CAN RX edge): first CAN frame 12 ms, first door reading 450 ms")
        let wkNone = rec(11, a: 1, b: 0xFFFF_FFFF)
        #expect(wkNone.wakeFirstFrameMs == nil && wkNone.wakeFirstDoorMs == nil && wkNone.summary.contains("first CAN frame none"))
        #expect(rec(11, a: 0).wakeSource == .pa0 && rec(11, a: 2).wakeSource == .reset)
        // RULE_STALE
        let st = rec(12, side: 2, a: 1, b: 0x41 << 8 | 1)
        #expect(st.ruleStale == true && st.ruleStaleDoor == .open && st.ruleStaleRaw == 0x41)
        #expect(st.summary == "Rule 2 (RL) stale (last valid open, raw 41)")
        #expect(rec(12, side: 5, a: 0, b: 0x80 << 8 | 2).summary == "Rule 5 valid again (closed, raw 80)")
        // SNAPSHOT
        let sn = rec(13, a: 4, b: 200)
        #expect(sn.snapshotReason == .retractAfterWake && sn.summary == "Black box frozen: retract within 10 s of a wake, 200 frames in ring")
        // Typed accessors are nil on other types; unknown types are raw.
        #expect(sn.wakeSource == nil && wk.moveCause == nil && ms.ruleStale == nil)
        #expect(rec(14, side: 1, a: 2, b: 3).summary == "Event type 14 side 1 a=2 b=3")
        #expect(rec(14).typeName == "T14" && wk.typeName == "WAKE")
        try rt(wk, size: 16)
    }

    @Test func busHealth() throws {
        let rules = (0..<12).map { RuleHealth(ageMs: UInt16($0) * 10, value: 0xAA, checksumFailures: UInt16($0), counterFailures: 65535) }
        // Older firmware: no diagnostics extension.
        let old = BusHealth(bitrateIdx: 0, fps: 812, lastAgeMs: 3, rec: 1, tec: 0, lec: 5, overruns: 9, frames: 123_456, rules: rules)
        try rt(old, size: 17 + 7 * 12)
        #expect(try BusHealth(payload: old.encode()).diagnostics == nil)
        // With the extension: 33 + 8n ≤ 129 B.
        var new = old
        new.diagnostics = BusDiagnostics(wakes: 5, sleeps: 6, silentEpisodes: 7, longestSilentMs: 90_000,
                                         staleEpisodes: (0..<12).map { UInt8($0) })
        try rt(new, size: 33 + 8 * 12)
    }

    @Test func busHealthExtensionLayout() throws {
        // Firmware layout (app.c T_BUS_HEALTH) with one rule.
        var b: [UInt8] = [1, 0x10, 0x00, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1]
        b += [0x20, 0x00, 2, 0, 0, 0, 0]                    // rule 0
        b += [3, 0, 0, 0, 2, 0, 0, 0, 4, 0, 0, 0, 0x10, 0x27, 0, 0, 0xFF] // wakes 3, sleeps 2, silent 4, 10000 ms, stale 255
        let h = try BusHealth(payload: b)
        #expect(h.rules.count == 1 && h.rules[0].ageMs == 0x20)
        #expect(h.diagnostics == BusDiagnostics(wakes: 3, sleeps: 2, silentEpisodes: 4, longestSilentMs: 10000, staleEpisodes: [255]))
        #expect(try BusHealth(payload: b + [9, 9, 9]).diagnostics == h.diagnostics) // longer than known
        #expect(try BusHealth(payload: Array(b.prefix(b.count - 1))).diagnostics == nil) // partial extension ignored
    }

    @Test func snapshotState() throws {
        let s = SnapshotStateResponse(state: .done, count: 256, reason: SnapshotReason.ruleTimeoutDeployed.rawValue,
                                      triggerIndex: 191, triggerAgeMs: 12_345)
        try rt(s, size: 10)
        #expect(s.encode() == [2, 0x00, 0x01, 2, 191, 0, 0x39, 0x30, 0, 0])
        #expect(s.isFrozen && s.isAutomatic && s.reason == .ruleTimeoutDeployed && s.state?.name == "frozen")
        for (raw, st) in [(3, SnapshotStateResponse.State.rolling), (4, .freezing), (0, .idle), (1, .armed)] {
            #expect(try SnapshotStateResponse(payload: [UInt8(raw), 0, 0, 0, 0, 0, 0, 0, 0, 0]).state == st)
        }
        // Old 3-byte form.
        let old = try SnapshotStateResponse(payload: [1, 0x2C, 0x01])
        #expect(old.state == .armed && old.count == 300 && !old.hasTriggerInfo && old.triggerIndex == 0 && old.rawReason == 0)
        #expect(old.encode() == [1, 0x2C, 0x01])
        #expect(SnapshotReason.name(9) == "reason 9")
    }

    @Test func census() throws {
        let e = (0..<7).map { CensusEntry(id: 0x100 + UInt16($0), count: 1000, periodMs: 20, dlc: 8, data: [1, 2, 3, 4, 5, 6, 7, 8]) }
        try rt(CanCensusResponse(total: 40, start: 7, entries: e), size: 3 + 17 * 7)
    }

    @Test func snapshotRead() throws {
        let f = (0..<8).map { SnapshotFrame(tMs: UInt32($0), id: 0x245, dlc: 5, data: [1, 2, 3, 4, 5, 0, 0, 0]) }
        try rt(SnapshotReadResponse(index: 16, frames: f), size: 3 + 15 * 8)
    }

    @Test func canRecordsRunToEnd() throws {
        let n = CanRecordsNotification(drops: 3, records: [
            CanRecord(dtMs: 10, id: 0x245, data: [1, 2, 3, 4, 5]),
            CanRecord(dtMs: 0, id: 0x208, data: []),
            CanRecord(dtMs: 65535, id: 0x7FF, data: [1, 2, 3, 4, 5, 6, 7, 8]),
        ])
        let p = n.encode()
        #expect(p.count == 2 + (5 + 5) + 5 + (5 + 8))
        #expect(try CanRecordsNotification(payload: p) == n)
        #expect(throws: ProtocolError.self) { try CanRecordsNotification(payload: p + [1]) } // truncated record
    }

    @Test func firmwareVersion() {
        let v = FirmwareVersion(major: 1, minor: 2, patch: 3)
        #expect(v.raw == 0x0001_0203)
        #expect(FirmwareVersion(string: "v1.2.3") == v)
        #expect(FirmwareVersion(string: "1.2") == nil)
        #expect(FirmwareVersion(string: "1.256.0") == nil)
        #expect(FirmwareVersion(major: 0, minor: 9, patch: 0) < v)
    }
}
