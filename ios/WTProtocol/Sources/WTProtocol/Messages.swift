import Foundation

// MARK: - Types and enums

public enum MessageType: UInt8, Sendable, CaseIterable {
    case hello = 0x01
    case auth = 0x02
    case status = 0x03
    case move = 0x04
    case stop = 0x05
    case setMode = 0x06
    case cfgGet = 0x07
    case cfgSet = 0x08
    case cfgCommit = 0x09
    case logRead = 0x0B
    case busHealth = 0x0C
    case canCensus = 0x0D
    case canSubscribe = 0x0E
    case canSnapshot = 0x0F
    case fwInfo = 0x10
    case confirm = 0x11
    case enterDFU = 0x12
    case reboot = 0x13
    case subscribeStatus = 0x14
    case dfuInfo = 0x20
    case pageCRCs = 0x21
    case data = 0x22
    case pageEnd = 0x23
    case finish = 0x24
    case boot = 0x25

    public var responseType: UInt8 { rawValue | 0x80 }

    /// Client retransmit timeout (spec section 4).
    public var timeout: Duration {
        switch self {
        case .cfgCommit, .setMode, .confirm, .pageEnd, .pageCRCs: return .seconds(3)
        case .finish: return .seconds(6)
        default: return .milliseconds(1500)
        }
    }

    /// DATA is never answered.
    public var expectsResponse: Bool { self != .data }
}

public enum NotificationType: UInt8, Sendable {
    case event = 0xC0
    case status = 0xC1
    case canRecords = 0xC2
}

public let errorFrameType: UInt8 = 0xFF

public enum ErrorCode: UInt8, Sendable, CustomStringConvertible {
    case unsupported = 1, auth, badArg, busy, state, flash, locked, tooBig

    public var description: String {
        switch self {
        case .unsupported: "unsupported"
        case .auth: "auth"
        case .badArg: "bad argument"
        case .busy: "busy"
        case .state: "wrong state"
        case .flash: "flash error"
        case .locked: "locked out"
        case .tooBig: "too big"
        }
    }
}

public enum OperatingMode: UInt8, Sendable, CaseIterable, Identifiable {
    case auto = 0, manual, observe, disabled
    public var id: UInt8 { rawValue }
    public var name: String {
        switch self {
        case .auto: "Auto"
        case .manual: "Manual"
        case .observe: "Observe"
        case .disabled: "Disabled"
        }
    }
}

public struct SideMask: OptionSet, Sendable, Hashable {
    public let rawValue: UInt8
    public init(rawValue: UInt8) { self.rawValue = rawValue }
    public static let left = SideMask(rawValue: 1)
    public static let right = SideMask(rawValue: 2)
    public static let both: SideMask = [.left, .right]
}

public enum MoveDirection: UInt8, Sendable {
    case deploy = 1, retract = 2
}

public enum CfgCommitAction: UInt8, Sendable {
    case validateAndWrite = 0, discard = 1, factoryDefaults = 2
}

// MARK: - Requests

public struct CanSubscription: Equatable, Sendable, Hashable {
    public var id: UInt16
    public var changeMask: [UInt8] // 8
    public var minIntervalMs: UInt16

    public init(id: UInt16, changeMask: [UInt8] = Array(repeating: 0xFF, count: 8), minIntervalMs: UInt16 = 0) {
        self.id = id
        self.changeMask = changeMask
        self.minIntervalMs = minIntervalMs
    }
}

/// Every client → device request (spec sections 5, 6, 8).
public enum Request: Equatable, Sendable {
    case hello(clientNonce: [UInt8])
    case auth
    case status
    case move(sides: SideMask, direction: MoveDirection, force: Bool)
    case stop(sides: SideMask)
    case setMode(OperatingMode)
    case cfgGet(offset: UInt16, length: UInt8)
    case cfgSet(offset: UInt16, bytes: [UInt8])
    case cfgCommit(CfgCommitAction)
    case logRead(from: UInt32, max: UInt8)
    case busHealth
    case canCensus(start: UInt8)
    case canSubscribe([CanSubscription])
    case canSnapshotArm(triggerID: UInt16, pre: UInt8)
    case canSnapshotStatus
    case canSnapshotRead(index: UInt16, max: UInt8)
    /// Op 3: drop a frozen or manual capture and go back to the rolling black box.
    case canSnapshotClear
    case fwInfo
    case confirm
    case enterDFU
    case reboot
    case subscribeStatus(Bool)
    case dfuInfo
    case pageCRCs(first: UInt16, count: UInt8)
    case data(page: UInt16, frag: UInt8, bytes: [UInt8])
    case pageEnd(page: UInt16, crc32: UInt32)
    case finish(size: UInt32, tag: [UInt8])
    case boot

    public var type: MessageType {
        switch self {
        case .hello: .hello
        case .auth: .auth
        case .status: .status
        case .move: .move
        case .stop: .stop
        case .setMode: .setMode
        case .cfgGet: .cfgGet
        case .cfgSet: .cfgSet
        case .cfgCommit: .cfgCommit
        case .logRead: .logRead
        case .busHealth: .busHealth
        case .canCensus: .canCensus
        case .canSubscribe: .canSubscribe
        case .canSnapshotArm, .canSnapshotStatus, .canSnapshotRead, .canSnapshotClear: .canSnapshot
        case .fwInfo: .fwInfo
        case .confirm: .confirm
        case .enterDFU: .enterDFU
        case .reboot: .reboot
        case .subscribeStatus: .subscribeStatus
        case .dfuInfo: .dfuInfo
        case .pageCRCs: .pageCRCs
        case .data: .data
        case .pageEnd: .pageEnd
        case .finish: .finish
        case .boot: .boot
        }
    }

