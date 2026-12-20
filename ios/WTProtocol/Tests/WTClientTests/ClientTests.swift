import Foundation
import Testing
@testable import WTClient
@testable import WTProtocol

let testKey = DeviceKey(hex: "a1b2c3d4e5f60718293a4b5c6d7e8f90")!

func fastTiming() -> ClientTiming {
    var t = ClientTiming()
    t.timeoutScale = 0.05          // 75 ms instead of 1.5 s
    t.resetDelay = .milliseconds(10)
    t.reconnectDelay = .milliseconds(10)
    t.keepaliveInterval = .seconds(3600)
    return t
}

func makeClient(key: DeviceKey = testKey, options: DemoDevice.Options = .init()) -> (DeviceClient, DemoDevice) {
    let device = DemoDevice(key: testKey, options: options)
    let client = DeviceClient(transport: DemoTransport(device: device), key: key, timing: fastTiming())
    return (client, device)
}

@Suite struct ClientSessionTests {
    @Test func connectAuthenticatesAndReadsStatus() async throws {
        let (client, _) = makeClient()
        try await client.connect()
        #expect(await client.state == .ready(.app))
        #expect(await client.hello?.serial == "WTTB00000000001")
        let s = try await client.status()
        #expect(s.flags.contains(.sessionAuth))
        #expect(s.doors[.frontLeft] == .closed)
    }

    @Test func wrongKeyFailsWithoutLockout() async throws {
        let (client, device) = makeClient(key: DeviceKey(bytes: [UInt8](repeating: 9, count: 16))!)
        await #expect(throws: ClientError.authFailed) { try await client.connect() }
        #expect(await device.badTagCount == 1) // one AUTH attempt, no retries towards the 5-tag lockout
    }

    @Test func lockoutAfterFiveBadTags() async throws {
        let (bad, device) = makeClient(key: DeviceKey(bytes: [UInt8](repeating: 9, count: 16))!)
        for _ in 0..<5 { _ = try? await bad.connect() }
        #expect(await device.badTagCount == 5)
        await bad.disconnect()
        let good = DeviceClient(transport: DemoTransport(device: device), key: testKey, timing: fastTiming())
        await #expect(throws: ClientError.locked) { try await good.connect() }
    }

    @Test func retransmitHitsResponseCacheNotReexecuted() async throws {
        let (client, device) = makeClient()
        try await client.connect()
        await device.setFaults(dropResponses: 1)
        try await client.move(.left, .deploy)
        let moves = await device.executedRequests.filter { $0 == .move }.count
        #expect(moves == 1)
        #expect(await device.cacheHits == 1)
    }

    @Test func unansweredRequestResyncsSession() async throws {
        let (client, device) = makeClient()
        try await client.connect()
        let gen = await client.sessionGeneration
        await device.setFaults(dropResponses: 4) // original + 3 retransmissions all lost
        _ = try await client.status()             // → HELLO/AUTH, then sent once more in the new session
        #expect(await client.sessionGeneration == gen + 1)
        await device.setFaults(dropResponses: 1000) // device stays silent: the request fails
        await #expect(throws: ClientError.self) { try await client.status() }
        await device.setFaults()
        _ = try await client.status()                // next request reconnects
    }

    @Test func deviceSessionLossRecoversViaZeroTagErr() async throws {
        let (client, device) = makeClient()
        try await client.connect()
        await device.powerCycle() // device forgets the session
        let s = try await client.status() // zero-tag ERR(AUTH) → HELLO/AUTH → retry
        #expect(s.uptimeS == 0)
    }

    @Test func deviceErrorsSurface() async throws {
        let (client, _) = makeClient()
        try await client.connect()
        await #expect(throws: ClientError.device(requestType: 0x20, code: ErrorCode.unsupported.rawValue)) {
            _ = try await client.dfuInfo()
        }
    }

    @Test func statusNotifications() async throws {
        var opts = DemoDevice.Options()
        opts.simulateActivity = true
        let (client, _) = makeClient(options: opts)
        try await client.connect()
        try await client.subscribeStatus(true)
        var got = false
        for await n in client.notifications {
            if case .status = n { got = true; break }
        }
        #expect(got)
    }
}

