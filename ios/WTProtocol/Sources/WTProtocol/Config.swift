import Foundation

public enum BoardSide: UInt8, Sendable, CaseIterable, Identifiable {
    case left = 0, right = 1, none = 2
    public var id: UInt8 { rawValue }
    public var name: String { ["Left", "Right", "None"][Int(rawValue)] }
}

/// One door rule (16 B) of the config blob.
public struct DoorRule: Equatable, Sendable, Hashable {
    public var canID: UInt16 = 0
    public var byte: UInt8 = 0
    public var mask: UInt8 = 0
    public var valueOpen: UInt8 = 0
    public var valueClosed: UInt8 = 0
    public var rawSide: UInt8 = BoardSide.none.rawValue
    /// 0 none, 1 Rivian CRC-8.
    public var checksum: UInt8 = 0
    public var counterByte: UInt8 = 0
    public var counterMask: UInt8 = 0
    public var debounce: UInt8 = 2
    public var enabled: Bool = true
    public var timeoutMs: UInt16 = 500
    public var reserved: UInt16 = 0

    public init() {}

    public init(canID: UInt16, byte: UInt8, mask: UInt8, valueOpen: UInt8, valueClosed: UInt8, side: BoardSide,
                checksum: UInt8 = 1, counterByte: UInt8 = 1, counterMask: UInt8 = 0x0F, debounce: UInt8 = 2,
                enabled: Bool = true, timeoutMs: UInt16 = 500) {
        self.canID = canID; self.byte = byte; self.mask = mask; self.valueOpen = valueOpen; self.valueClosed = valueClosed
        self.rawSide = side.rawValue; self.checksum = checksum; self.counterByte = counterByte
        self.counterMask = counterMask; self.debounce = debounce; self.enabled = enabled; self.timeoutMs = timeoutMs
    }

    public var side: BoardSide {
        get { BoardSide(rawValue: rawSide) ?? .none }
        set { rawSide = newValue.rawValue }
    }

    init(reader r: inout ByteReader) throws {
        canID = try r.u16(); byte = try r.u8(); mask = try r.u8(); valueOpen = try r.u8(); valueClosed = try r.u8()
        rawSide = try r.u8(); checksum = try r.u8(); counterByte = try r.u8(); counterMask = try r.u8()
        debounce = try r.u8(); enabled = try r.u8() != 0; timeoutMs = try r.u16(); reserved = try r.u16()
    }

    func write(_ w: inout ByteWriter) {
        w.u16(canID); w.u8(byte); w.u8(mask); w.u8(valueOpen); w.u8(valueClosed); w.u8(rawSide); w.u8(checksum)
        w.u8(counterByte); w.u8(counterMask); w.u8(debounce); w.bool(enabled); w.u16(timeoutMs); w.u16(reserved)
    }
}

/// Speed rule (16 B at offset 224).
public struct SpeedRule: Equatable, Sendable {
    public var canID: UInt16 = 0x208
    public var byte: UInt8 = 6
    public var length: UInt8 = 2
    public var bigEndian: Bool = true
    public var enabled: Bool = false
    public var scaleX100: UInt16 = 100
    public var deployMaxKphX100: UInt16 = 500
    public var retractAboveKphX100: UInt16 = 1500
    public var reserved: [UInt8] = [0, 0, 0, 0]

    public init() {}

    init(reader r: inout ByteReader) throws {
        canID = try r.u16(); byte = try r.u8(); length = try r.u8(); bigEndian = try r.u8() != 0; enabled = try r.u8() != 0
        scaleX100 = try r.u16(); deployMaxKphX100 = try r.u16(); retractAboveKphX100 = try r.u16(); reserved = try r.raw(4)
    }

    func write(_ w: inout ByteWriter) {
        w.u16(canID); w.u8(byte); w.u8(length); w.bool(bigEndian); w.bool(enabled)
        w.u16(scaleX100); w.u16(deployMaxKphX100); w.u16(retractAboveKphX100); w.fixed(reserved, count: 4)
    }
}

