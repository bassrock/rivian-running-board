import Testing
@testable import WTProtocol

@Suite struct ConfigTests {
    func u16(_ b: [UInt8], _ o: Int) -> UInt16 { UInt16(b[o]) | UInt16(b[o + 1]) << 8 }
    func u32(_ b: [UInt8], _ o: Int) -> UInt32 { (0..<4).reduce(0) { $0 | UInt32(b[o + $1]) << (8 * UInt32($1)) } }

    @Test func defaultsLayout() {
        let b = ConfigBlob.defaults.encode()
        #expect(b.count == 256)
        #expect(u16(b, 0) == 0x4643 && u16(b, 2) == 1 && u16(b, 4) == 256)
        #expect(b[6] == 0 && b[7] == 0)
        #expect(u16(b, 8) == 1000 && u16(b, 10) == 2600 && u16(b, 12) == 2300 && u16(b, 14) == 80)
        #expect(u16(b, 16) == 800 && u16(b, 18) == 200 && u16(b, 20) == 600 && u16(b, 22) == 105)
        #expect(u16(b, 24) == 2000 && u16(b, 26) == 1800 && b[28] == 20 && b[29] == 4 && u16(b, 30) == 0)
        // Rule 0: 0x245 byte 2 FL mask 0xC0 open 0x40 closed 0x80 side L, crc8, ctr byte 1 mask 0x0F, debounce 2, enabled, 500 ms.
        #expect(Array(b[32..<48]) == [0x45, 0x02, 2, 0xC0, 0x40, 0x80, 0, 1, 1, 0x0F, 2, 1, 0xF4, 0x01, 0, 0])
        #expect(Array(b[48..<54]) == [0x45, 0x02, 2, 0x30, 0x10, 0x20])
        #expect(b[54] == 1) // FR side R
        #expect(Array(b[64..<70]) == [0x45, 0x02, 2, 0x0C, 0x04, 0x08])
        #expect(Array(b[80..<86]) == [0x45, 0x02, 2, 0x03, 0x01, 0x02])
        #expect(b[96..<224].allSatisfy { $0 == 0 }) // unused rule slots
        // Speed rule: 0x208 byte 6 len 2 big-endian disabled scale 100, 500 / 1500.
        #expect(Array(b[224..<240]) == [0x08, 0x02, 6, 2, 1, 0, 100, 0, 0xF4, 0x01, 0xDC, 0x05, 0, 0, 0, 0])
        #expect(b[240..<252].allSatisfy { $0 == 0 }) // options + reserved
        #expect(u32(b, 252) == CRC32.checksum(b[0..<252]))
    }

    @Test func roundTrip() throws {
        var c = ConfigBlob.defaults
        c.mode = .observe
        c.bitrateIdx = 2
        c.maxRunMs = 3000
        c.rules.append(DoorRule(canID: 0x300, byte: 4, mask: 0x01, valueOpen: 0x01, valueClosed: 0x00, side: .none,
                                checksum: 0, counterByte: 0, counterMask: 0, debounce: 0, enabled: false, timeoutMs: 1000))
        c.speed.enabled = true
        c.reserved[3] = 9
        c.sleepDisabled = true
        let back = try ConfigBlob(bytes: c.encode())
        #expect(back == c)
        #expect(back.rules.count == 5)
        #expect(back.encode() == c.encode())
        #expect(c.encode()[240] == 1)
    }

    @Test func defaultsAreValid() {
        #expect(ConfigBlob.defaults.validate() == [])
        #expect(ConfigBlob.defaults.warnings() == [])
    }

    @Test func advisoryWarnings() {
        var c = ConfigBlob.defaults
        c.ocCounts = 0
        c.speed.enabled = true
        c.speed.scaleX100 = 0
        #expect(c.validate() == [])
        #expect(c.warnings().map(\.field) == ["oc_counts", "speed rule"])
    }

    @Test func decodeChecks() {
        var b = ConfigBlob.defaults.encode()
        b[100] ^= 1
        #expect(throws: ConfigDecodeError.self) { try ConfigBlob(bytes: b) }
        var m = ConfigBlob.defaults.encode(); m[0] = 0
        #expect(throws: ConfigDecodeError.badMagic(0x4600)) { try ConfigBlob(bytes: m) }
        var v = ConfigBlob.defaults.encode(); v[2] = 2
        #expect(throws: ConfigDecodeError.badVersion(2)) { try ConfigBlob(bytes: v) }
        var s = ConfigBlob.defaults.encode(); s[4] = 1
        #expect(throws: ConfigDecodeError.badSizeField(0x0101)) { try ConfigBlob(bytes: s) }
        #expect(throws: ConfigDecodeError.wrongSize(255)) { try ConfigBlob(bytes: Array(ConfigBlob.defaults.encode().prefix(255))) }
    }