    /// Encodes the payload, enforcing the spec's argument limits.
    public func payload() throws -> [UInt8] {
        var w = ByteWriter()
        switch self {
        case let .hello(cn):
            guard cn.count == 8 else { throw ProtocolError.badLength("cn must be 8 B") }
            w.raw(cn)
        case .auth, .status, .busHealth, .fwInfo, .confirm, .enterDFU, .reboot, .dfuInfo, .boot:
            break
        case let .move(sides, dir, force):
            w.u8(sides.rawValue); w.u8(dir.rawValue); w.bool(force)
        case let .stop(sides):
            w.u8(sides.rawValue)
        case let .setMode(m):
            w.u8(m.rawValue)
        case let .cfgGet(offset, length):
            guard length <= 128, Int(offset) + Int(length) <= ConfigBlob.size else { throw ProtocolError.badValue("cfg range") }
            w.u16(offset); w.u8(length)
        case let .cfgSet(offset, bytes):
            guard (1...128).contains(bytes.count), Int(offset) + bytes.count <= ConfigBlob.size else {
                throw ProtocolError.badValue("cfg range")
            }
            w.u16(offset); w.raw(bytes)
        case let .cfgCommit(a):
            w.u8(a.rawValue)
        case let .logRead(from, max):
            guard max <= 7 else { throw ProtocolError.badValue("log max ≤ 7") }
            w.u32(from); w.u8(max)
        case let .canCensus(start):
            w.u8(start)
        case let .canSubscribe(subs):
            guard subs.count <= 8 else { throw ProtocolError.badValue("≤ 8 subscriptions") }
            w.u8(UInt8(subs.count))
            for s in subs {
                guard s.changeMask.count == 8 else { throw ProtocolError.badLength("change mask 8 B") }
                w.u16(s.id); w.raw(s.changeMask); w.u16(s.minIntervalMs)
            }
        case let .canSnapshotArm(trigger, pre):
            w.u8(0); w.u16(trigger); w.u8(pre)
        case .canSnapshotStatus:
            w.u8(1)
        case .canSnapshotClear:
            w.u8(3)
        case let .canSnapshotRead(index, max):
            guard max <= 8 else { throw ProtocolError.badValue("snapshot max ≤ 8") }
            w.u8(2); w.u16(index); w.u8(max)
        case let .subscribeStatus(on):
            w.bool(on)
        case let .pageCRCs(first, count):
            guard (1...32).contains(count), Int(first) + Int(count) <= DFU.maxPages else { throw ProtocolError.badValue("page range") }
            w.u16(first); w.u8(count)
        case let .data(page, frag, bytes):
            guard page < DFU.maxPages, frag < 8, bytes.count == DFU.fragmentSize else { throw ProtocolError.badValue("DATA args") }
            w.u16(page); w.u8(frag); w.raw(bytes)
        case let .pageEnd(page, crc):
            w.u16(page); w.u32(crc)
        case let .finish(size, tag):
            guard tag.count == 32 else { throw ProtocolError.badLength("tag 32 B") }
            w.u32(size); w.raw(tag)
        }
        return w.bytes
    }

    /// Decodes a request (device side / tests). Applies the same bounds as `payload()`.
    public static func decode(type rawType: UInt8, payload: [UInt8]) throws -> Request {
        guard let type = MessageType(rawValue: rawType) else { throw ProtocolError.unknownType(rawType) }
        var r = ByteReader(payload)
        func done() throws { if r.remaining != 0 { throw ProtocolError.badLength("trailing bytes") } }
        let req: Request
        switch type {
        case .hello: req = .hello(clientNonce: try r.raw(8))
        case .auth: req = .auth
        case .status: req = .status
        case .move:
            let s = try r.u8(), d = try r.u8(), f = try r.bool()
            guard let dir = MoveDirection(rawValue: d), s & ~3 == 0, s != 0 else { throw ProtocolError.badValue("move") }
            req = .move(sides: SideMask(rawValue: s), direction: dir, force: f)
        case .stop: req = .stop(sides: SideMask(rawValue: try r.u8()))
        case .setMode:
            guard let m = OperatingMode(rawValue: try r.u8()) else { throw ProtocolError.badValue("mode") }
            req = .setMode(m)
        case .cfgGet: req = .cfgGet(offset: try r.u16(), length: try r.u8())
        case .cfgSet:
            let off = try r.u16()
            req = .cfgSet(offset: off, bytes: r.rest())
        case .cfgCommit:
            guard let a = CfgCommitAction(rawValue: try r.u8()) else { throw ProtocolError.badValue("action") }
            req = .cfgCommit(a)
        case .logRead: req = .logRead(from: try r.u32(), max: try r.u8())
        case .busHealth: req = .busHealth
        case .canCensus: req = .canCensus(start: try r.u8())
        case .canSubscribe:
            let n = Int(try r.u8())
            var subs: [CanSubscription] = []
            for _ in 0..<n {
                subs.append(CanSubscription(id: try r.u16(), changeMask: try r.raw(8), minIntervalMs: try r.u16()))
            }
            req = .canSubscribe(subs)
        case .canSnapshot:
            switch try r.u8() {
            case 0: req = .canSnapshotArm(triggerID: try r.u16(), pre: try r.u8())
            case 1: req = .canSnapshotStatus
            case 2: req = .canSnapshotRead(index: try r.u16(), max: try r.u8())
            case 3: req = .canSnapshotClear
            default: throw ProtocolError.badValue("snapshot op")
            }
        case .fwInfo: req = .fwInfo
        case .confirm: req = .confirm
        case .enterDFU: req = .enterDFU
        case .reboot: req = .reboot
        case .subscribeStatus: req = .subscribeStatus(try r.bool())
        case .dfuInfo: req = .dfuInfo
        case .pageCRCs: req = .pageCRCs(first: try r.u16(), count: try r.u8())
        case .data: req = .data(page: try r.u16(), frag: try r.u8(), bytes: try r.raw(DFU.fragmentSize))
        case .pageEnd: req = .pageEnd(page: try r.u16(), crc32: try r.u32())
        case .finish: req = .finish(size: try r.u32(), tag: try r.raw(32))
        case .boot: req = .boot
        }
        try done()
        _ = try req.payload() // re-validate bounds
        return req
    }
}

// MARK: - Response payloads

/// A payload that can be encoded and decoded. Decoders accept longer payloads (structs are append-only).
public protocol WirePayload: Equatable, Sendable {
    init(payload: [UInt8]) throws
    func encode() -> [UInt8]
}

public struct OkResponse: WirePayload {
    public var ok: UInt8
    public init(ok: UInt8 = 0) { self.ok = ok }
    public init(payload: [UInt8]) throws { var r = ByteReader(payload); ok = try r.u8() }
    public func encode() -> [UInt8] { [ok] }
}

public struct ErrorResponse: WirePayload, Error {
    public var requestType: UInt8
    public var rawCode: UInt8
    public var code: ErrorCode? { ErrorCode(rawValue: rawCode) }