public struct ConfigIssue: Equatable, Sendable, CustomStringConvertible {
    public var field: String
    public var message: String
    public init(_ field: String, _ message: String) { self.field = field; self.message = message }
    public var description: String { "\(field): \(message)" }
}

public enum ConfigDecodeError: Error, Equatable, Sendable {
    case wrongSize(Int)
    case badMagic(UInt16)
    case badVersion(UInt16)
    case badSizeField(UInt16)
    case badCRC(stored: UInt32, computed: UInt32)
}

/// Config blob v1 (256 B, spec section 7).
public struct ConfigBlob: Equatable, Sendable {
    public static let size = 256
    public static let magic: UInt16 = 0x4643
    public static let version: UInt16 = 1
    public static let maxRules = 12
    public static let crcOffset = 252
    public static let maxRunHardLimitMs: UInt16 = 3500

    public var rawMode: UInt8 = OperatingMode.auto.rawValue
    public var bitrateIdx: UInt8 = 0
    public var dwellMs: UInt16 = 1000
    public var maxRunMs: UInt16 = 2600
    public var ocCounts: UInt16 = 2300
    public var ocHoldMs: UInt16 = 80
    public var ocBlankMs: UInt16 = 800
    public var deadMs: UInt16 = 200
    public var weldCounts: UInt16 = 600
    public var minSupplyDv: UInt16 = 105
    public var silentMs: UInt16 = 2000
    /// 0 = never; else 300..7200 s.
    public var silentOpenRetractS: UInt16 = 1800
    public var maxDeploysPerMin: UInt8 = 20
    public var retractDelayMs: UInt16 = 0
    /// Active rules; `n_rules` = count. Unused slots are written as zeros.
    public var rules: [DoorRule] = ConfigBlob.defaultRules
    public var speed = SpeedRule()
    /// Byte 240: bit0 = sleep disabled, bit1 = sleep allowed without 12 V (bench only); other bits must be 0.
    public var options: UInt8 = 0
    public var reserved: [UInt8] = Array(repeating: 0, count: 11)

    public static let optionSleepDisabled: UInt8 = 0x01
    public static let optionBenchSleep: UInt8 = 0x02
    public static let optionsDefined: UInt8 = optionSleepDisabled | optionBenchSleep
    public static let silentOpenRetractRange: ClosedRange<UInt16> = 300...7200

    /// Sleep even while the board has no 12 V (bench test only).
    public var benchSleep: Bool {
        get { options & Self.optionBenchSleep != 0 }
        set { options = newValue ? options | Self.optionBenchSleep : options & ~Self.optionBenchSleep }
    }

    public var sleepDisabled: Bool {
        get { options & Self.optionSleepDisabled != 0 }
        set { options = newValue ? options | Self.optionSleepDisabled : options & ~Self.optionSleepDisabled }
    }

    public init() {}

    public static var defaults: ConfigBlob { ConfigBlob() }

    public static let defaultRules: [DoorRule] = [
        DoorRule(canID: 0x245, byte: 2, mask: 0xC0, valueOpen: 0x40, valueClosed: 0x80, side: .left),
        DoorRule(canID: 0x245, byte: 2, mask: 0x30, valueOpen: 0x10, valueClosed: 0x20, side: .right),
        DoorRule(canID: 0x245, byte: 2, mask: 0x0C, valueOpen: 0x04, valueClosed: 0x08, side: .left),
        DoorRule(canID: 0x245, byte: 2, mask: 0x03, valueOpen: 0x01, valueClosed: 0x02, side: .right),
    ]

    public var mode: OperatingMode? {
        get { OperatingMode(rawValue: rawMode) }
        set { if let m = newValue { rawMode = m.rawValue } }
    }

    // MARK: Encode / decode

