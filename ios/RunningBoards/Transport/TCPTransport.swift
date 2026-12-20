import Foundation
import Network
import WTClient

/// Byte stream to the host simulator (fw/sim) on TCP, default localhost:7590. Usable from the iOS Simulator,
/// where "localhost" is the Mac. No pacing by default (the simulator has no ATT limit).
actor TCPTransport: ByteTransport {
    nonisolated let events: AsyncStream<TransportEvent>
    nonisolated let displayName: String
    private nonisolated let cont: AsyncStream<TransportEvent>.Continuation
    private let host: String
    private let port: UInt16
    private let paced: Bool
    private var connection: NWConnection?
    private var ready = false
    private let queue = DispatchQueue(label: "tcp-transport")

    init(host: String = "127.0.0.1", port: UInt16 = 7590, paced: Bool = false) {
        self.host = host
        self.port = port
        self.paced = paced
        self.displayName = "Simulator \(host):\(port)"
        (events, cont) = AsyncStream.makeStream(bufferingPolicy: .unbounded)
    }

    var isConnected: Bool { ready }

    func connect() async throws {
        if ready { return }
        connection?.cancel()
        let c = NWConnection(host: NWEndpoint.Host(host), port: NWEndpoint.Port(rawValue: port)!, using: .tcp)
        connection = c
        let cont = self.cont
        try await withCheckedThrowingContinuation { (k: CheckedContinuation<Void, Error>) in
            let once = OnceFlag()
            c.stateUpdateHandler = { [weak self] st in
                switch st {
                case .ready:
                    if once.fire() { k.resume() }
                case let .failed(e), let .waiting(e):
                    if once.fire() { k.resume(throwing: TransportError("TCP: \(e.localizedDescription)")) }
                    c.cancel()
                case .cancelled:
                    if once.fire() { k.resume(throwing: TransportError("TCP cancelled")) }
                    Task { await self?.closed() }
                default:
                    break
                }
            }
            c.start(queue: queue)
        }
        ready = true
        cont.yield(.connected)
        receive(on: c)
    }

    private nonisolated func receive(on c: NWConnection) {
        let cont = self.cont
        c.receive(minimumIncompleteLength: 1, maximumLength: 4096) { [weak self] data, _, isComplete, error in
            if let data, !data.isEmpty { cont.yield(.bytes([UInt8](data))) }
            if isComplete || error != nil {
                c.cancel()
                Task { await self?.closed() }
            } else {
                self?.receive(on: c)
            }
        }
    }

    private func closed() {
        guard ready else { return }
        ready = false
        cont.yield(.disconnected)
    }

    func disconnect() async {
        connection?.cancel()
        connection = nil
        closed()
    }

    func write(_ bytes: [UInt8]) async throws {
        guard ready, let c = connection else { throw TransportError("not connected") }
        if paced {
            var i = 0
            while i < bytes.count {
                let n = min(20, bytes.count - i)
                try await send(Data(bytes[i..<(i + n)]), on: c)
                try await Task.sleep(for: .milliseconds(30))
                i += n
            }
        } else {
            try await send(Data(bytes), on: c)
        }
    }

    private nonisolated func send(_ d: Data, on c: NWConnection) async throws {
        try await withCheckedThrowingContinuation { (k: CheckedContinuation<Void, Error>) in
            c.send(content: d, completion: .contentProcessed { e in
                if let e { k.resume(throwing: TransportError("TCP send: \(e.localizedDescription)")) } else { k.resume() }
            })
        }
    }
}

/// Thread-safe one-shot flag.
final class OnceFlag: @unchecked Sendable {
    private let lock = NSLock()
    private var fired = false
    func fire() -> Bool {
        lock.lock(); defer { lock.unlock() }
        if fired { return false }
        fired = true
        return true
    }
}