@Suite struct ClientAPITests {
    @Test func configReadWriteRoundTrip() async throws {
        let (client, _) = makeClient()
        try await client.connect()
        var cfg = try await client.readConfig()
        #expect(cfg == ConfigBlob.defaults)
        cfg.maxRunMs = 3100
        cfg.rules[1].debounce = 4
        try await client.writeConfig(cfg)
        #expect(try await client.readConfig() == cfg)
    }

    @Test func invalidConfigRejectedBeforeSending() async throws {
        let (client, device) = makeClient()
        try await client.connect()
        var cfg = ConfigBlob.defaults
        cfg.maxRunMs = 9000
        await #expect(throws: ClientError.self) { try await client.writeConfig(cfg) }
        #expect(await !device.executedRequests.contains(.cfgSet))
    }

    @Test func censusPaginates() async throws {
        let (client, device) = makeClient()
        try await client.connect()
        let entries = try await client.canCensus()
        #expect(entries.count == 9)
        #expect(await device.executedRequests.filter { $0 == .canCensus }.count == 2)
    }

    @Test func logAndSnapshot() async throws {
        let (client, _) = makeClient()
        try await client.connect()
        try await client.setMode(.manual)
        let log = try await client.readLog(since: 0)
        #expect(log.first?.type == .boot)
        #expect(log.last?.type == .mode)
        let st = try await client.armSnapshot()
        let frames = try await client.readSnapshot(count: Int(st.count))
        #expect(frames.count == 20)
        _ = try await client.busHealth()
    }
}

@Suite struct OTATests {
    func bundle(_ version: FirmwareVersion, git: UInt32 = 0xFEED) throws -> ReleaseBundle {
        var b = try ReleaseBundle(bin: DemoDevice.makeImage(slot: .a, version: version, git: git, size: 6000))
        b.images[.b] = try FirmwareImage(bytes: DemoDevice.makeImage(slot: .b, version: version, git: git, size: 6000))
        return b
    }

    @Test func fullUpdateConfirmsNewImage() async throws {
        let (client, device) = makeClient()
        let v = FirmwareVersion(major: 0, minor: 2, patch: 0)
        let phases = PhaseLog()
        let fw = try await OTAUpdater(client: client, bundle: try bundle(v)).run { phases.add($0.phase) }
        #expect(fw.runningSlot == .b)
        #expect(fw.slotB.version == v && fw.slotB.confirmed)
        #expect(await device.inBootloader == false)
        let seen = phases.all
        #expect(seen.contains(.enteringDFU) && seen.contains(.transferring) && seen.last == .done)

        // A second update goes to slot A (the other slot of the confirmed image).
        let v3 = FirmwareVersion(major: 0, minor: 3, patch: 0)
        let fw3 = try await OTAUpdater(client: client, bundle: try bundle(v3)).run { _ in }
        #expect(fw3.runningSlot == .a && fw3.slotA.version == v3 && fw3.slotA.confirmed)
    }

    @Test func resumeSkipsPagesAlreadyWritten() async throws {
        let (client, device) = makeClient()
        let v = FirmwareVersion(major: 0, minor: 2, patch: 0)
        let b = try bundle(v)
        try await client.connect()
        _ = try await client.enterDFU()
        let img = try b.image(for: .b)
        for page in 0..<3 {
            try await client.sendUnanswered(img.fragments(page: page))
            #expect(try await client.pageEnd(page: UInt16(page), crc32: img.pageCRC(page)).status == .ok)
        }
        await device.powerCycle() // back to slot A app, session lost
        let skipped = Counter()
        let fw = try await OTAUpdater(client: client, bundle: b).run { p in
            if p.phase == .transferring { skipped.set(p.pagesSkipped) }
        }
        #expect(skipped.value == 3)
        #expect(fw.runningSlot == .b && fw.slotB.confirmed)
    }