    /// Bytes 0..251 (everything the CRC covers).
    private func body() -> [UInt8] {
        var w = ByteWriter()
        w.u16(Self.magic); w.u16(Self.version); w.u16(UInt16(Self.size)); w.u8(rawMode); w.u8(bitrateIdx)
        w.u16(dwellMs); w.u16(maxRunMs); w.u16(ocCounts); w.u16(ocHoldMs); w.u16(ocBlankMs); w.u16(deadMs)
        w.u16(weldCounts); w.u16(minSupplyDv); w.u16(silentMs); w.u16(silentOpenRetractS)
        w.u8(maxDeploysPerMin); w.u8(UInt8(min(rules.count, 255))); w.u16(retractDelayMs)
        for i in 0..<Self.maxRules {
            if i < rules.count { rules[i].write(&w) } else { w.zeros(16) }
        }
        speed.write(&w)
        w.u8(options)
        w.fixed(reserved, count: 11)
        precondition(w.bytes.count == Self.crcOffset)
        return w.bytes
    }

    /// Full 256-byte blob with the CRC32 at offset 252. Rules beyond 12 are dropped (validate first).
    public func encode() -> [UInt8] {
        var b = body()
        var w = ByteWriter()
        w.u32(CRC32.checksum(b))
        b.append(contentsOf: w.bytes)
        return b
    }

    /// Decodes and checks magic, version, size and CRC (ranges are checked by `validate()`).
    public init(bytes: [UInt8]) throws {
        guard bytes.count >= Self.size else { throw ConfigDecodeError.wrongSize(bytes.count) }
        let blob = Array(bytes.prefix(Self.size))
        var r = ByteReader(blob)
        let magic = try r.u16()
        guard magic == Self.magic else { throw ConfigDecodeError.badMagic(magic) }
        let version = try r.u16()
        guard version == Self.version else { throw ConfigDecodeError.badVersion(version) }
        let size = try r.u16()
        guard size == UInt16(Self.size) else { throw ConfigDecodeError.badSizeField(size) }
        var cr = ByteReader(Array(blob[Self.crcOffset...]))
        let stored = try cr.u32()
        let computed = CRC32.checksum(blob[0..<Self.crcOffset])
        guard stored == computed else { throw ConfigDecodeError.badCRC(stored: stored, computed: computed) }

        rawMode = try r.u8(); bitrateIdx = try r.u8()
        dwellMs = try r.u16(); maxRunMs = try r.u16(); ocCounts = try r.u16(); ocHoldMs = try r.u16()
        ocBlankMs = try r.u16(); deadMs = try r.u16(); weldCounts = try r.u16(); minSupplyDv = try r.u16()
        silentMs = try r.u16(); silentOpenRetractS = try r.u16(); maxDeploysPerMin = try r.u8()
        let n = Int(try r.u8())
        retractDelayMs = try r.u16()
        var all: [DoorRule] = []
        for _ in 0..<Self.maxRules { all.append(try DoorRule(reader: &r)) }
        rules = Array(all.prefix(min(n, Self.maxRules)))
        speed = try SpeedRule(reader: &r)
        options = try r.u8()
        reserved = try r.raw(11)
    }

    // MARK: Validation

