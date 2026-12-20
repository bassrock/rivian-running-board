import Foundation
import WTProtocol

public enum ClientError: Error, Sendable, Equatable, CustomStringConvertible {
    case notConnected
    case timeout(String)
    case device(requestType: UInt8, code: UInt8)
    case locked
    case authFailed
    case unsupportedProtocol(major: UInt8)
    case badResponse(String)
    case wrongMode(expected: ImageMode)
    case configRejected(CfgCommitResponse.Reason?)
    case invalidConfig([ConfigIssue])
    case disconnected
    case cancelled

    public var description: String {
        switch self {
        case .notConnected: return "Not connected"
        case let .timeout(what): return "No answer to \(what)"
        case let .device(t, c):
            let name = MessageType(rawValue: t).map { "\($0)" } ?? String(format: "0x%02X", t)
            return "Device refused \(name): \(ErrorCode(rawValue: c)?.description ?? "code \(c)")"
        case .locked: return "Device locked out after bad authentication; wait 30 s"
        case .authFailed: return "Authentication failed: check the device key"
        case let .unsupportedProtocol(m): return "Unsupported protocol version \(m)"
        case let .badResponse(m): return "Bad response: \(m)"
        case let .wrongMode(e): return "Device is not in \(e == .app ? "app" : "bootloader") mode"
        case let .configRejected(r): return "Config rejected: \(r.map { "\($0)" } ?? "unknown reason")"
        case let .invalidConfig(issues): return "Invalid config: " + issues.map(\.description).joined(separator: "; ")
        case .disconnected: return "Disconnected"
        case .cancelled: return "Cancelled"
        }
    }

    public var errorCode: ErrorCode? {
        if case let .device(_, c) = self { return ErrorCode(rawValue: c) }
        return nil
    }
}

public enum DeviceNotification: Sendable {
    case status(DeviceStatus)
    case event(LogRecord)
    case canRecords(CanRecordsNotification)
}

public enum ConnectionState: Sendable, Equatable {
    case disconnected
    case connecting
    case authenticating
    case ready(ImageMode)
    case resetting
    case failed(String)

    public var isReady: Bool { if case .ready = self { return true } else { return false } }
}

/// Timing knobs; defaults follow the spec. Tests shrink them.
public struct ClientTiming: Sendable {
    public var timeoutScale: Double = 1
    public var resetDelay: Duration = .seconds(1)
    public var keepaliveInterval: Duration = .seconds(15)
    public var reconnectAttempts = 20
    public var reconnectDelay: Duration = .seconds(1)
    public static let standard = ClientTiming()
    public init() {}

    func timeout(_ t: MessageType) -> Duration { t.timeout * timeoutScale }
    var helloTimeout: Duration { .milliseconds(1500) * timeoutScale }
}

