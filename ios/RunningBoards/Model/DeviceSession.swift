import Foundation
import Observation
import WTClient
import WTProtocol

struct WatchedID: Identifiable, Equatable {
    var id: UInt16
    var data: [UInt8] = []
    var previous: [UInt8] = []
    var changedAt: [Date?] = Array(repeating: nil, count: 8)
    var count = 0
    var lastSeen: Date?
}

enum OTAState: Equatable {
    case idle
    case running(OTAProgress)
    case failed(String, OTAProgress?)
    case done(String)
}

/// UI-facing state for one connected device. All device I/O goes through `DeviceClient`.
@MainActor
@Observable
final class DeviceSession {
    let device: PairedDevice
    let client: DeviceClient
    let transportName: String

    private(set) var connection: ConnectionState = .disconnected
    private(set) var hello: HelloResponse?
    private(set) var status: DeviceStatus?
    private(set) var statusAt: Date?
    private(set) var fwInfo: FwInfo?
    private(set) var config: ConfigBlob?
    private(set) var log: [LogRecord] = []
    private(set) var busHealth: BusHealth?
    private(set) var census: [CensusEntry] = []
    private(set) var watched: [WatchedID] = []
    private(set) var canDrops = 0
    private(set) var snapshotState: SnapshotStateResponse?
    private(set) var snapshot: [SnapshotFrame] = []
    private(set) var linkStats = (dropped: 0, rejected: 0)
    var lastError: String?
    var busy = false

    private(set) var bundle: ReleaseBundle?
    private(set) var bundleName: String?
    private(set) var ota: OTAState = .idle
    private var otaTask: Task<Void, Never>?
    private var listeners: [Task<Void, Never>] = []

    init(device: PairedDevice, key: DeviceKey, transport: ByteTransport) {
        self.device = device
        self.transportName = transport.displayName
        self.client = DeviceClient(transport: transport, key: key)
    }

    var isApp: Bool { connection == .ready(.app) }
    var isBootloader: Bool { connection == .ready(.bootloader) }

    // MARK: Lifecycle

    func start() {
        guard listeners.isEmpty else { return }
        let states = client.states
        let notes = client.notifications
        listeners.append(Task { [weak self] in
            for await s in states {
                guard let self else { return }
                self.connection = s
                if s.isReady { await self.onReady() }
            }
        })
        listeners.append(Task { [weak self] in
            for await n in notes { self?.handle(n) }
        })
        connect()
    }

    func connect() {
        Task {
            do { try await client.connect() } catch { report(error) }
        }
    }

    func stop() {
        otaTask?.cancel()
        listeners.forEach { $0.cancel() }
        listeners.removeAll()
        Task { await client.disconnect() }
    }

    private func onReady() async {
        hello = await client.hello
        if isApp {
            await perform {
                try await self.client.subscribeStatus(true)
                self.status = try await self.client.status()
                self.statusAt = Date()
            }
        }
        await perform { self.fwInfo = try await self.client.fwInfo() }
    }

    private func handle(_ n: DeviceNotification) {
        switch n {
        case let .status(s):
            status = s
            statusAt = Date()
        case let .event(r):
            if !log.contains(where: { $0.seq == r.seq }) { log.insert(r, at: 0) }
        case let .canRecords(recs):
            canDrops += Int(recs.drops)
            for rec in recs.records { updateWatch(rec.id, data: rec.data) }
        }
    }

    private func updateWatch(_ id: UInt16, data: [UInt8]) {
        guard let i = watched.firstIndex(where: { $0.id == id }) else { return }
        var w = watched[i]
        let now = Date()
        for b in 0..<min(8, data.count) where b >= w.data.count || w.data[b] != data[b] {
            if !w.data.isEmpty { w.changedAt[b] = now }
        }
        w.previous = w.data
        w.data = data
        w.count += 1
        w.lastSeen = now
        watched[i] = w
    }

    // MARK: Helpers

    func report(_ error: Error) { lastError = errorText(error) }

    @discardableResult
    func perform(_ op: @escaping @MainActor () async throws -> Void) async -> Bool {
        busy = true
        defer { busy = false }
        do {
            try await op()
            let (d, r) = (await client.droppedFrames, await client.rejectedTags)
            linkStats = (d, r)
            return true
        } catch {
            report(error)
            return false
        }
    }

    func run(_ op: @escaping @MainActor () async throws -> Void) {
        Task { await perform(op) }
    }

    // MARK: Actions

    func move(_ sides: SideMask, _ dir: MoveDirection) { run { try await self.client.move(sides, dir) } }
    func stopBoards(_ sides: SideMask = .both) { run { try await self.client.stop(sides) } }
    func setMode(_ m: OperatingMode) {
        run {
            try await self.client.setMode(m)
            self.status = try await self.client.status()
        }
    }