    /// Errors that block CFG_COMMIT on the client: the limits written in the spec plus structural rule checks
    /// (values the firmware could not interpret). The device repeats its own checks (reason 2 = range).
    public func validate() -> [ConfigIssue] {
        var issues: [ConfigIssue] = []
        func check(_ ok: Bool, _ field: String, _ msg: String) { if !ok { issues.append(ConfigIssue(field, msg)) } }

        // The CFG_COMMIT range list (spec section 7, fw config.c), then structural checks.
        check(OperatingMode(rawValue: rawMode) != nil, "mode", "must be 0–3")
        check(bitrateIdx <= 2, "bitrate", "must be 500k, 250k or 125k")
        check(dwellMs <= 10000, "dwell_ms", "at most 10000 ms")
        check((500...Self.maxRunHardLimitMs).contains(maxRunMs), "max_run_ms", "500–3500 ms")
        check(ocCounts <= 2300, "oc_counts", "at most 2300")
        check((5...80).contains(ocHoldMs), "oc_hold_ms", "5–80 ms")
        check(ocBlankMs <= 800, "oc_blank_ms", "at most 800 ms")
        check((200...2000).contains(deadMs), "dead_ms", "200–2000 ms")
        check((100...4095).contains(weldCounts), "weld_counts", "100–4095")
        check((90...150).contains(minSupplyDv), "min_supply_dv", "9.0–15.0 V")
        check((500...10000).contains(silentMs), "silent_ms", "500–10000 ms")
        check(silentOpenRetractS == 0 || Self.silentOpenRetractRange.contains(silentOpenRetractS),
              "silent_open_retract_s", "0 (never) or 300–7200 s")
        check((1...24).contains(maxDeploysPerMin), "max_deploys_per_min", "1–24")
        check(rules.count <= Self.maxRules, "rules", "at most 12 rules")
        check(retractDelayMs <= 10000, "retract_delay_ms", "at most 10000 ms")
        check(options & ~Self.optionsDefined == 0, "options", "only bit 0 (sleep disabled) and bit 1 (bench sleep) may be set")
        check(reserved.count == 11, "reserved", "must be 11 bytes")

        for (i, r) in rules.prefix(Self.maxRules).enumerated() {
            let f = "rule \(i + 1)"
            check(r.canID <= 0x7FF, f, "CAN id must be 11-bit (≤ 0x7FF)")
            check(r.byte <= 7, f, "byte must be 0–7")
            check(r.valueOpen & ~r.mask == 0, f, "open value has bits outside the mask")
            check(r.valueClosed & ~r.mask == 0, f, "closed value has bits outside the mask")
            check(r.valueOpen != r.valueClosed, f, "open and closed values must differ")
            check(r.rawSide <= 2, f, "side must be L, R or none")
            check(r.checksum <= 1, f, "checksum must be none or Rivian CRC-8")
            check(r.counterByte <= 7, f, "counter byte must be 0–7")
            check(r.debounce <= 50, f, "debounce at most 50")
            check((50...10000).contains(r.timeoutMs), f, "timeout 50–10000 ms")
        }

        check(speed.canID <= 0x7FF, "speed rule", "CAN id must be 11-bit")
        check(speed.length == 1 || speed.length == 2, "speed rule", "length must be 1 or 2")
        check(Int(speed.byte) + Int(speed.length) <= 8, "speed rule", "byte + length must fit in 8 data bytes")
        return issues
    }

    /// Advisory limits (ARCHITECTURE.md section 5, same table as `wtctl`): shown as warnings, not enforced.
    public func warnings() -> [ConfigIssue] {
        var w: [ConfigIssue] = []
        func adv(_ ok: Bool, _ field: String, _ msg: String) { if !ok { w.append(ConfigIssue(field, msg)) } }
        adv(ocCounts >= 1, "oc_counts", "0 trips the over-current cut at once")
        for (i, r) in rules.prefix(Self.maxRules).enumerated() where r.enabled {
            adv(r.mask != 0, "rule \(i + 1)", "mask is 0")
            adv(r.checksum == 0 || r.byte != 0, "rule \(i + 1)", "byte 0 holds the checksum")
            adv(r.counterMask == 0 || r.counterByte != r.byte || r.counterMask & r.mask == 0, "rule \(i + 1)",
                "counter bits overlap the door bits")
        }
        adv(!speed.enabled || speed.scaleX100 > 0, "speed rule", "scale is 0")
        adv(!speed.enabled || speed.deployMaxKphX100 <= speed.retractAboveKphX100, "speed rule",
            "deploy-max speed above retract-above speed")
        return w
    }

    public var isValid: Bool { validate().isEmpty }
}