    @Test func specLimits() {
        func issues(_ f: (inout ConfigBlob) -> Void) -> [String] {
            var c = ConfigBlob.defaults; f(&c); return c.validate().map(\.field)
        }
        #expect(issues { $0.maxRunMs = 3500 }.isEmpty)
        #expect(issues { $0.maxRunMs = 3501 } == ["max_run_ms"])
        #expect(issues { $0.silentOpenRetractS = 0 }.isEmpty) // never
        #expect(issues { $0.silentOpenRetractS = 300 }.isEmpty)
        #expect(issues { $0.silentOpenRetractS = 7200 }.isEmpty)
        #expect(issues { $0.silentOpenRetractS = 299 } == ["silent_open_retract_s"])
        #expect(issues { $0.silentOpenRetractS = 60 } == ["silent_open_retract_s"])
        #expect(issues { $0.silentOpenRetractS = 7201 } == ["silent_open_retract_s"])
        #expect(issues { $0.maxDeploysPerMin = 24 }.isEmpty)
        #expect(issues { $0.options = 2 }.isEmpty) // bench sleep
        #expect(issues { $0.options = 3 }.isEmpty)
        #expect(issues { $0.options = 4 } == ["options"])
        // The rest of the CFG_COMMIT range list.
        #expect(issues { $0.dwellMs = 10001 } == ["dwell_ms"])
        #expect(issues { $0.maxRunMs = 499 } == ["max_run_ms"])
        #expect(issues { $0.ocCounts = 2301 } == ["oc_counts"])
        #expect(issues { $0.ocHoldMs = 4 } == ["oc_hold_ms"])
        #expect(issues { $0.ocHoldMs = 81 } == ["oc_hold_ms"])
        #expect(issues { $0.ocBlankMs = 801 } == ["oc_blank_ms"])
        #expect(issues { $0.deadMs = 199 } == ["dead_ms"])
        #expect(issues { $0.deadMs = 2001 } == ["dead_ms"])
        #expect(issues { $0.weldCounts = 99 } == ["weld_counts"])
        #expect(issues { $0.weldCounts = 4096 } == ["weld_counts"])
        #expect(issues { $0.minSupplyDv = 89 } == ["min_supply_dv"])
        #expect(issues { $0.minSupplyDv = 151 } == ["min_supply_dv"])
        #expect(issues { $0.silentMs = 499 } == ["silent_ms"])
        #expect(issues { $0.silentMs = 10001 } == ["silent_ms"])
        #expect(issues { $0.maxDeploysPerMin = 0 } == ["max_deploys_per_min"])
        #expect(issues { $0.retractDelayMs = 10001 } == ["retract_delay_ms"])
        #expect(issues { $0.maxDeploysPerMin = 25 } == ["max_deploys_per_min"])
        #expect(issues { $0.bitrateIdx = 3 } == ["bitrate"])
        #expect(issues { $0.rawMode = 4 } == ["mode"])
        #expect(issues { $0.rules = Array(repeating: ConfigBlob.defaultRules[0], count: 13) }.contains("rules"))
        #expect(issues { $0.speed.length = 3 }.contains("speed rule"))
        #expect(issues { $0.speed.byte = 7; $0.speed.length = 2 }.contains("speed rule"))
    }

    @Test func ruleChecks() {
        func ruleIssues(_ f: (inout DoorRule) -> Void) -> Int {
            var c = ConfigBlob.defaults; f(&c.rules[0]); return c.validate().count
        }
        #expect(ruleIssues { $0.side = .none } == 0)
        #expect(ruleIssues { $0.rawSide = 3 } == 1)
        #expect(ruleIssues { $0.valueOpen = 0x41 } == 1)
        #expect(ruleIssues { $0.valueClosed = $0.valueOpen } == 1)
        #expect(ruleIssues { $0.byte = 8 } >= 1)
        #expect(ruleIssues { $0.canID = 0x800 } == 1)
        #expect(ruleIssues { $0.checksum = 2 } == 1)
        #expect(ruleIssues { $0.debounce = 51 } == 1)
        #expect(ruleIssues { $0.timeoutMs = 49 } == 1)
        #expect(ruleIssues { $0.timeoutMs = 10001 } == 1)
    }