    public init(requestType: UInt8, code: ErrorCode) { self.requestType = requestType; self.rawCode = code.rawValue }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        requestType = try r.u8(); rawCode = try r.u8()
    }
    public func encode() -> [UInt8] { [requestType, rawCode] }
}

public struct Capabilities: OptionSet, Sendable, Hashable {
    public let rawValue: UInt32
    public init(rawValue: UInt32) { self.rawValue = rawValue }
    public static let appProtocol = Capabilities(rawValue: 1 << 0)
    public static let dfu = Capabilities(rawValue: 1 << 1)
    public static let canSubscribe = Capabilities(rawValue: 1 << 2)
    public static let canSnapshot = Capabilities(rawValue: 1 << 3)
    public static let eventLog = Capabilities(rawValue: 1 << 4)
}

public enum ImageMode: UInt8, Sendable { case app = 0, bootloader = 1 }

public struct FirmwareVersion: Equatable, Hashable, Sendable, Comparable, CustomStringConvertible {
    public var raw: UInt32
    public init(raw: UInt32) { self.raw = raw }
    public init(major: Int, minor: Int, patch: Int) {
        raw = UInt32(major & 0xFFFF) << 16 | UInt32(minor & 0xFF) << 8 | UInt32(patch & 0xFF)
    }
    /// Parses "x.y.z" (a leading "v" is allowed).
    public init?(string: String) {
        let parts = string.trimmingCharacters(in: .whitespaces).trimmingCharacters(in: CharacterSet(charactersIn: "vV"))
            .split(separator: ".").map { Int($0) }
        guard parts.count == 3, let a = parts[0], let b = parts[1], let c = parts[2],
              (0...0xFFFF).contains(a), (0...255).contains(b), (0...255).contains(c) else { return nil }
        self.init(major: a, minor: b, patch: c)
    }
    public var major: Int { Int(raw >> 16) }
    public var minor: Int { Int((raw >> 8) & 0xFF) }
    public var patch: Int { Int(raw & 0xFF) }
    public var description: String { "\(major).\(minor).\(patch)" }
    public static func < (a: Self, b: Self) -> Bool { a.raw < b.raw }
}

public struct HelloResponse: WirePayload {
    public static let size = 41
    public var deviceNonce: [UInt8]
    public var protoMajor: UInt8
    public var protoMinor: UInt8
    public var rawMode: UInt8
    public var caps: Capabilities
    public var hwID: UInt16
    public var fwVersion: FirmwareVersion
    public var git: UInt32
    public var serial: String

    public var mode: ImageMode? { ImageMode(rawValue: rawMode) }

    public init(deviceNonce: [UInt8], protoMajor: UInt8 = 2, protoMinor: UInt8 = 0, mode: ImageMode, caps: Capabilities,
                hwID: UInt16 = 0x0D75, fwVersion: FirmwareVersion, git: UInt32, serial: String) {
        self.deviceNonce = deviceNonce; self.protoMajor = protoMajor; self.protoMinor = protoMinor
        self.rawMode = mode.rawValue; self.caps = caps; self.hwID = hwID; self.fwVersion = fwVersion
        self.git = git; self.serial = serial
    }

    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        deviceNonce = try r.raw(8); protoMajor = try r.u8(); protoMinor = try r.u8(); rawMode = try r.u8()
        caps = Capabilities(rawValue: try r.u32()); hwID = try r.u16()
        fwVersion = FirmwareVersion(raw: try r.u32()); git = try r.u32()
        serial = nulPaddedString(try r.raw(16))
    }

    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.fixed(deviceNonce, count: 8); w.u8(protoMajor); w.u8(protoMinor); w.u8(rawMode); w.u32(caps.rawValue)
        w.u16(hwID); w.u32(fwVersion.raw); w.u32(git); w.fixed(Array(serial.utf8), count: 16)
        return w.bytes
    }
}

public struct SlotInfo: Equatable, Sendable {
    public static let size = 20
    public var valid: Bool
    public var confirmed: Bool
    public var triesLeft: UInt8
    public var bad: Bool
    public var seq: UInt32
    public var version: FirmwareVersion
    public var git: UInt32
    public var size: UInt32

    public init(valid: Bool = false, confirmed: Bool = false, triesLeft: UInt8 = 0, bad: Bool = false, seq: UInt32 = 0,
                version: FirmwareVersion = .init(raw: 0), git: UInt32 = 0, size: UInt32 = 0) {
        self.valid = valid; self.confirmed = confirmed; self.triesLeft = triesLeft; self.bad = bad
        self.seq = seq; self.version = version; self.git = git; self.size = size
    }

    init(reader r: inout ByteReader) throws {
        valid = try r.bool(); confirmed = try r.bool(); triesLeft = try r.u8(); bad = try r.bool()
        seq = try r.u32(); version = FirmwareVersion(raw: try r.u32()); git = try r.u32(); size = try r.u32()
    }

    func write(_ w: inout ByteWriter) {
        w.bool(valid); w.bool(confirmed); w.u8(triesLeft); w.bool(bad)
        w.u32(seq); w.u32(version.raw); w.u32(git); w.u32(size)
    }
}

public enum Slot: UInt8, Sendable, CaseIterable, CustomStringConvertible {
    case a = 0, b = 1
    public var description: String { self == .a ? "A" : "B" }
    public var other: Slot { self == .a ? .b : .a }
}

public struct FwInfo: WirePayload {
    public static let size = 50
    public var rawRunningSlot: UInt8
    public var bootVersion: FirmwareVersion
    public var slotA: SlotInfo
    public var slotB: SlotInfo
    public var resetReason: UInt8
    public var bootCount: UInt32

    /// nil when the bootloader answers (0xFF).
    public var runningSlot: Slot? { Slot(rawValue: rawRunningSlot) }
    public var inBootloader: Bool { rawRunningSlot == 0xFF }
    public var reset: ResetReason? { ResetReason(rawValue: resetReason) }
    public subscript(slot: Slot) -> SlotInfo { slot == .a ? slotA : slotB }