    func refreshStatus() { run { self.status = try await self.client.status(); self.statusAt = Date() } }
    func refreshFwInfo() { run { self.fwInfo = try await self.client.fwInfo() } }

    func loadConfig() async { await perform { self.config = try await self.client.readConfig() } }

    func saveConfig(_ c: ConfigBlob) async -> Bool {
        await perform {
            try await self.client.writeConfig(c)
            self.config = try await self.client.readConfig()
        }
    }

    func factoryDefaults() async {
        await perform {
            try await self.client.restoreFactoryConfig()
            self.config = try await self.client.readConfig()
        }
    }

    func refreshLog() async {
        await perform {
            let from = self.log.map(\.seq).max().map { $0 &+ 1 } ?? 0
            let new = try await self.client.readLog(since: from)
            var all = self.log
            for r in new where !all.contains(where: { $0.seq == r.seq }) { all.append(r) }
            self.log = all.sorted { $0.seq > $1.seq }
        }
    }

    func refreshBusHealth() async { await perform { self.busHealth = try await self.client.busHealth() } }

    func refreshCensus() async { await perform { self.census = try await self.client.canCensus().sorted { $0.id < $1.id } } }

    func toggleWatch(_ id: UInt16) {
        if let i = watched.firstIndex(where: { $0.id == id }) {
            watched.remove(at: i)
        } else if watched.count < 8 {
            var w = WatchedID(id: id)
            if let e = census.first(where: { $0.id == id }) { w.data = Array(e.data.prefix(Int(e.dlc))) }
            watched.append(w)
        } else {
            lastError = "At most 8 IDs can be watched"
            return
        }
        let subs = watched.map { CanSubscription(id: $0.id, changeMask: Array(repeating: 0xFF, count: 8), minIntervalMs: 100) }
        run { try await self.client.subscribeCAN(subs) }
    }

    func armSnapshot(trigger: UInt16?, pre: UInt8) {
        run {
            self.snapshot = []
            self.snapshotState = try await self.client.armSnapshot(triggerID: trigger ?? 0xFFFF, pre: pre)
        }
    }

    func refreshSnapshot() {
        run {
            let st = try await self.client.snapshotStatus()
            self.snapshotState = st
            // Frozen: the capture; rolling: the live black box (oldest first).
            if st.state == .done || st.state == .rolling {
                self.snapshot = try await self.client.readSnapshot(count: Int(st.count))
            }
        }
    }

    /// CAN_SNAPSHOT op 3: drop the frozen capture and go back to the rolling black box.
    func clearSnapshot() {
        run {
            self.snapshot = []
            self.snapshotState = try await self.client.clearSnapshot()
        }
    }

    func confirmImage() {
        run {
            try await self.client.confirm()
            self.fwInfo = try await self.client.fwInfo()
            self.status = try await self.client.status()
        }
    }

    func reboot() { run { _ = try await self.client.reboot() } }

    // MARK: Firmware

    func importFirmware(url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            let data = try Data(contentsOf: url)
            bundle = try ReleaseBundle(fileData: [UInt8](data))
            bundleName = url.lastPathComponent
            ota = .idle
        } catch {
            bundle = nil
            bundleName = nil
            report(error)
        }
    }

    func startOTA() {
        guard let bundle, otaTask == nil else { return }
        ota = .running(OTAProgress(phase: .checking))
        let updater = OTAUpdater(client: client, bundle: bundle)
        let sink: @Sendable (OTAProgress) -> Void = { [weak self] p in
            Task { @MainActor in self?.applyProgress(p) }
        }
        otaTask = Task {
            do {
                let fw = try await updater.run(progress: sink)
                fwInfo = fw
                ota = .done(fw.runningSlot.map { "v\(fw[$0].version) running and confirmed in slot \($0)" } ?? "Done")
            } catch {
                let last: OTAProgress? = if case let .running(p) = ota { p } else { nil }
                ota = .failed(errorText(error), last)
            }
            otaTask = nil
            await perform { self.fwInfo = try await self.client.fwInfo() }
        }
    }

    private func applyProgress(_ p: OTAProgress) {
        if case .running = ota { ota = .running(p) }
    }

    func cancelOTA() {
        otaTask?.cancel()
    }

    var otaRunning: Bool { otaTask != nil }
}

/// Readable text for both our protocol errors and Foundation errors.
func errorText(_ error: Error) -> String {
    let ns = error as NSError
    if [NSCocoaErrorDomain, NSOSStatusErrorDomain, NSURLErrorDomain, NSPOSIXErrorDomain].contains(ns.domain) {
        return ns.localizedDescription
    }
    return String(describing: error)
}
