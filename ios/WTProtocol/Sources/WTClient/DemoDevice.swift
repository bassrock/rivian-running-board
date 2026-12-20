import Foundation
import WTProtocol

/// In-memory device implementing the device side of protocol v2 (app and bootloader), used by the
/// app's demo mode and by the client tests. It follows the spec's rules for sessions, the response cache,
/// lockout, config staging, the DFU page buffer, FINISH checks, install records and slot selection.
public actor DemoDevice {
    public struct Options: Sendable {
        public var serial = "WTTB00000000001"
        public var simulateActivity = false
        public var responseDelay: Duration = .zero
        public var dropLinkOnReset = false
        public init() {}
    }

    // Fault injection (tests).
    public var dropNextResponses = 0
    public var dropNextDataFrames = 0
    public var corruptNextPageEnd = false
    public var confirmBusyCount = 0
    public private(set) var executedRequests: [MessageType] = []
    public private(set) var cacheHits = 0
    public private(set) var badTagCount = 0

    let key: DeviceKey
    var options: Options
    var output: AsyncStream<TransportEvent>.Continuation?
    var linkUp = false

    // Session
    var decoder = FrameDecoder()
    var crypto: SessionCrypto?
    var authed = false
    var cache: (type: UInt8, seq: UInt8, respType: UInt8, payload: [UInt8])?
    var badTags = 0
    var lockedUntil: ContinuousClock.Instant?
    var helloCounter: UInt32 = 0
    var notifSeq: UInt8 = 0
    var statusSubscribed = false
    var canSubs: [CanSubscription] = []

    // Image state
    public private(set) var inBootloader = false
    public private(set) var runningSlot: Slot = .a
    struct Record { var seq: UInt32; var size: UInt32; var crc: UInt32; var tag: [UInt8] }
    struct SlotState {
        var flash = [UInt8](repeating: 0xFF, count: DFU.maxImage)
        var record: Record?
        var triesUsed = 0
        var confirmed = false
        var bad = false
        var trailerBlank: Bool { record == nil && triesUsed == 0 && !confirmed && !bad }
    }
    var slots: [Slot: SlotState] = [.a: SlotState(), .b: SlotState()]
    var pageBufPage: Int?
    var pageBuf = [UInt8](repeating: 0xFF, count: DFU.pageSize)
    var pageBufMask: UInt8 = 0
    let bootVersion = FirmwareVersion(major: 1, minor: 0, patch: 0)
    var bootCount: UInt32 = 1
    var resetReason: UInt8 = 1

    // App state
    var config = ConfigBlob.defaults
    var staging: [UInt8]
    var status = DeviceStatus()
    var log: [LogRecord] = []
    var logSeq: UInt32 = 0
    var census: [CensusEntry] = []
    /// Black box: rolling from boot; the demo starts with an automatic freeze to show.
    var snapshotState: SnapshotStateResponse.State = .done
    var snapshot: [SnapshotFrame] = []
    var snapshotReason: UInt8 = SnapshotReason.ruleTimeoutDeployed.rawValue
    var snapshotTriggerIndex: UInt16 = 0
    var snapshotTriggerTick: UInt32 = 0
    var wakes: UInt32 = 2
    var sleeps: UInt32 = 2
    var silentEpisodes: UInt32 = 3
    var tickTask: Task<Void, Never>?
    var ticks: UInt32 = 0

    public init(key: DeviceKey, options: Options = Options(), initialVersion: FirmwareVersion = .init(major: 0, minor: 1, patch: 0)) {
        self.key = key
        self.options = options
        staging = ConfigBlob.defaults.encode()
        // Slot A holds a confirmed image.
        let img = DemoDevice.makeImage(slot: .a, version: initialVersion, git: 0x1234_5678, size: 9000)
        var a = SlotState()
        a.flash.replaceSubrange(0..<img.count, with: img)
        a.record = Record(seq: 1, size: UInt32(img.count), crc: CRC32.checksum(img), tag: HMACSHA256.mac(key: key.bytes, img))
        a.confirmed = true
        slots[.a] = a
        status.rawMode = config.rawMode
        status.doors = Doors(raw: 0xAA)
        status.rawStateL = MotorState.retracted.rawValue
        status.rawStateR = MotorState.retracted.rawValue
        status.supplyDv = 128
        status.tempC = 21
        status.flags = [.canAlive]
        status.canFps = 812
        status.runsL = 1520; status.runsR = 1498
        status.fwVersion = initialVersion
        census = [
            CensusEntry(id: 0x150, count: 0, periodMs: 20, dlc: 8, data: [0, 1, 0, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x208, count: 0, periodMs: 20, dlc: 8, data: [0, 2, 0, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x209, count: 0, periodMs: 20, dlc: 8, data: [0, 3, 0, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x245, count: 0, periodMs: 100, dlc: 5, data: [0, 4, 0xAA, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x246, count: 0, periodMs: 100, dlc: 8, data: [0, 5, 0, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x3A0, count: 0, periodMs: 500, dlc: 4, data: [1, 2, 3, 4, 0, 0, 0, 0]),
            CensusEntry(id: 0x4F1, count: 0, periodMs: 1000, dlc: 8, data: [9, 9, 9, 9, 9, 9, 9, 9]),
            CensusEntry(id: 0x512, count: 0, periodMs: 1000, dlc: 2, data: [0x55, 0xAA, 0, 0, 0, 0, 0, 0]),
            CensusEntry(id: 0x7E8, count: 0, periodMs: 0, dlc: 8, data: [0, 0, 0, 0, 0, 0, 0, 0]),
        ]
        status.adcRestarts = 1
        // A frozen black box: rule 1 timed out while the right board was deployed.
        let cen = census
        snapshot = (0..<128).map { i in
            let e = cen[i % cen.count]
            return SnapshotFrame(tMs: UInt32(10_000 + i * 15), id: e.id, dlc: e.dlc, data: e.data)
        }
        snapshotTriggerIndex = 64
        // A history with the black-box records: sleep, CAN-edge wake, a stale rule, a snapshot.
        log = [
            LogRecord(timeS: 0, seq: 0, type: .boot, a: 1, b: initialVersion.raw),
            LogRecord(timeS: 40, seq: 1, type: .canSilent, a: 1, b: 0x0201_2080),
            LogRecord(timeS: 70, seq: 2, type: .sleep, a: 1, b: 30_012),
            LogRecord(timeS: 3_670, seq: 3, type: .wake, a: WakeSource.canRxEdge.rawValue, b: 412 << 16 | 9),
            LogRecord(timeS: 3_670, seq: 4, type: .canSilent, a: 0, b: 0x0201_2080),
            LogRecord(timeS: 3_675, seq: 5, type: .door, side: 1, a: 1),
            LogRecord(timeS: 3_675, seq: 6, type: .moveStart, side: 1, a: 1, b: MoveCause.door.rawValue),
            LogRecord(timeS: 3_677, seq: 7, type: .moveEnd, side: 1, a: 2, b: 2400 << 16 | 1400),
            LogRecord(timeS: 3_690, seq: 8, type: .ruleStale, side: 1, a: 1, b: 0x10 << 8 | 1),
            LogRecord(timeS: 3_690, seq: 9, type: .snapshot, a: UInt16(SnapshotReason.ruleTimeoutDeployed.rawValue), b: 256),
            LogRecord(timeS: 3_692, seq: 10, type: .ruleStale, side: 1, a: 0, b: 0x20 << 8 | 2),
            LogRecord(timeS: 3_692, seq: 11, type: .door, side: 1, a: 2),
            LogRecord(timeS: 3_692, seq: 12, type: .moveStart, side: 1, a: 2, b: MoveCause.door.rawValue),
            LogRecord(timeS: 3_694, seq: 13, type: .moveEnd, side: 1, a: 2, b: 2380 << 16 | 1390),
        ]
        logSeq = UInt32(log.count)
    }

    /// Builds a minimal slot image with a valid descriptor (deterministic filler).
    public static func makeImage(slot: Slot, version: FirmwareVersion, git: UInt32, size: Int) -> [UInt8] {
        precondition(size >= DFU.minImage && size <= DFU.maxImage)
        var b = [UInt8](repeating: 0, count: size)
        var x: UInt32 = 0x9E37_79B9 ^ version.raw ^ UInt32(slot.rawValue)
        for i in 0..<size {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5
            b[i] = UInt8(truncatingIfNeeded: x)
        }
        // Vector table: SP and reset vector.
        var w = ByteWriter(); w.u32(0x2000_4FF0); w.u32((slot == .a ? 0x0800_3400 : 0x0801_0000) + 0x221)
        b.replaceSubrange(0..<8, with: w.bytes)
        let d = ImageDescriptor(slot: slot, version: version, git: git, size: UInt32(size)).encode()
        b.replaceSubrange(DFU.descriptorOffset..<(DFU.descriptorOffset + 32), with: d)
        return b
    }

    // MARK: Link

    func attach(_ cont: AsyncStream<TransportEvent>.Continuation) { output = cont }

    func linkConnect() {
        linkUp = true
        output?.yield(.connected)
        startTicks()
    }

    func linkDisconnect() {
        linkUp = false
        endSession()
        output?.yield(.disconnected)
    }

    public var isLinkUp: Bool { linkUp }

    public func setFaults(dropResponses: Int = 0, dropData: Int = 0, corruptPageEnd: Bool = false, confirmBusy: Int = 0) {
        dropNextResponses = dropResponses
        dropNextDataFrames = dropData
        corruptNextPageEnd = corruptPageEnd
        confirmBusyCount = confirmBusy
    }

    /// Simulates a power cut: session and page buffer lost, bootloader boots the best slot.
    public func powerCycle() {
        endSession()
        pageBufPage = nil
        pageBufMask = 0
        bootPerRules()
    }

    public func slotSummary() -> (running: Slot?, a: SlotInfo, b: SlotInfo) {
        (inBootloader ? nil : runningSlot, slotInfo(.a), slotInfo(.b))
    }

    func endSession() {
        crypto = nil
        authed = false
        cache = nil
        statusSubscribed = false
        canSubs = []
        staging = config.encode()
        decoder.reset()
    }

    // MARK: Receive

    func receive(_ bytes: [UInt8]) async {
        guard linkUp else { return }
        for f in decoder.feed(bytes) { await process(f) }
    }

    private func process(_ f: Frame) async {
        if let until = lockedUntil {
            if ContinuousClock.now < until {
                await send(Frame(type: errorFrameType, seq: f.seq, payload: [f.type, ErrorCode.locked.rawValue]))
                return
            }
            lockedUntil = nil
            endSession()
        }
        if f.type == MessageType.hello.rawValue {
            guard f.isZeroTag, f.payload.count == 8 else { return }
            await handleHello(f)
            return
        }
        guard var c = crypto, case .accepted = c.open(f) else {
            badTag()
            await send(Frame(type: errorFrameType, seq: f.seq, payload: [f.type, ErrorCode.auth.rawValue]))
            return
        }
        crypto = c
        badTags = 0
        if f.type == MessageType.data.rawValue {
            if dropNextDataFrames > 0 { dropNextDataFrames -= 1; return }
            if authed, inBootloader, let req = try? Request.decode(type: f.type, payload: f.payload) { handleData(req) }
            return
        }
        if !authed && f.type != MessageType.auth.rawValue {
            await sendTagged(type: errorFrameType, seq: f.seq, payload: [f.type, ErrorCode.auth.rawValue])
            return
        }
        if let c = cache, c.type == f.type, c.seq == f.seq {
            cacheHits += 1
            await sendTagged(type: c.respType, seq: f.seq, payload: c.payload, cacheable: false)
            return
        }
        let (respType, payload, after) = execute(f)
        cache = (f.type, f.seq, respType, payload)
        await sendTagged(type: respType, seq: f.seq, payload: payload, cacheable: true)
        if let after { await after() }
    }

    private func badTag() {
        badTags += 1
        badTagCount += 1
        if badTags >= 5 {
            badTags = 0
            lockedUntil = ContinuousClock.now + .seconds(30)
        }
    }

    private func handleHello(_ f: Frame) async {
        endSession()
        helloCounter += 1
        var w = ByteWriter()
        w.u8(0x6E); w.raw(f.payload); w.u32(helloCounter); w.u32(UInt32(ticks)); w.u32(UInt32.random(in: 0...UInt32.max))
        let dn = Array(HMACSHA256.mac(key: key.bytes, w.bytes).prefix(8))
        crypto = SessionCrypto(key: key, clientNonce: f.payload, deviceNonce: dn, localDirection: .device)
        let version = inBootloader ? bootVersion : currentVersion
        let caps: Capabilities = inBootloader ? [.dfu] : [.appProtocol, .dfu, .canSubscribe, .canSnapshot, .eventLog]
        let h = HelloResponse(deviceNonce: dn, mode: inBootloader ? .bootloader : .app, caps: caps,
                              fwVersion: version, git: inBootloader ? 0xB007_0001 : currentGit, serial: options.serial)
        await send(Frame(type: MessageType.hello.responseType, seq: f.seq, payload: h.encode()))
    }

    var currentVersion: FirmwareVersion {
        guard let r = slots[runningSlot]?.record, let s = slots[runningSlot],
              let d = try? ImageDescriptor(image: Array(s.flash.prefix(Int(r.size)))) else { return .init(raw: 0) }
        return d.version
    }

    var currentGit: UInt32 {
        guard let r = slots[runningSlot]?.record, let s = slots[runningSlot],
              let d = try? ImageDescriptor(image: Array(s.flash.prefix(Int(r.size)))) else { return 0 }
        return d.git
    }

    // MARK: Send

    private func sendTagged(type: UInt8, seq: UInt8, payload: [UInt8], cacheable: Bool = false) async {
        guard var c = crypto else { return }
        let f = c.seal(type: type, seq: seq, payload: payload)
        crypto = c
        if dropNextResponses > 0 && type != MessageType.hello.responseType && !(0xC0...0xCF).contains(type) {
            dropNextResponses -= 1
            return
        }
        await send(f)
    }

    private func send(_ f: Frame) async {
        guard linkUp, let wire = try? f.wire() else { return }
        if options.responseDelay > .zero { try? await Task.sleep(for: options.responseDelay) }
        // Deliver in BLE-sized pieces to exercise reassembly.
        var i = 0
        while i < wire.count {
            let n = min(20, wire.count - i)
            output?.yield(.bytes(Array(wire[i..<(i + n)])))
            i += n
        }
    }

    private func notify(_ type: NotificationType, _ payload: [UInt8]) async {
        guard authed else { return }
        notifSeq &+= 1
        await sendTagged(type: type.rawValue, seq: notifSeq, payload: payload)
    }

    // MARK: Execute

    private func ok() -> [UInt8] { [0] }

    private func execute(_ f: Frame) -> (UInt8, [UInt8], (@Sendable () async -> Void)?) {
        let respType = f.type | 0x80
        func err(_ c: ErrorCode) -> (UInt8, [UInt8], (@Sendable () async -> Void)?) { (errorFrameType, [f.type, c.rawValue], nil) }
        guard let type = MessageType(rawValue: f.type) else { return err(.unsupported) }
        let req: Request
        do { req = try Request.decode(type: f.type, payload: f.payload) } catch { return err(.badArg) }
        executedRequests.append(type)

        switch req {
        case .auth:
            authed = true
            staging = config.encode()
            return (respType, ok(), nil)
        case .fwInfo:
            let info = FwInfo(runningSlot: inBootloader ? nil : runningSlot, bootVersion: bootVersion,
                              slotA: slotInfo(.a), slotB: slotInfo(.b), resetReason: resetReason, bootCount: bootCount)
            return (respType, info.encode(), nil)
        case .reboot:
            return (respType, ok(), { [weak self] in await self?.reset(toBootloader: false) })
        default:
            break
        }

        if inBootloader {
            switch req {
            case .dfuInfo:
                let t = targetSlot()
                return (respType, DfuInfoResponse(targetSlot: t, slotBase: t == .a ? 0x0800_3400 : 0x0801_0000).encode(), nil)
            case let .pageCRCs(first, count):
                let t = targetSlot()
                let crcs = (Int(first)..<(Int(first) + Int(count))).map { p in
                    CRC32.checksum(slots[t]!.flash[(p * DFU.pageSize)..<((p + 1) * DFU.pageSize)])
                }
                return (respType, PageCRCsResponse(first: first, crcs: crcs).encode(), nil)
            case let .pageEnd(page, crc):
                return (respType, pageEnd(page: Int(page), crc: crc).encode(), nil)
            case let .finish(size, tag):
                return (respType, FinishResponse(status: finish(size: size, tag: tag)).encode(), nil)
            case .boot:
                guard bootable(.a) || bootable(.b) else { return err(.state) }
                return (respType, ok(), { [weak self] in await self?.reset(toBootloader: false) })
            default:
                return err(.unsupported)
            }
        }

        switch req {
        case .status:
            return (respType, currentStatus().encode(), nil)
        case let .move(sides, dir, _):
            guard config.mode != .disabled else { return err(.state) }
            startMove(sides, dir, cause: .command)
            return (respType, ok(), nil)
        case let .stop(sides):
            if sides.contains(.left) { stopSide(left: true) }
            if sides.contains(.right) { stopSide(left: false) }
            return (respType, ok(), nil)
        case let .setMode(m):
            config.mode = m
            status.rawMode = m.rawValue
            appendLog(.mode, a: UInt16(m.rawValue))
            return (respType, ok(), nil)
        case let .cfgGet(offset, length):
            let active = config.encode()
            return (respType, CfgGetResponse(offset: offset, bytes: Array(active[Int(offset)..<(Int(offset) + Int(length))])).encode(), nil)
        case let .cfgSet(offset, bytes):
            staging.replaceSubrange(Int(offset)..<(Int(offset) + bytes.count), with: bytes)
            return (respType, ok(), nil)
        case let .cfgCommit(action):
            let reason: CfgCommitResponse.Reason
            switch action {
            case .validateAndWrite:
                if let blob = try? ConfigBlob(bytes: staging) {
                    if blob.isValid {
                        config = blob; status.rawMode = blob.rawMode; reason = .ok
                        appendLog(.cfg, a: 0)
                    } else { reason = .range }
                } else { reason = .crcMagicVersionSize }
            case .discard:
                reason = .ok
            case .factoryDefaults:
                config = .defaults; status.rawMode = config.rawMode; reason = .ok
            }
            staging = config.encode()
            return (respType, CfgCommitResponse(reason: reason).encode(), nil)
        case let .logRead(from, max):
            let oldest = log.first?.seq ?? logSeq
            let start = Swift.max(from, oldest)
            let recs = Array(log.filter { $0.seq >= start }.prefix(Int(max)))
            return (respType, LogReadResponse(head: logSeq, oldest: oldest, records: recs).encode(), nil)
        case .busHealth:
            let rules = config.rules.map { _ in RuleHealth(ageMs: 42, value: status.doors.raw, checksumFailures: 0, counterFailures: 1) }
            return (respType, BusHealth(bitrateIdx: config.bitrateIdx, fps: status.canFps, lastAgeMs: 3, rec: 0, tec: 0, lec: 0,
                                        overruns: 2, frames: ticks * 812, rules: rules,
                                        diagnostics: BusDiagnostics(wakes: wakes, sleeps: sleeps, silentEpisodes: silentEpisodes,
                                                                    longestSilentMs: 3_600_000,
                                                                    staleEpisodes: config.rules.indices.map { $0 == 1 ? 1 : 0 })).encode(), nil)
        case let .canCensus(start):
            let s = Int(start)
            let entries = s < census.count ? Array(census[s..<Swift.min(census.count, s + 7)]) : []
            return (respType, CanCensusResponse(total: UInt8(census.count), start: start, entries: entries).encode(), nil)
        case let .canSubscribe(subs):
            canSubs = subs
            return (respType, ok(), nil)
        case .canSnapshotArm:
            snapshot = (0..<20).map { i in
                let e = census[i % census.count]
                return SnapshotFrame(tMs: UInt32(i * 10), id: e.id, dlc: e.dlc, data: e.data)
            }
            snapshotState = .done; snapshotReason = 0; snapshotTriggerIndex = 0; snapshotTriggerTick = ticks
            return (respType, snapshotStatus(), nil)
        case .canSnapshotStatus:
            return (respType, snapshotStatus(), nil)
        case .canSnapshotClear:
            snapshot = []; snapshotState = .rolling; snapshotReason = 0; snapshotTriggerIndex = 0
            return (respType, snapshotStatus(), nil)
        case let .canSnapshotRead(index, max):
            let i = Int(index)
            let frames = i < snapshot.count ? Array(snapshot[i..<Swift.min(snapshot.count, i + Int(max))]) : []
            return (respType, SnapshotReadResponse(index: index, frames: frames).encode(), nil)
        case .confirm:
            if confirmBusyCount > 0 { confirmBusyCount -= 1; return err(.busy) }
            if slots[runningSlot]?.confirmed == false {
                slots[runningSlot]?.confirmed = true
                appendLog(.ota, a: 0)
            }
            return (respType, ok(), nil)
        case .enterDFU:
            return (respType, ok(), { [weak self] in await self?.reset(toBootloader: true) })
        case let .subscribeStatus(on):
            statusSubscribed = on
            return (respType, ok(), nil)
        default:
            return err(.unsupported)
        }
    }

    // MARK: Boot / slots

    private func slotInfo(_ s: Slot) -> SlotInfo {
        guard let st = slots[s], let r = st.record, CRC32.checksum(st.flash.prefix(Int(r.size))) == r.crc,
              let d = try? ImageDescriptor(image: Array(st.flash.prefix(Int(r.size)))) else { return SlotInfo() }
        return SlotInfo(valid: true, confirmed: st.confirmed, triesLeft: UInt8(3 - st.triesUsed), bad: st.bad,
                        seq: r.seq, version: d.version, git: d.git, size: r.size)
    }

    private func bootable(_ s: Slot) -> Bool {
        let i = slotInfo(s)
        return i.valid && !i.bad && (i.confirmed || i.triesLeft > 0)
    }

    private func targetSlot() -> Slot {
        let bootables = Slot.allCases.filter(bootable)
        let keep = bootables.filter { slotInfo($0).confirmed }.max { slotInfo($0).seq < slotInfo($1).seq }
            ?? bootables.max { slotInfo($0).seq < slotInfo($1).seq }
            ?? .b
        return keep.other
    }

    private func bootPerRules() {
        bootCount += 1
        // Burned-out unconfirmed images are marked bad.
        for s in Slot.allCases where slotInfo(s).valid && !slotInfo(s).confirmed && slots[s]!.triesUsed >= 3 {
            slots[s]!.bad = true
        }
        let best = Slot.allCases.filter(bootable).max { slotInfo($0).seq < slotInfo($1).seq }
        guard let best else { inBootloader = true; return }
        if !slots[best]!.confirmed { slots[best]!.triesUsed += 1 }
        runningSlot = best
        inBootloader = false
        status.fwVersion = currentVersion
        status.flags = slots[best]!.confirmed ? [.canAlive] : [.canAlive, .imageUnconfirmed]
        appendLog(.boot, a: UInt16(resetReason), b: currentVersion.raw)
    }

    private func reset(toBootloader: Bool) async {
        endSession()
        pageBufPage = nil
        pageBufMask = 0
        if options.dropLinkOnReset { linkDisconnect() }
        if toBootloader {
            inBootloader = true
            bootCount += 1
        } else {
            bootPerRules()
        }
    }

    // MARK: DFU

    private func handleData(_ req: Request) {
        guard case let .data(page, frag, bytes) = req else { return }
        if pageBufPage != Int(page) {
            pageBufPage = Int(page)
            pageBuf = [UInt8](repeating: 0xFF, count: DFU.pageSize)
            pageBufMask = 0
        }
        pageBuf.replaceSubrange((Int(frag) * DFU.fragmentSize)..<((Int(frag) + 1) * DFU.fragmentSize), with: bytes)
        pageBufMask |= 1 << frag
    }

    private func pageEnd(page: Int, crc: UInt32) -> PageEndResponse {
        let t = targetSlot()
        let range = (page * DFU.pageSize)..<((page + 1) * DFU.pageSize)
        if CRC32.checksum(slots[t]!.flash[range]) == crc {
            pageBufPage = nil; pageBufMask = 0
            return PageEndResponse(page: UInt16(page), status: .ok)
        }
        if pageBufPage != page || pageBufMask != 0xFF {
            let missing: UInt8 = pageBufPage == page ? ~pageBufMask : 0xFF
            return PageEndResponse(page: UInt16(page), status: .missingFrags, missing: missing)
        }
        if corruptNextPageEnd || CRC32.checksum(pageBuf) != crc {
            corruptNextPageEnd = false
            pageBufPage = nil; pageBufMask = 0
            return PageEndResponse(page: UInt16(page), status: .crc)
        }
        if !slots[t]!.trailerBlank {
            slots[t]!.record = nil; slots[t]!.triesUsed = 0; slots[t]!.confirmed = false; slots[t]!.bad = false
        }
        slots[t]!.flash.replaceSubrange(range, with: pageBuf)
        pageBufPage = nil; pageBufMask = 0
        return PageEndResponse(page: UInt16(page), status: .ok)
    }

    private func finish(size: UInt32, tag: [UInt8]) -> FinishResponse.Status {
        let t = targetSlot()
        let n = Int(size)
        guard (DFU.minImage...DFU.maxImage).contains(n) else { return .descriptor }
        let image = Array(slots[t]!.flash.prefix(n))
        guard HMACSHA256.mac(key: key.bytes, image) == tag else { return .tag }
        guard let d = try? ImageDescriptor(image: image), d.magic == DFU.descriptorMagic, d.hwID == DFU.hwID,
              d.rawSlot == t.rawValue, d.size == size else { return .descriptor }
        let otherSeq = slots[t.other]!.record?.seq ?? 0
        slots[t]!.record = Record(seq: otherSeq + 1, size: size, crc: CRC32.checksum(image), tag: tag)
        slots[t]!.triesUsed = 0; slots[t]!.confirmed = false; slots[t]!.bad = false
        return .ok
    }

    // MARK: App simulation

    private func snapshotStatus() -> [UInt8] {
        let frozen = snapshotState == .done
        return SnapshotStateResponse(state: snapshotState, count: UInt16(snapshot.count), reason: frozen ? snapshotReason : 0,
                                     triggerIndex: frozen ? snapshotTriggerIndex : 0,
                                     triggerAgeMs: frozen ? (ticks &- snapshotTriggerTick) &* 1000 : 0).encode()
    }

    private func currentStatus() -> DeviceStatus {
        var s = status
        s.uptimeS = ticks
        s.logHead = logSeq
        s.rawMode = config.rawMode
        s.bitrateIdx = config.bitrateIdx
        if authed { s.flags.insert(.sessionAuth) }
        return s
    }

    private func appendLog(_ type: EventType, side: UInt8 = 0, a: UInt16 = 0, b: UInt32 = 0) {
        let r = LogRecord(timeS: ticks, seq: logSeq, type: type, side: side, a: a, b: b)
        logSeq += 1
        log.append(r)
        if log.count > 200 { log.removeFirst(log.count - 200) }
        if authed, linkUp {
            Task { [weak self] in await self?.notify(.event, r.encode()) }
        }
    }

    private func startMove(_ sides: SideMask, _ dir: MoveDirection, cause: MoveCause = .door) {
        for (left, mask) in [(true, SideMask.left), (false, SideMask.right)] where sides.contains(mask) {
            let moving: MotorState = dir == .deploy ? .deploying : .retracting
            if left { status.rawStateL = moving.rawValue; status.runsL += 1 } else { status.rawStateR = moving.rawValue; status.runsR += 1 }
            appendLog(.moveStart, side: left ? 0 : 1, a: UInt16(dir.rawValue), b: cause.rawValue)
            Task { [weak self] in
                try? await Task.sleep(for: .milliseconds(1400))
                await self?.finishMove(left: left, dir: dir)
            }
        }
    }

    private func finishMove(left: Bool, dir: MoveDirection) {
        let cur = left ? status.stateL : status.stateR
        guard cur == .deploying || cur == .retracting else { return }
        let end: MotorState = dir == .deploy ? .deployed : .retracted
        if left { status.rawStateL = end.rawValue; status.rawEndL = EndReason.overcurrent.rawValue; status.peakL = 2410 }
        else { status.rawStateR = end.rawValue; status.rawEndR = EndReason.overcurrent.rawValue; status.peakR = 2388 }
        appendLog(.moveEnd, side: left ? 0 : 1, a: UInt16(EndReason.overcurrent.rawValue), b: 2400 << 16 | 1400)
    }

    private func stopSide(left: Bool) {
        let cur = left ? status.stateL : status.stateR
        guard cur == .deploying || cur == .retracting else { return }
        if left { status.rawStateL = MotorState.unknown.rawValue; status.rawEndL = EndReason.stop.rawValue }
        else { status.rawStateR = MotorState.unknown.rawValue; status.rawEndR = EndReason.stop.rawValue }
        appendLog(.moveEnd, side: left ? 0 : 1, a: UInt16(EndReason.stop.rawValue))
    }

    private func startTicks() {
        guard options.simulateActivity, tickTask == nil else { return }
        tickTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: .seconds(1))
                await self?.tick()
            }
        }
    }

    private func tick() async {
        ticks += 1
        for i in census.indices {
            census[i].count &+= census[i].periodMs == 0 ? 0 : UInt32(1000 / Int(census[i].periodMs))
            census[i].data[1] = (census[i].data[1] &+ 1) & 0x0F
        }
        if snapshotState == .rolling {
            let e = census[Int(ticks) % census.count]
            snapshot.append(SnapshotFrame(tMs: ticks &* 1000, id: e.id, dlc: e.dlc, data: e.data))
            if snapshot.count > 256 { snapshot.removeFirst(snapshot.count - 256) }
        }
        status.canFps = UInt16(800 + Int.random(in: 0...30))
        status.currentL = (status.stateL == .deploying || status.stateL == .retracting) ? 1800 : 3
        status.currentR = (status.stateR == .deploying || status.stateR == .retracting) ? 1750 : 2
        // Passenger door opens for 6 s every 20 s; in auto mode the right board follows.
        if !inBootloader, ticks % 20 == 5 || ticks % 20 == 11 {
            let opening = ticks % 20 == 5
            status.doors[.frontRight] = opening ? .open : .closed
            appendLog(.door, side: 1, a: UInt16(opening ? DoorState.open.rawValue : DoorState.closed.rawValue))
            if config.mode == .auto { startMove(.right, opening ? .deploy : .retract) }
            if let i = census.firstIndex(where: { $0.id == 0x245 }) { census[i].data[2] = status.doors.raw }
        }
        guard authed, !inBootloader, linkUp else { return }
        if statusSubscribed { await notify(.status, currentStatus().encode()) }
        if !canSubs.isEmpty {
            let recs = canSubs.compactMap { sub -> CanRecord? in
                guard let e = census.first(where: { $0.id == sub.id }) else { return nil }
                return CanRecord(dtMs: 1000, id: e.id, data: Array(e.data.prefix(Int(e.dlc))))
            }
            if !recs.isEmpty { await notify(.canRecords, CanRecordsNotification(drops: 0, records: recs).encode()) }
        }
    }
}

/// `ByteTransport` connected to an in-memory `DemoDevice`.
public final class DemoTransport: ByteTransport {
    public let device: DemoDevice
    public let events: AsyncStream<TransportEvent>
    private let cont: AsyncStream<TransportEvent>.Continuation
    public let displayName: String

    public init(device: DemoDevice, name: String = "Demo device") {
        self.device = device
        self.displayName = name
        (events, cont) = AsyncStream.makeStream()
    }

    public func connect() async throws {
        await device.attach(cont)
        await device.linkConnect()
    }

    public func disconnect() async { await device.linkDisconnect() }

    public var isConnected: Bool { get async { await device.isLinkUp } }

    public func write(_ bytes: [UInt8]) async throws {
        guard await device.isLinkUp else { throw TransportError("not connected") }
        await device.receive(bytes)
    }
}