    public init(runningSlot: Slot?, bootVersion: FirmwareVersion, slotA: SlotInfo, slotB: SlotInfo,
                resetReason: UInt8 = 0, bootCount: UInt32 = 0) {
        self.rawRunningSlot = runningSlot?.rawValue ?? 0xFF; self.bootVersion = bootVersion
        self.slotA = slotA; self.slotB = slotB; self.resetReason = resetReason; self.bootCount = bootCount
    }

    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        rawRunningSlot = try r.u8(); bootVersion = FirmwareVersion(raw: try r.u32())
        slotA = try SlotInfo(reader: &r); slotB = try SlotInfo(reader: &r)
        resetReason = try r.u8(); bootCount = try r.u32()
    }

    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u8(rawRunningSlot); w.u32(bootVersion.raw); slotA.write(&w); slotB.write(&w); w.u8(resetReason); w.u32(bootCount)
        return w.bytes
    }
}

// MARK: Status

public enum DoorState: UInt8, Sendable {
    case invalid = 0, open = 1, closed = 2
    init(field: UInt8) { self = DoorState(rawValue: field & 3) ?? .invalid }
}

public enum Door: Int, CaseIterable, Sendable, Identifiable {
    case frontLeft = 0, frontRight, rearLeft, rearRight
    public var id: Int { rawValue }
    public var shift: UInt8 { UInt8(6 - 2 * rawValue) }
    public var shortName: String { ["FL", "FR", "RL", "RR"][rawValue] }
}

public struct Doors: Equatable, Sendable {
    public var raw: UInt8
    public init(raw: UInt8) { self.raw = raw }
    public subscript(door: Door) -> DoorState {
        get { DoorState(field: raw >> door.shift) }
        set { raw = (raw & ~(3 << door.shift)) | (newValue.rawValue << door.shift) }
    }
}

public enum MotorState: UInt8, Sendable {
    case unknown = 0, deploying, deployed, retracting, retracted, fault
    public var name: String {
        switch self {
        case .unknown: "Unknown"
        case .deploying: "Deploying"
        case .deployed: "Deployed"
        case .retracting: "Retracting"
        case .retracted: "Retracted"
        case .fault: "Fault"
        }
    }
}

public enum MotorFault: UInt8, Sendable {
    case none = 0, weld, rate
    public var name: String { ["None", "Relay weld", "Rate limit"][Int(rawValue)] }
}

public enum EndReason: UInt8, Sendable {
    case none = 0, timer, overcurrent, stop, inhibit, reverse
    public var name: String { ["—", "Timer", "Overcurrent", "Stop", "Inhibit", "Reverse"][Int(rawValue)] }
}

public struct StatusFlags: OptionSet, Sendable {
    public let rawValue: UInt8
    public init(rawValue: UInt8) { self.rawValue = rawValue }
    public static let canAlive = StatusFlags(rawValue: 1 << 0)
    public static let inhibit = StatusFlags(rawValue: 1 << 1)
    public static let pb14 = StatusFlags(rawValue: 1 << 2)
    public static let safeMode = StatusFlags(rawValue: 1 << 3)
    public static let imageUnconfirmed = StatusFlags(rawValue: 1 << 4)
    public static let speedValid = StatusFlags(rawValue: 1 << 5)
    public static let sessionAuth = StatusFlags(rawValue: 1 << 6)
    /// Supply < 5.0 V: board fed from the 3.3 V debug header (bench); the app does not sleep while set.
    public static let no12V = StatusFlags(rawValue: 1 << 7)
}

/// FW_INFO `reset_reason`.
public enum ResetReason: UInt8, Sendable {
    case unknown = 0, powerOn, resetPin, software, independentWatchdog, windowWatchdog, lowPower
    public var name: String {
        ["Unknown", "Power-on / brown-out", "Reset pin", "Software", "Watchdog (IWDG)", "Watchdog (WWDG)", "Low-power"][Int(rawValue)]
    }
}

/// `struct status` v1 (64 B, append-only).
public struct DeviceStatus: WirePayload {
    public static let size = 64

    public var uptimeS: UInt32 = 0
    public var rawMode: UInt8 = 0
    public var flags: StatusFlags = []
    public var doors = Doors(raw: 0)
    public var rawStateL: UInt8 = 0
    public var rawStateR: UInt8 = 0
    public var rawFaultL: UInt8 = 0
    public var rawFaultR: UInt8 = 0
    public var rawEndL: UInt8 = 0
    public var rawEndR: UInt8 = 0
    /// Byte 13: times the ADC/timer/DMA chain was restarted since boot (saturates at 255).
    public var adcRestarts: UInt8 = 0
    public var supplyDv: UInt16 = 0
    public var tempC: Int8 = 0
    public var currentL: UInt16 = 0
    public var currentR: UInt16 = 0
    public var peakL: UInt16 = 0
    public var peakR: UInt16 = 0
    public var runsL: UInt32 = 0
    public var runsR: UInt32 = 0
    public var timeoutsL: UInt32 = 0
    public var timeoutsR: UInt32 = 0
    public var canFps: UInt16 = 0
    public var canLastAgeMs: UInt16 = 0
    public var canRec: UInt8 = 0
    public var canLec: UInt8 = 0
    public var speedKphX100: UInt16 = 0
    public var fwVersion = FirmwareVersion(raw: 0)
    public var logHead: UInt32 = 0
    public var bitrateIdx: UInt8 = 0

    public init() {}

    public var mode: OperatingMode? { OperatingMode(rawValue: rawMode) }
    public var stateL: MotorState { MotorState(rawValue: rawStateL) ?? .unknown }
    public var stateR: MotorState { MotorState(rawValue: rawStateR) ?? .unknown }
    public var faultL: MotorFault { MotorFault(rawValue: rawFaultL) ?? .none }
    public var faultR: MotorFault { MotorFault(rawValue: rawFaultR) ?? .none }
    public var endL: EndReason { EndReason(rawValue: rawEndL) ?? .none }
    public var endR: EndReason { EndReason(rawValue: rawEndR) ?? .none }
    public var supplyVolts: Double { Double(supplyDv) / 10 }
    public var speedKph: Double { Double(speedKphX100) / 100 }
    public var hasFault: Bool {
        rawFaultL != 0 || rawFaultR != 0 || stateL == .fault || stateR == .fault || flags.contains(.safeMode)
    }