    @Test func lostFragmentsAndBadCRCAreRetried() async throws {
        let (client, device) = makeClient()
        await device.setFaults(dropData: 3, corruptPageEnd: true, confirmBusy: 2)
        var updater = OTAUpdater(client: client, bundle: try bundle(.init(major: 0, minor: 2, patch: 0)))
        updater.confirmBusyDelay = .milliseconds(5)
        let fw = try await updater.run { _ in }
        #expect(fw.slotB.confirmed)
    }

    @Test func alreadyRunningImageGoesStraightToConfirm() async throws {
        let (client, device) = makeClient()
        let b = try bundle(.init(major: 0, minor: 2, patch: 0))
        // Install without confirming.
        try await client.connect()
        _ = try await client.enterDFU()
        let img = try b.image(for: .b)
        for p in 0..<img.pageCount {
            try await client.sendUnanswered(img.fragments(page: p))
            _ = try await client.pageEnd(page: UInt16(p), crc32: img.pageCRC(p))
        }
        #expect(try await client.finish(size: UInt32(img.size), tag: img.tag(key: testKey)).status == .ok)
        _ = try await client.bootNewImage()
        #expect(try await client.fwInfo().slotB.confirmed == false)
        let before = await device.executedRequests.filter { $0 == .enterDFU }.count
        let fw = try await OTAUpdater(client: client, bundle: b).run { _ in }
        #expect(fw.slotB.confirmed)
        #expect(await device.executedRequests.filter { $0 == .enterDFU }.count == before)
    }

    @Test func wrongKeyImageRejectedByFinish() async throws {
        // Client and device disagree only on the image tag: simulate by tagging with another key.
        let (client, _) = makeClient()
        try await client.connect()
        _ = try await client.enterDFU()
        let img = try bundle(.init(major: 0, minor: 2, patch: 0)).image(for: .b)
        for p in 0..<img.pageCount {
            try await client.sendUnanswered(img.fragments(page: p))
            _ = try await client.pageEnd(page: UInt16(p), crc32: img.pageCRC(p))
        }
        let r = try await client.finish(size: UInt32(img.size), tag: img.tag(key: DeviceKey(bytes: [UInt8](repeating: 1, count: 16))!))
        #expect(r.status == .tag)
    }
}

final class PhaseLog: @unchecked Sendable {
    private let lock = NSLock()
    private var phases: [OTAProgress.Phase] = []
    func add(_ p: OTAProgress.Phase) { lock.lock(); if phases.last != p { phases.append(p) }; lock.unlock() }
    var all: [OTAProgress.Phase] { lock.lock(); defer { lock.unlock() }; return phases }
}

final class Counter: @unchecked Sendable {
    private let lock = NSLock()
    private var v = -1
    func set(_ x: Int) { lock.lock(); if v < 0 { v = x }; lock.unlock() }
    var value: Int { lock.lock(); defer { lock.unlock() }; return v }
}

@Suite struct BlackBoxDemoTests {
    @Test func diagnosticsAgainstDemoDevice() async throws {
        let (client, _) = makeClient()
        try await client.connect()
        let h = try await client.busHealth()
        #expect(h.diagnostics?.wakes == 2 && h.diagnostics?.staleEpisodes.count == h.rules.count)
        let log = try await client.readLog(since: 0)
        #expect(log.contains { $0.wakeSource == .canRxEdge && $0.wakeFirstDoorMs == 412 })
        #expect(log.contains { $0.type == .snapshot } && log.contains { $0.type == .ruleStale })
        let st = try await client.snapshotStatus()
        #expect(st.isFrozen && st.reason == .ruleTimeoutDeployed && st.triggerIndex == 64 && st.hasTriggerInfo)
        let frames = try await client.readSnapshot(count: Int(st.count))
        #expect(frames.count == Int(st.count))
        let cleared = try await client.clearSnapshot()
        #expect(cleared.state == .rolling && cleared.count == 0 && cleared.rawReason == 0)
        let armed = try await client.armSnapshot()
        #expect(armed.state == .done && armed.reason == .manual)
        try await client.move(.left, .deploy)
        let after = try await client.readLog(since: UInt32(log.count))
        #expect(after.contains { $0.moveCause == .command })
    }
}