    @Test func optionsBits() throws {
        var c = ConfigBlob.defaults
        #expect(!c.sleepDisabled && !c.benchSleep)
        c.benchSleep = true
        #expect(c.options == 0x02 && c.encode()[240] == 0x02)
        c.sleepDisabled = true
        #expect(c.options == 0x03)
        c.benchSleep = false
        #expect(c.options == 0x01)
        #expect(try ConfigBlob(bytes: c.encode()).sleepDisabled)
    }
}

@Suite struct DFUTests {
    let key = DeviceKey(hex: "0f0e0d0c0b0a09080706050403020100")!

    func image(slot: Slot = .b, size: Int = 3000) -> [UInt8] {
        var b = (0..<size).map { UInt8(truncatingIfNeeded: $0 &* 13 &+ 1) }
        let d = ImageDescriptor(slot: slot, version: .init(major: 0, minor: 2, patch: 0), git: 0xABCD, size: UInt32(size)).encode()
        b.replaceSubrange(0x200..<0x220, with: d)
        return b
    }

    @Test func descriptorRoundTrip() throws {
        let img = try FirmwareImage(bytes: image())
        #expect(img.descriptor.magic == 0x4D49_5457)
        #expect(img.descriptor.slot == .b)
        #expect(img.descriptor.version.description == "0.2.0")
        let d = img.descriptor.encode()
        #expect(d.count == 32)
        #expect(Array(d[0..<4]) == Array("WTIM".utf8))
    }

    @Test func pagesAndPadding() throws {
        let raw = image(size: 3000)
        let img = try FirmwareImage(bytes: raw)
        #expect(img.pageCount == 3)
        #expect(img.page(0) == Array(raw[0..<1024]))
        let last = img.page(2)
        #expect(last.count == 1024)
        #expect(Array(last[0..<(3000 - 2048)]) == Array(raw[2048...]))
        #expect(last[(3000 - 2048)...].allSatisfy { $0 == 0xFF })
        #expect(img.pageCRC(2) == CRC32.checksum(last))
    }

    @Test func fragments() throws {
        let img = try FirmwareImage(bytes: image(size: 2500))
        let frags = img.fragments(page: 2)
        #expect(frags.count == 8)
        var rebuilt: [UInt8] = []
        for (i, f) in frags.enumerated() {
            guard case let .data(page, frag, bytes) = f else { Issue.record("not DATA"); return }
            #expect(page == 2 && frag == UInt8(i) && bytes.count == 128)
            rebuilt += bytes
            #expect(try f.payload().count == 131)
        }
        #expect(rebuilt == img.page(2))
    }

    @Test func pageCRCRequestsSplitAt32() throws {
        let img = try FirmwareImage(bytes: image(size: 51200))
        #expect(img.pageCount == 50)
        #expect(img.pageCRCRequests == [.pageCRCs(first: 0, count: 32), .pageCRCs(first: 32, count: 18)])
        let small = try FirmwareImage(bytes: image(size: 1024))
        #expect(small.pageCRCRequests == [.pageCRCs(first: 0, count: 1)])
    }

    @Test func resumeSkipsMatchingPages() throws {
        let img = try FirmwareImage(bytes: image(size: 5000))
        var dev = img.pageCRCs
        dev[1] = 0xB83A_FFF4 // blank
        dev[4] = 0
        #expect(img.pagesToSend(deviceCRCs: dev) == [1, 4])
        #expect(img.pagesToSend(deviceCRCs: []) == [0, 1, 2, 3, 4])
    }

    @Test func imageTag() throws {
        let raw = image()
        let img = try FirmwareImage(bytes: raw)
        #expect(img.tag(key: key) == HMACSHA256.mac(key: key.bytes, raw))
        #expect(img.tag(key: key).count == 32)
    }

    @Test func imageValidation() {
        #expect(throws: FirmwareImageError.badSize(100)) { try FirmwareImage(bytes: [UInt8](repeating: 0, count: 100)) }
        #expect(throws: FirmwareImageError.badSize(51201)) { try FirmwareImage(bytes: [UInt8](repeating: 0, count: 51201)) }
        var noMagic = image(); noMagic[0x200] = 0
        #expect(throws: FirmwareImageError.badMagic) { try FirmwareImage(bytes: noMagic) }
        var hw = image(); hw[0x204] = 0x76
        #expect(throws: FirmwareImageError.wrongHardware(0x0D76)) { try FirmwareImage(bytes: hw) }
        #expect(throws: FirmwareImageError.sizeMismatch(descriptor: 3000, actual: 3001)) { try FirmwareImage(bytes: image() + [0]) }
        #expect(throws: FirmwareImageError.wrongSlot(image: 1, target: .a)) { try FirmwareImage(bytes: image(slot: .b)).check(target: .a) }
    }
}