    public init(payload: [UInt8]) throws {
        guard payload.count >= Self.size else { throw ProtocolError.truncated(needed: Self.size, available: payload.count) }
        var r = ByteReader(payload)
        uptimeS = try r.u32(); rawMode = try r.u8(); flags = StatusFlags(rawValue: try r.u8())
        doors = Doors(raw: try r.u8())
        rawStateL = try r.u8(); rawStateR = try r.u8(); rawFaultL = try r.u8(); rawFaultR = try r.u8()
        rawEndL = try r.u8(); rawEndR = try r.u8(); adcRestarts = try r.u8()
        supplyDv = try r.u16(); tempC = try r.i8(); try r.skip(1)
        currentL = try r.u16(); currentR = try r.u16(); peakL = try r.u16(); peakR = try r.u16()
        runsL = try r.u32(); runsR = try r.u32(); timeoutsL = try r.u32(); timeoutsR = try r.u32()
        canFps = try r.u16(); canLastAgeMs = try r.u16(); canRec = try r.u8(); canLec = try r.u8()
        speedKphX100 = try r.u16(); fwVersion = FirmwareVersion(raw: try r.u32()); logHead = try r.u32()
        bitrateIdx = try r.u8()
    }

    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u32(uptimeS); w.u8(rawMode); w.u8(flags.rawValue); w.u8(doors.raw)
        w.u8(rawStateL); w.u8(rawStateR); w.u8(rawFaultL); w.u8(rawFaultR); w.u8(rawEndL); w.u8(rawEndR); w.u8(adcRestarts)
        w.u16(supplyDv); w.i8(tempC); w.u8(0)
        w.u16(currentL); w.u16(currentR); w.u16(peakL); w.u16(peakR)
        w.u32(runsL); w.u32(runsR); w.u32(timeoutsL); w.u32(timeoutsR)
        w.u16(canFps); w.u16(canLastAgeMs); w.u8(canRec); w.u8(canLec)
        w.u16(speedKphX100); w.u32(fwVersion.raw); w.u32(logHead); w.u8(bitrateIdx); w.zeros(5)
        return w.bytes
    }
}

// MARK: Config transfer

public struct CfgGetResponse: WirePayload {
    public var offset: UInt16
    public var bytes: [UInt8]
    public init(offset: UInt16, bytes: [UInt8]) { self.offset = offset; self.bytes = bytes }
    public init(payload: [UInt8]) throws { var r = ByteReader(payload); offset = try r.u16(); bytes = r.rest() }
    public func encode() -> [UInt8] { var w = ByteWriter(); w.u16(offset); w.raw(bytes); return w.bytes }
}

public struct CfgCommitResponse: WirePayload {
    public enum Reason: UInt8, Sendable { case ok = 0, crcMagicVersionSize, range, flash }
    public var ok: UInt8
    public var rawReason: UInt8
    public var reason: Reason? { Reason(rawValue: rawReason) }
    public init(ok: UInt8 = 0, reason: Reason) { self.ok = ok; self.rawReason = reason.rawValue }
    public init(payload: [UInt8]) throws { var r = ByteReader(payload); ok = try r.u8(); rawReason = try r.u8() }
    public func encode() -> [UInt8] { [ok, rawReason] }
}

// MARK: Event log

public enum EventType: UInt8, Sendable {
    case boot = 1, door, moveStart, moveEnd, fault, canSilent, mode, cfg, ota, sleep, wake, ruleStale, snapshot
    public var name: String {
        switch self {
        case .boot: "BOOT"
        case .door: "DOOR"
        case .moveStart: "MOVE_START"
        case .moveEnd: "MOVE_END"
        case .fault: "FAULT"
        case .canSilent: "CAN_SILENT"
        case .mode: "MODE"
        case .cfg: "CFG"
        case .ota: "OTA"
        case .sleep: "SLEEP"
        case .wake: "WAKE"
        case .ruleStale: "RULE_STALE"
        case .snapshot: "SNAPSHOT"
        }
    }
}

/// MOVE_START `b`: why the move started.
public enum MoveCause: UInt32, Sendable {
    case door = 0, command, canSilent, reversal, bootRecovery, speed
    public var name: String {
        ["door", "command", "CAN-silent rule", "reversal", "boot recovery", "speed rule"][Int(rawValue)]
    }
}

/// WAKE `a`: what woke the device.
public enum WakeSource: UInt16, Sendable {
    case pa0 = 0, rtcListen, reset, canRxEdge
    public var name: String { ["PA0", "RTC listen heard traffic", "reset/boot", "CAN RX edge"][Int(rawValue)] }
}

/// SLEEP `a`.
public enum SleepReason: UInt16, Sendable {
    case busIdle = 1
    public var name: String { "bus idle" }
}

/// Black-box freeze reason: CAN_SNAPSHOT status `reason` and SNAPSHOT record `a`.
public enum SnapshotReason: UInt8, Sendable {
    case manual = 0, canSilentMove, ruleTimeoutDeployed, checkBurst, retractAfterWake
    public var name: String {
        switch self {
        case .manual: "manual capture"
        case .canSilentMove: "move started by the CAN-silent rule"
        case .ruleTimeoutDeployed: "door rule timed out while deployed/deploying"
        case .checkBurst: "≥ 5 checksum/counter failures in 1 s"
        case .retractAfterWake: "retract within 10 s of a wake"
        }
    }
    public static func name(_ raw: UInt8) -> String { SnapshotReason(rawValue: raw)?.name ?? "reason \(raw)" }
}

public struct LogRecord: WirePayload, Identifiable, Hashable {
    public static let size = 16
    /// Latency fields of WAKE saturate at 0xFFFF, which means "none".
    public static let latencyNone: UInt16 = 0xFFFF
    public var timeS: UInt32
    public var seq: UInt32
    public var rawType: UInt8
    public var side: UInt8
    public var a: UInt16
    public var b: UInt32

    public var id: UInt32 { seq }
    public var type: EventType? { EventType(rawValue: rawType) }
    public var typeName: String { type?.name ?? "T\(rawType)" }

    public init(timeS: UInt32, seq: UInt32, type: EventType, side: UInt8 = 0, a: UInt16 = 0, b: UInt32 = 0) {
        self.timeS = timeS; self.seq = seq; self.rawType = type.rawValue; self.side = side; self.a = a; self.b = b
    }

    public init(timeS: UInt32, seq: UInt32, rawType: UInt8, side: UInt8 = 0, a: UInt16 = 0, b: UInt32 = 0) {
        self.timeS = timeS; self.seq = seq; self.rawType = rawType; self.side = side; self.a = a; self.b = b
    }