/// Authenticated request/response client (spec sections 3–4). One request outstanding at a time;
/// retransmissions keep `seq`; after an unanswered request the session is restarted with HELLO.
public actor DeviceClient {
    public let transport: ByteTransport
    public let key: DeviceKey
    public let timing: ClientTiming
    public var autoReconnect = true

    public private(set) var state: ConnectionState = .disconnected { didSet { if state != oldValue { stateCont.yield(state) } } }
    public private(set) var hello: HelloResponse?
    /// Incremented on every successful AUTH; anything session-scoped (staging, subscriptions) belongs to one generation.
    public private(set) var sessionGeneration = 0
    public private(set) var droppedFrames = 0
    public private(set) var rejectedTags = 0

    public nonisolated let notifications: AsyncStream<DeviceNotification>
    public nonisolated let states: AsyncStream<ConnectionState>
    private let notifCont: AsyncStream<DeviceNotification>.Continuation
    private let stateCont: AsyncStream<ConnectionState>.Continuation

    private var decoder = FrameDecoder()
    private var crypto: SessionCrypto?
    private var seq: UInt8 = 0
    private var consecutiveRejects = 0
    private var lostDeviceFrames = 0
    private var needsResync = false
    private var readerTask: Task<Void, Never>?
    private var keepaliveTask: Task<Void, Never>?
    private var reconnectTask: Task<Void, Never>?
    private var userDisconnected = false
    private var lastActivity = ContinuousClock.now

    // Desired session-scoped subscriptions, restored after every handshake.
    private var wantStatus = false
    private var wantCAN: [CanSubscription] = []

    // Single waiter for the outstanding request.
    private struct Waiter {
        let id: Int
        let match: @Sendable (Frame) -> Bool
        var cont: CheckedContinuation<Frame?, Never>?
        var result: Frame?
        var failed = false
    }
    private var waiter: Waiter?
    private var nextWaiterID = 0

    // Request serialization.
    private var busy = false
    private var lockQueue: [CheckedContinuation<Void, Never>] = []

    public init(transport: ByteTransport, key: DeviceKey, timing: ClientTiming = .standard) {
        self.transport = transport
        self.key = key
        self.timing = timing
        (notifications, notifCont) = AsyncStream.makeStream(bufferingPolicy: .bufferingNewest(64))
        (states, stateCont) = AsyncStream.makeStream(bufferingPolicy: .bufferingNewest(16))
    }

    // MARK: Lifecycle

    /// Connects the transport and authenticates. Safe to call when already connected.
    public func connect() async throws {
        userDisconnected = false
        startReaderIfNeeded()
        await lock()
        defer { unlock() }
        try await ensureSessionLocked()
        startKeepalive()
    }

    public func disconnect() async {
        userDisconnected = true
        reconnectTask?.cancel(); reconnectTask = nil
        keepaliveTask?.cancel(); keepaliveTask = nil
        crypto = nil
        hello = nil
        failWaiter()
        await transport.disconnect()
        state = .disconnected
    }

    public func setAutoReconnect(_ on: Bool) { autoReconnect = on }

    private func startReaderIfNeeded() {
        guard readerTask == nil else { return }
        let events = transport.events
        readerTask = Task { [weak self] in
            for await ev in events {
                guard let self else { return }
                await self.handle(ev)
            }
        }
    }

    private func startKeepalive() {
        guard keepaliveTask == nil else { return }
        let interval = timing.keepaliveInterval
        keepaliveTask = Task { [weak self] in
            while !Task.isCancelled {
                try? await Task.sleep(for: interval / 3)
                guard let self else { return }
                await self.keepaliveTick(interval: interval)
            }
        }
    }

    private func keepaliveTick(interval: Duration) async {
        guard state.isReady, !busy, ContinuousClock.now - lastActivity >= interval else { return }
        if case .ready(.app) = state {
            _ = try? await send(.status)
        } else {
            _ = try? await send(.fwInfo)
        }
    }

    // MARK: Incoming

    private func handle(_ ev: TransportEvent) async {
        switch ev {
        case .connected:
            break
        case .disconnected:
            crypto = nil
            decoder.reset()
            failWaiter()
            if state != .resetting { state = .disconnected }
            if autoReconnect, !userDisconnected, state != .resetting { scheduleReconnect() }
        case let .bytes(b):
            for f in decoder.feed(b) { handleFrame(f) }
            droppedFrames = decoder.droppedFrames
        }
    }

    private func handleFrame(_ f: Frame) {
        if f.isZeroTag {
            // Only HELLO_R and the unauthenticated ERR may carry a zero tag.
            if f.type == MessageType.hello.responseType || f.type == errorFrameType { deliver(f) }
            return
        }
        guard var c = crypto else { return }
        let previous = c.lastRx
        switch c.open(f) {
        case let .accepted(ctr):
            crypto = c
            consecutiveRejects = 0
            // Gaps in the device counter are lost device frames; more than 16 per session → resync.
            lostDeviceFrames += Int(ctr &- previous &- 1)
            if lostDeviceFrames > 16 { needsResync = true }
            if (0xC0...0xCF).contains(f.type) { notify(f) } else { deliver(f) }
        case .rejected:
            rejectedTags += 1
            consecutiveRejects += 1
            // A run of unverifiable frames means we lost more than the 16-frame window.
            if consecutiveRejects >= 3 { needsResync = true }
        case .zeroTag:
            break
        }
    }

    private func notify(_ f: Frame) {
        switch NotificationType(rawValue: f.type) {
        case .status: if let s = try? DeviceStatus(payload: f.payload) { notifCont.yield(.status(s)) }
        case .event: if let r = try? LogRecord(payload: f.payload) { notifCont.yield(.event(r)) }
        case .canRecords: if let r = try? CanRecordsNotification(payload: f.payload) { notifCont.yield(.canRecords(r)) }
        case nil: break
        }
    }

    private func deliver(_ f: Frame) {
        guard var w = waiter, w.result == nil, !w.failed, w.match(f) else { return }
        if let c = w.cont {
            waiter = nil
            c.resume(returning: f)
        } else {
            w.result = f // arrived before we started waiting
            waiter = w
        }
    }

    private func failWaiter() {
        guard var w = waiter else { return }
        if let c = w.cont {
            waiter = nil
            c.resume(returning: nil)
        } else {
            w.failed = true
            waiter = w
        }
    }

    /// Registers the waiter, writes `bytes`, then waits up to `timeout` (counted after the write) for a
    /// matching frame. Registering first means a response that arrives during a slow paced write is not lost.
    private func writeAndAwait(_ bytes: [UInt8], timeout: Duration,
                               match: @escaping @Sendable (Frame) -> Bool) async throws -> Frame? {
        nextWaiterID += 1
        let id = nextWaiterID
        if let old = waiter, let c = old.cont { c.resume(returning: nil) }
        waiter = Waiter(id: id, match: match)
        do { try await transport.write(bytes) } catch {
            if waiter?.id == id { waiter = nil }
            throw error
        }
        lastActivity = .now
        guard let w = waiter, w.id == id else { return nil }
        if w.result != nil || w.failed {
            waiter = nil
            return w.result
        }
        return await withCheckedContinuation { cont in
            waiter?.cont = cont
            Task { [weak self] in
                try? await Task.sleep(for: timeout)
                await self?.expire(id)
            }
        }
    }

    private func expire(_ id: Int) {
        if let w = waiter, w.id == id, let c = w.cont { waiter = nil; c.resume(returning: nil) }
    }

    // MARK: Lock

    private func lock() async {
        if !busy { busy = true; return }
        await withCheckedContinuation { lockQueue.append($0) }
    }

    private func unlock() {
        if lockQueue.isEmpty { busy = false } else { lockQueue.removeFirst().resume() }
    }

    // MARK: Session

    private func ensureSessionLocked() async throws {
        if crypto != nil, !needsResync, state.isReady { return }
        if !(await transport.isConnected) {
            state = .connecting
            do { try await transport.connect() } catch {
                state = .failed(String(describing: error))
                throw error
            }
        }
        try await handshakeLocked()
    }

    private func handshakeLocked() async throws {
        state = .authenticating
        crypto = nil
        needsResync = false
        consecutiveRejects = 0
        lostDeviceFrames = 0
        decoder.reset()
        var lastError: ClientError = .timeout("HELLO")
        for _ in 0..<3 {
            var cn = [UInt8](repeating: 0, count: 8)
            for i in cn.indices { cn[i] = UInt8.random(in: 0...255) }
            seq &+= 1
            let s = seq
            let frame = Frame(type: MessageType.hello.rawValue, seq: s, payload: cn)
            let helloResp = MessageType.hello.responseType
            let r: Frame?
            do {
                r = try await writeAndAwait([0] + frame.wire(), timeout: timing.helloTimeout) { f in
                    f.isZeroTag && ((f.type == helloResp && f.seq == s) || f.type == errorFrameType)
                }
            } catch {
                state = .failed(String(describing: error)); throw error
            }
            guard let r else { continue }
            if r.type == errorFrameType {
                let e = try ErrorResponse(payload: r.payload)
                if e.code == .locked { state = .failed("locked"); throw ClientError.locked }
                lastError = .device(requestType: e.requestType, code: e.rawCode)
                continue
            }
            let h = try HelloResponse(payload: r.payload)
            guard h.protoMajor == 2 else { state = .failed("protocol"); throw ClientError.unsupportedProtocol(major: h.protoMajor) }
            crypto = SessionCrypto(key: key, clientNonce: cn, deviceNonce: h.deviceNonce, localDirection: .client)
            let rejectedBefore = rejectedTags
            do {
                // The AUTH response is accepted only if its tag verifies: that authenticates the device.
                _ = try await exchangeLocked(.auth, allowResync: false)
            } catch ClientError.timeout(_) {
                crypto = nil
                // Frames arrived but none verified: the device does not hold our key (or is an impostor).
                lastError = rejectedTags > rejectedBefore ? .authFailed : .timeout("AUTH")
                continue
            } catch let ClientError.device(_, code) where code == ErrorCode.auth.rawValue {
                // Zero-tag ERR(AUTH): the device could not verify our AUTH tag, i.e. wrong key.
                // Do not retry: every attempt counts towards the 5-bad-tag lockout.
                crypto = nil
                state = .failed(ClientError.authFailed.description)
                throw ClientError.authFailed
            }
            hello = h
            sessionGeneration += 1
            state = .ready(h.mode ?? .app)
            await restoreSubscriptionsLocked()
            return
        }
        crypto = nil
        state = .failed(lastError.description)
        throw lastError
    }

    private func restoreSubscriptionsLocked() async {
        guard case .ready(.app) = state else { return }
        if wantStatus { _ = try? await exchangeLocked(.subscribeStatus(true), allowResync: false) }
        if !wantCAN.isEmpty { _ = try? await exchangeLocked(.canSubscribe(wantCAN), allowResync: false) }
    }

    /// Sends one tagged request and waits for its response, retransmitting up to 3 times.
    private func exchangeLocked(_ req: Request, allowResync: Bool) async throws -> Frame {
        guard crypto != nil else { throw ClientError.notConnected }
        let type = req.type
        let payload = try req.payload()
        seq &+= 1
        let s = seq
        let respType = type.responseType
        let reqType = type.rawValue
        for _ in 0...3 {
            guard var c = crypto else { throw ClientError.disconnected }
            let frame = c.seal(type: reqType, seq: s, payload: payload)
            crypto = c
            guard let r = try await writeAndAwait(frame.wire(), timeout: timing.timeout(type), match: { f in
                if f.isZeroTag { return f.type == errorFrameType }
                if f.seq != s { return false }
                return f.type == respType || (f.type == errorFrameType && f.payload.first == reqType)
            }) else {
                if crypto == nil { throw ClientError.disconnected }
                continue
            }
            if r.isZeroTag {
                // Unauthenticated ERR: only a hint that the device has no session for us.
                let e = try? ErrorResponse(payload: r.payload)
                if e?.code == .locked { crypto = nil; state = .failed("locked"); throw ClientError.locked }
                needsResync = true
                throw ClientError.device(requestType: reqType, code: ErrorCode.auth.rawValue)
            }
            if r.type == errorFrameType {
                let e = try ErrorResponse(payload: r.payload)
                throw ClientError.device(requestType: e.requestType, code: e.rawCode)
            }
            return r
        }
        needsResync = true
        if allowResync { try? await handshakeLocked() }
        throw ClientError.timeout("\(type)")
    }

    // MARK: Public request API

    /// Sends a request on an authenticated session (connecting/resyncing first if needed) and returns the
    /// response payload. A zero-tag ERR(AUTH) triggers one HELLO/AUTH and one retry.
    @discardableResult
    public func send(_ req: Request) async throws -> [UInt8] {
        precondition(req.type.expectsResponse, "use sendUnanswered for DATA")
        await lock()
        defer { unlock() }
        try await ensureSessionLocked()
        do {
            return try await exchangeLocked(req, allowResync: true).payload
        } catch let ClientError.device(_, code) where code == ErrorCode.auth.rawValue && needsResync {
            // Zero-tag ERR(AUTH): the device lost our session. HELLO/AUTH and send once more.
            try await handshakeLocked()
            return try await exchangeLocked(req, allowResync: false).payload
        } catch ClientError.timeout(_) where state.isReady {
            // All retransmissions timed out and the session was restarted: send once more in the new
            // session (the response cache is gone, so this may execute twice; app requests are idempotent).
            return try await exchangeLocked(req, allowResync: false).payload
        }
    }

    /// Sends DATA frames (never answered). Each consumes a counter.
    public func sendUnanswered(_ reqs: [Request]) async throws {
        await lock()
        defer { unlock() }
        try await ensureSessionLocked()
        for req in reqs {
            guard var c = crypto else { throw ClientError.disconnected }
            seq &+= 1 // DATA takes a seq like any request (same as wtctl), though nothing depends on it
            let frame = c.seal(type: req.type.rawValue, seq: seq, payload: try req.payload())
            crypto = c
            try await transport.write(frame.wire())
        }
        lastActivity = .now
    }

    /// Sends a request after which the device resets (ENTER_DFU, BOOT, REBOOT), then waits, reconnects and
    /// re-authenticates. Returns the new HELLO response.
    @discardableResult
    public func sendExpectingReset(_ req: Request) async throws -> HelloResponse {
        await lock()
        defer { unlock() }
        try await ensureSessionLocked()
        do {
            let r = try await exchangeLocked(req, allowResync: false)
            _ = try OkResponse(payload: r.payload)
        } catch ClientError.timeout(_) {
            // The response can lose the race with the reset. Never re-send (BOOT in particular): reconnect
            // and let the caller decide from HELLO mode / FW_INFO.
        }
        return try await reconnectAfterResetLocked()
    }

    private func reconnectAfterResetLocked() async throws -> HelloResponse {
        crypto = nil
        hello = nil
        state = .resetting
        try? await Task.sleep(for: timing.resetDelay)
        var lastError: Error = ClientError.timeout("reconnect")
        for attempt in 0..<timing.reconnectAttempts {
            if Task.isCancelled { throw ClientError.cancelled }
            // Link up but device silent for two rounds: drop it and reconnect.
            if attempt > 0, attempt % 2 == 0, await transport.isConnected { await transport.disconnect() }
            do {
                if !(await transport.isConnected) { try await transport.connect() }
                try await handshakeLocked()
                if let h = hello { return h }
            } catch ClientError.locked {
                throw ClientError.locked
            } catch {
                lastError = error
                state = .resetting
                try? await Task.sleep(for: timing.reconnectDelay)
            }
        }
        state = .failed(String(describing: lastError))
        throw lastError
    }

    private func scheduleReconnect() {
        guard reconnectTask == nil else { return }
        reconnectTask = Task { [weak self] in
            guard let self else { return }
            for attempt in 0..<1000 {
                if Task.isCancelled { break }
                let delay = self.timing.reconnectDelay * Double(min(attempt + 1, 10))
                try? await Task.sleep(for: delay)
                if await self.tryReconnect() { break }
            }
            await self.clearReconnectTask()
        }
    }

    private func clearReconnectTask() { reconnectTask = nil }

    private func tryReconnect() async -> Bool {
        guard autoReconnect, !userDisconnected else { return true }
        if state.isReady { return true }
        await lock()
        defer { unlock() }
        do { try await ensureSessionLocked(); return true } catch ClientError.locked { return false } catch { return false }
    }

    // MARK: Subscriptions (remembered and restored after resync/reconnect)

    public func subscribeStatus(_ on: Bool) async throws {
        wantStatus = on
        _ = try OkResponse(payload: try await send(.subscribeStatus(on)))
    }

    public func subscribeCAN(_ subs: [CanSubscription]) async throws {
        wantCAN = subs
        _ = try OkResponse(payload: try await send(.canSubscribe(subs)))
    }
}

extension Duration {
    static func * (lhs: Duration, rhs: Double) -> Duration {
        let ns = Double(lhs.components.seconds) * 1e9 + Double(lhs.components.attoseconds) / 1e9
        return .nanoseconds(Int64(ns * rhs))
    }
}