    init(reader r: inout ByteReader) throws {
        timeS = try r.u32(); seq = try r.u32(); rawType = try r.u8(); side = try r.u8(); a = try r.u16(); b = try r.u32()
    }

    public init(payload: [UInt8]) throws { var r = ByteReader(payload); try self.init(reader: &r) }

    func write(_ w: inout ByteWriter) {
        w.u32(timeS); w.u32(seq); w.u8(rawType); w.u8(side); w.u16(a); w.u32(b)
    }

    public func encode() -> [UInt8] { var w = ByteWriter(); write(&w); return w.bytes }

    // MARK: Typed accessors (nil when the record is of another type)

    /// MOVE_START cause.
    public var moveCause: MoveCause? { type == .moveStart ? MoveCause(rawValue: b) : nil }
    /// WAKE source.
    public var wakeSource: WakeSource? { type == .wake ? WakeSource(rawValue: a) : nil }
    /// WAKE: ms from the wake to the first CAN frame (nil = none / saturated).
    public var wakeFirstFrameMs: UInt16? {
        guard type == .wake else { return nil }
        let v = UInt16(truncatingIfNeeded: b)
        return v == Self.latencyNone ? nil : v
    }
    /// WAKE: ms from the wake to the first valid door reading (nil = none / saturated).
    public var wakeFirstDoorMs: UInt16? {
        guard type == .wake else { return nil }
        let v = UInt16(truncatingIfNeeded: b >> 16)
        return v == Self.latencyNone ? nil : v
    }
    /// SLEEP: ms since the last CAN frame.
    public var sleepIdleMs: UInt32? { type == .sleep ? b : nil }
    /// CAN_SILENT: last accepted raw door byte of rules 0..3.
    public var silentRawDoorBytes: [UInt8]? {
        type == .canSilent ? (0..<4).map { UInt8(truncatingIfNeeded: b >> (8 * $0)) } : nil
    }
    /// RULE_STALE: true = stale, false = valid again.
    public var ruleStale: Bool? { type == .ruleStale ? a != 0 : nil }
    /// RULE_STALE: door value (for a stale record the last valid one).
    public var ruleStaleDoor: DoorState? { type == .ruleStale ? DoorState(field: UInt8(truncatingIfNeeded: b)) : nil }
    /// RULE_STALE: last raw byte.
    public var ruleStaleRaw: UInt8? { type == .ruleStale ? UInt8(truncatingIfNeeded: b >> 8) : nil }
    /// SNAPSHOT: freeze reason.
    public var snapshotReason: SnapshotReason? { type == .snapshot ? SnapshotReason(rawValue: UInt8(truncatingIfNeeded: a)) : nil }

    private static func ruleName(_ i: UInt8) -> String {
        i < 4 ? "rule \(i) (\(Door(rawValue: Int(i))!.shortName))" : "rule \(i)"
    }

    private static func doorWord(_ v: DoorState) -> String { v == .open ? "open" : v == .closed ? "closed" : "invalid" }

    private static func ms(_ v: UInt16?) -> String { v.map { "\($0) ms" } ?? "none" }

    /// Human readable summary.
    public var summary: String {
        let sideName = side == 0 ? "left" : side == 1 ? "right" : "side \(side)"
        switch type {
        case .boot:
            let rr = ResetReason(rawValue: UInt8(truncatingIfNeeded: a))?.name ?? "\(a)"
            return "Boot (\(rr)), fw \(FirmwareVersion(raw: b))"
        case .door:
            let door = Door(rawValue: Int(side))?.shortName ?? "door \(side)"
            return "Door \(door) → \(Self.doorWord(DoorState(field: UInt8(truncatingIfNeeded: a))))"
        case .moveStart:
            let cause = MoveCause(rawValue: b)?.name ?? "cause \(b)"
            return "Move start \(sideName): \(a == 1 ? "deploy" : a == 2 ? "retract" : "dir \(a)") (\(cause))"
        case .moveEnd:
            let reason = EndReason(rawValue: UInt8(truncatingIfNeeded: a))?.name ?? "\(a)"
            return "Move end \(sideName): \(reason), peak \(b >> 16), \(b & 0xFFFF) ms"
        case .fault: return "Fault \(sideName): \(MotorFault(rawValue: UInt8(truncatingIfNeeded: a))?.name ?? "\(a)")"
        case .canSilent:
            let raw = (silentRawDoorBytes ?? []).map { String(format: "%02X", $0) }.joined(separator: " ")
            return (a == 1 ? "CAN silent" : "CAN back") + ", last door bytes \(raw)"
        case .mode: return "Mode → \(OperatingMode(rawValue: UInt8(truncatingIfNeeded: a))?.name ?? "\(a)")"
        case .cfg: return "Config (reason \(a))"
        case .ota: return (a == 0 ? "OTA confirmed" : "OTA rollback") + ", slot \(Slot(rawValue: side)?.description ?? "\(side)"), seq \(b)"
        case .sleep:
            return "Sleep (\(SleepReason(rawValue: a)?.name ?? "reason \(a)")), \(b) ms since last CAN frame"
        case .wake:
            let src = WakeSource(rawValue: a)?.name ?? "source \(a)"
            return "Wake (\(src)): first CAN frame \(Self.ms(wakeFirstFrameMs)), first door reading \(Self.ms(wakeFirstDoorMs))"
        case .ruleStale:
            let door = Self.doorWord(ruleStaleDoor ?? .invalid)
            let raw = String(format: "%02X", ruleStaleRaw ?? 0)
            return a != 0
                ? "\(Self.ruleName(side).capitalizedFirst) stale (last valid \(door), raw \(raw))"
                : "\(Self.ruleName(side).capitalizedFirst) valid again (\(door), raw \(raw))"
        case .snapshot:
            return "Black box frozen: \(SnapshotReason.name(UInt8(truncatingIfNeeded: a))), \(b) frames in ring"
        case nil: return "Event type \(rawType) side \(side) a=\(a) b=\(b)"
        }
    }
}

private extension String {
    var capitalizedFirst: String { prefix(1).uppercased() + dropFirst() }
}

public struct LogReadResponse: WirePayload {
    public var head: UInt32
    public var oldest: UInt32
    public var records: [LogRecord]
    public init(head: UInt32, oldest: UInt32, records: [LogRecord]) { self.head = head; self.oldest = oldest; self.records = records }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        head = try r.u32(); oldest = try r.u32()
        let n = Int(try r.u8())
        records = try (0..<n).map { _ in try LogRecord(reader: &r) }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u32(head); w.u32(oldest); w.u8(UInt8(records.count)); records.forEach { $0.write(&w) }
        return w.bytes
    }
}

// MARK: Bus health / CAN

public struct RuleHealth: Equatable, Sendable {
    public var ageMs: UInt16
    public var value: UInt8
    public var checksumFailures: UInt16
    public var counterFailures: UInt16
    public init(ageMs: UInt16, value: UInt8, checksumFailures: UInt16, counterFailures: UInt16) {
        self.ageMs = ageMs; self.value = value; self.checksumFailures = checksumFailures; self.counterFailures = counterFailures
    }
}

public struct BusHealth: WirePayload {
    public var bitrateIdx: UInt8
    public var fps: UInt16
    public var lastAgeMs: UInt16
    public var rec: UInt8
    public var tec: UInt8
    public var lec: UInt8
    public var overruns: UInt32
    public var frames: UInt32
    public var rules: [RuleHealth]
    /// Diagnostics extension (2026-12-19); nil when the firmware does not send it.
    public var diagnostics: BusDiagnostics?

    public init(bitrateIdx: UInt8, fps: UInt16, lastAgeMs: UInt16, rec: UInt8, tec: UInt8, lec: UInt8,
                overruns: UInt32, frames: UInt32, rules: [RuleHealth], diagnostics: BusDiagnostics? = nil) {
        self.bitrateIdx = bitrateIdx; self.fps = fps; self.lastAgeMs = lastAgeMs; self.rec = rec; self.tec = tec
        self.lec = lec; self.overruns = overruns; self.frames = frames; self.rules = rules; self.diagnostics = diagnostics
    }

    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        bitrateIdx = try r.u8(); fps = try r.u16(); lastAgeMs = try r.u16(); rec = try r.u8(); tec = try r.u8()
        lec = try r.u8(); overruns = try r.u32(); frames = try r.u32()
        let n = Int(try r.u8())
        rules = try (0..<n).map { _ in
            RuleHealth(ageMs: try r.u16(), value: try r.u8(), checksumFailures: try r.u16(), counterFailures: try r.u16())
        }
        if r.remaining >= 16 + n {
            diagnostics = BusDiagnostics(wakes: try r.u32(), sleeps: try r.u32(), silentEpisodes: try r.u32(),
                                         longestSilentMs: try r.u32(), staleEpisodes: try r.raw(n))
        } else {
            diagnostics = nil
        }
    }

    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u8(bitrateIdx); w.u16(fps); w.u16(lastAgeMs); w.u8(rec); w.u8(tec); w.u8(lec); w.u32(overruns); w.u32(frames)
        w.u8(UInt8(rules.count))
        for h in rules { w.u16(h.ageMs); w.u8(h.value); w.u16(h.checksumFailures); w.u16(h.counterFailures) }
        if let d = diagnostics {
            w.u32(d.wakes); w.u32(d.sleeps); w.u32(d.silentEpisodes); w.u32(d.longestSilentMs)
            w.fixed(d.staleEpisodes, count: rules.count)
        }
        return w.bytes
    }
}

/// BUS_HEALTH diagnostics extension: sleep/wake and bus-loss counters since boot, stale episodes per rule.
public struct BusDiagnostics: Equatable, Sendable {
    public var wakes: UInt32
    public var sleeps: UInt32
    public var silentEpisodes: UInt32
    /// Longest whole-bus silence (includes a silence still in progress).
    public var longestSilentMs: UInt32
    /// Per rule, saturating at 255.
    public var staleEpisodes: [UInt8]
    public init(wakes: UInt32, sleeps: UInt32, silentEpisodes: UInt32, longestSilentMs: UInt32, staleEpisodes: [UInt8]) {
        self.wakes = wakes; self.sleeps = sleeps; self.silentEpisodes = silentEpisodes
        self.longestSilentMs = longestSilentMs; self.staleEpisodes = staleEpisodes
    }
}

public enum Bitrate: UInt8, Sendable, CaseIterable, Identifiable {
    case k500 = 0, k250, k125
    public var id: UInt8 { rawValue }
    public var name: String { ["500 kbit/s", "250 kbit/s", "125 kbit/s"][Int(rawValue)] }
}

public struct CensusEntry: Equatable, Sendable, Identifiable, Hashable {
    public var id: UInt16
    public var count: UInt32
    public var periodMs: UInt16
    public var dlc: UInt8
    public var data: [UInt8] // 8
    public init(id: UInt16, count: UInt32, periodMs: UInt16, dlc: UInt8, data: [UInt8]) {
        self.id = id; self.count = count; self.periodMs = periodMs; self.dlc = dlc; self.data = data
    }
}

public struct CanCensusResponse: WirePayload {
    public var total: UInt8
    public var start: UInt8
    public var entries: [CensusEntry]
    public init(total: UInt8, start: UInt8, entries: [CensusEntry]) { self.total = total; self.start = start; self.entries = entries }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        total = try r.u8(); start = try r.u8()
        let n = Int(try r.u8())
        entries = try (0..<n).map { _ in
            CensusEntry(id: try r.u16(), count: try r.u32(), periodMs: try r.u16(), dlc: try r.u8(), data: try r.raw(8))
        }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u8(total); w.u8(start); w.u8(UInt8(entries.count))
        for e in entries { w.u16(e.id); w.u32(e.count); w.u16(e.periodMs); w.u8(e.dlc); w.fixed(e.data, count: 8) }
        return w.bytes
    }
}

/// CAN_SNAPSHOT op 0/1/3 response: 10 bytes (older firmware: the first 3; the rest then reads as 0).
public struct SnapshotStateResponse: WirePayload {
    public static let size = 10
    public enum State: UInt8, Sendable {
        case idle = 0, armed, done, rolling, freezing
        public var name: String { ["idle", "armed", "frozen", "rolling", "freezing"][Int(rawValue)] }
    }
    public var rawState: UInt8
    public var count: UInt16
    /// 0 for a manual capture (and while idle/rolling), else `SnapshotReason`.
    public var rawReason: UInt8
    /// Index (read order, oldest first) of the first frame at or after the trigger.
    public var triggerIndex: UInt16
    /// Time since the trigger (0 while idle or rolling).
    public var triggerAgeMs: UInt32
    /// False when the device sent the old 3-byte form.
    public var hasTriggerInfo: Bool

    public var state: State? { State(rawValue: rawState) }
    public var reason: SnapshotReason? { SnapshotReason(rawValue: rawReason) }
    /// A frozen ring with frames to read (state 2).
    public var isFrozen: Bool { rawState == State.done.rawValue }
    /// The automatic black box was frozen by a trigger (not a manual capture).
    public var isAutomatic: Bool { rawReason != 0 }

    public init(state: State, count: UInt16, reason: UInt8 = 0, triggerIndex: UInt16 = 0, triggerAgeMs: UInt32 = 0) {
        rawState = state.rawValue; self.count = count; rawReason = reason; self.triggerIndex = triggerIndex
        self.triggerAgeMs = triggerAgeMs; hasTriggerInfo = true
    }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        rawState = try r.u8(); count = try r.u16()
        if r.remaining >= 7 {
            rawReason = try r.u8(); triggerIndex = try r.u16(); triggerAgeMs = try r.u32(); hasTriggerInfo = true
        } else {
            rawReason = 0; triggerIndex = 0; triggerAgeMs = 0; hasTriggerInfo = false
        }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter(); w.u8(rawState); w.u16(count)
        if hasTriggerInfo { w.u8(rawReason); w.u16(triggerIndex); w.u32(triggerAgeMs) }
        return w.bytes
    }
}

public struct SnapshotFrame: Equatable, Sendable, Hashable {
    public var tMs: UInt32
    public var id: UInt16
    public var dlc: UInt8
    public var data: [UInt8]
    public init(tMs: UInt32, id: UInt16, dlc: UInt8, data: [UInt8]) { self.tMs = tMs; self.id = id; self.dlc = dlc; self.data = data }
}

public struct SnapshotReadResponse: WirePayload {
    public var index: UInt16
    public var frames: [SnapshotFrame]
    public init(index: UInt16, frames: [SnapshotFrame]) { self.index = index; self.frames = frames }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        index = try r.u16()
        let n = Int(try r.u8())
        frames = try (0..<n).map { _ in SnapshotFrame(tMs: try r.u32(), id: try r.u16(), dlc: try r.u8(), data: try r.raw(8)) }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u16(index); w.u8(UInt8(frames.count))
        for f in frames { w.u32(f.tMs); w.u16(f.id); w.u8(f.dlc); w.fixed(f.data, count: 8) }
        return w.bytes
    }
}

public struct CanRecord: Equatable, Sendable, Hashable {
    public var dtMs: UInt16
    public var id: UInt16
    public var data: [UInt8]
    public init(dtMs: UInt16, id: UInt16, data: [UInt8]) { self.dtMs = dtMs; self.id = id; self.data = data }
}

/// `0xC2 CAN_RECORDS`: records run to the end of the payload.
public struct CanRecordsNotification: WirePayload {
    public var drops: UInt16
    public var records: [CanRecord]
    public init(drops: UInt16, records: [CanRecord]) { self.drops = drops; self.records = records }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        drops = try r.u16()
        records = []
        while r.remaining > 0 {
            let dt = try r.u16(), id = try r.u16(), dlc = try r.u8()
            guard dlc <= 8 else { throw ProtocolError.badValue("dlc \(dlc)") }
            records.append(CanRecord(dtMs: dt, id: id, data: try r.raw(Int(dlc))))
        }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter()
        w.u16(drops)
        for rec in records { w.u16(rec.dtMs); w.u16(rec.id); w.u8(UInt8(rec.data.count)); w.raw(rec.data) }
        return w.bytes
    }
}

// MARK: DFU

public struct DfuInfoResponse: WirePayload {
    public var rawTargetSlot: UInt8
    public var slotBase: UInt32
    public var maxImage: UInt32
    public var pageSize: UInt16
    public var targetSlot: Slot? { Slot(rawValue: rawTargetSlot) }
    public init(targetSlot: Slot, slotBase: UInt32, maxImage: UInt32 = 51200, pageSize: UInt16 = 1024) {
        rawTargetSlot = targetSlot.rawValue; self.slotBase = slotBase; self.maxImage = maxImage; self.pageSize = pageSize
    }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        rawTargetSlot = try r.u8(); slotBase = try r.u32(); maxImage = try r.u32(); pageSize = try r.u16()
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter(); w.u8(rawTargetSlot); w.u32(slotBase); w.u32(maxImage); w.u16(pageSize); return w.bytes
    }
}

public struct PageCRCsResponse: WirePayload {
    public var first: UInt16
    public var crcs: [UInt32]
    public init(first: UInt16, crcs: [UInt32]) { self.first = first; self.crcs = crcs }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload)
        first = try r.u16()
        let n = Int(try r.u8())
        crcs = try (0..<n).map { _ in try r.u32() }
    }
    public func encode() -> [UInt8] {
        var w = ByteWriter(); w.u16(first); w.u8(UInt8(crcs.count)); crcs.forEach { w.u32($0) }; return w.bytes
    }
}

public struct PageEndResponse: WirePayload {
    public enum Status: UInt8, Sendable { case ok = 0, missingFrags, crc, flash }
    public var page: UInt16
    public var rawStatus: UInt8
    public var missing: UInt8
    public var status: Status? { Status(rawValue: rawStatus) }
    public init(page: UInt16, status: Status, missing: UInt8 = 0) { self.page = page; rawStatus = status.rawValue; self.missing = missing }
    public init(payload: [UInt8]) throws {
        var r = ByteReader(payload); page = try r.u16(); rawStatus = try r.u8(); missing = try r.u8()
    }
    public func encode() -> [UInt8] { var w = ByteWriter(); w.u16(page); w.u8(rawStatus); w.u8(missing); return w.bytes }
}

public struct FinishResponse: WirePayload {
    public enum Status: UInt8, Sendable { case ok = 0, tag, descriptor, vectors, flash }
    public var rawStatus: UInt8
    public var status: Status? { Status(rawValue: rawStatus) }
    public init(status: Status) { rawStatus = status.rawValue }
    public init(payload: [UInt8]) throws { var r = ByteReader(payload); rawStatus = try r.u8() }
    public func encode() -> [UInt8] { [rawStatus] }
}
