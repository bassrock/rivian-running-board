@preconcurrency import CoreBluetooth
import Foundation
import WTClient

enum BLEConstants {
    static let service = CBUUID(string: "FFE0")
    static let characteristic = CBUUID(string: "FFE1")
    static let namePrefix = "WTTB"
    /// Measured: 20-byte writes without response every 30 ms are lossless; faster pacing loses data.
    static let chunkSize = 20
    static let pacing: Duration = .milliseconds(30)
}

struct DiscoveredPeripheral: Identifiable, Hashable {
    let id: UUID
    var name: String
    var rssi: Int
    var lastSeen: Date
}

/// Owns the single CBCentralManager: scanning, connecting, and routing peripheral events to transports.
@MainActor
final class BLECentral: NSObject, ObservableObject {
    static let shared = BLECentral()

    @Published private(set) var state: CBManagerState = .unknown
    @Published private(set) var discovered: [UUID: DiscoveredPeripheral] = [:]
    @Published private(set) var isScanning = false

    private var manager: CBCentralManager!
    private var poweredOnWaiters: [CheckedContinuation<Void, Never>] = []
    private var connectWaiters: [UUID: CheckedContinuation<Void, Error>] = [:]
    private var transports: [UUID: BLETransport] = [:]
    private var peripherals: [UUID: CBPeripheral] = [:]
    private var wantScan = false

    override private init() {
        super.init()
        manager = CBCentralManager(delegate: self, queue: .main)
    }

    var sortedDiscovered: [DiscoveredPeripheral] { discovered.values.sorted { $0.rssi > $1.rssi } }

    func startScan() {
        wantScan = true
        guard state == .poweredOn else { return }
        // Scan by service UUID; also accept name-prefix matches in case the module omits the service in adverts.
        manager.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: true])
        isScanning = true
    }

    func stopScan() {
        wantScan = false
        manager.stopScan()
        isScanning = false
    }

    func waitPoweredOn() async throws {
        if state == .poweredOn { return }
        if state == .unauthorized { throw TransportError("Bluetooth permission denied") }
        if state == .unsupported { throw TransportError("Bluetooth LE is not supported on this device") }
        await withCheckedContinuation { poweredOnWaiters.append($0) }
    }

    func peripheral(for id: UUID) -> CBPeripheral? {
        if let p = peripherals[id] { return p }
        if let p = manager.retrievePeripherals(withIdentifiers: [id]).first { peripherals[id] = p; return p }
        return nil
    }

    func register(_ t: BLETransport, for id: UUID) { transports[id] = t }

    func connect(_ p: CBPeripheral, timeout: Duration = .seconds(12)) async throws {
        let id = p.identifier
        let timer = Task { [weak self] in
            try? await Task.sleep(for: timeout)
            guard !Task.isCancelled else { return }
            self?.connectTimedOut(id)
        }
        defer { timer.cancel() }
        try await withCheckedThrowingContinuation { (c: CheckedContinuation<Void, Error>) in
            connectWaiters.removeValue(forKey: id)?.resume(throwing: TransportError("superseded"))
            connectWaiters[id] = c
            manager.connect(p, options: nil)
        }
    }

    private func connectTimedOut(_ id: UUID) {
        guard let c = connectWaiters.removeValue(forKey: id) else { return }
        c.resume(throwing: TransportError("connect timed out"))
        if let p = peripherals[id] { manager.cancelPeripheralConnection(p) }
    }

    func cancel(_ p: CBPeripheral) { manager.cancelPeripheralConnection(p) }

    /// Scans until a peripheral advertising `name` appears (used when the stored UUID is unknown).
    func find(name: String, timeout: Duration = .seconds(10)) async throws -> CBPeripheral {
        let start = ContinuousClock.now
        let wasScanning = wantScan
        startScan()
        defer { if !wasScanning { stopScan() } }
        while ContinuousClock.now - start < timeout {
            if let d = discovered.values.first(where: { $0.name == name }), let p = peripheral(for: d.id) { return p }
            try await Task.sleep(for: .milliseconds(200))
        }
        throw TransportError("\(name) not found nearby")
    }
}

extension BLECentral: CBCentralManagerDelegate {
    nonisolated func centralManagerDidUpdateState(_ central: CBCentralManager) {
        MainActor.assumeIsolated {
            state = central.state
            if central.state == .poweredOn {
                poweredOnWaiters.forEach { $0.resume() }
                poweredOnWaiters.removeAll()
                if wantScan { startScan() }
            } else {
                isScanning = false
            }
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                                    advertisementData: [String: Any], rssi RSSI: NSNumber) {
        let advName = advertisementData[CBAdvertisementDataLocalNameKey] as? String
        let hasService = (advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID] ?? []).contains(CBUUID(string: "FFE0"))
        MainActor.assumeIsolated {
            let name = advName ?? peripheral.name ?? ""
            guard name.hasPrefix(BLEConstants.namePrefix) || hasService else { return }
            peripherals[peripheral.identifier] = peripheral
            discovered[peripheral.identifier] = DiscoveredPeripheral(id: peripheral.identifier, name: name.isEmpty ? "FFE0 device" : name,
                                                                     rssi: RSSI.intValue, lastSeen: Date())
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        MainActor.assumeIsolated {
            connectWaiters.removeValue(forKey: peripheral.identifier)?.resume()
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        let msg = error?.localizedDescription ?? "connect failed"
        MainActor.assumeIsolated {
            connectWaiters.removeValue(forKey: peripheral.identifier)?.resume(throwing: TransportError(msg))
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        MainActor.assumeIsolated {
            connectWaiters.removeValue(forKey: peripheral.identifier)?.resume(throwing: TransportError("disconnected"))
            transports[peripheral.identifier]?.linkDropped()
        }
    }
}

/// FFE1 byte pipe: 20-byte write-without-response chunks at ≥ 30 ms, notifications in.
@MainActor
final class BLETransport: NSObject, ByteTransport {
    nonisolated let events: AsyncStream<TransportEvent>
    nonisolated let displayName: String
    private nonisolated let cont: AsyncStream<TransportEvent>.Continuation

    private let central: BLECentral
    private var peripheralID: UUID?
    private var peripheral: CBPeripheral?
    private var characteristic: CBCharacteristic?
    private var setupWaiter: CheckedContinuation<Void, Error>?
    private var readyWaiter: CheckedContinuation<Void, Never>?
    private var lastWrite = ContinuousClock.now - .seconds(1)
    private var linked = false
    /// Called when the peripheral UUID becomes known (first connection by name).
    var onResolvedIdentifier: (@MainActor (UUID) -> Void)?

    init(name: String, peripheralID: UUID?, central: BLECentral = .shared) {
        self.displayName = name
        self.peripheralID = peripheralID
        self.central = central
        (events, cont) = AsyncStream.makeStream(bufferingPolicy: .unbounded)
        super.init()
    }

    var isConnected: Bool { linked && characteristic != nil && peripheral?.state == .connected }

    func connect() async throws {
        if isConnected { return }
        try await central.waitPoweredOn()
        var p: CBPeripheral?
        if let id = peripheralID { p = central.peripheral(for: id) }
        if p == nil {
            p = try await central.find(name: displayName)
            if let id = p?.identifier { peripheralID = id; onResolvedIdentifier?(id) }
        }
        guard let p else { throw TransportError("device not found") }
        peripheral = p
        p.delegate = self
        central.register(self, for: p.identifier)
        if p.state != .connected { try await central.connect(p) }
        try await withCheckedThrowingContinuation { (c: CheckedContinuation<Void, Error>) in
            setupWaiter = c
            p.discoverServices([BLEConstants.service])
        }
        linked = true
        cont.yield(.connected)
    }

    func disconnect() async {
        if let p = peripheral { central.cancel(p) }
        characteristic = nil
        if linked { linked = false; cont.yield(.disconnected) }
    }

    func linkDropped() {
        characteristic = nil
        failSetup(TransportError("disconnected"))
        if linked { linked = false; cont.yield(.disconnected) }
    }

    private func failSetup(_ e: Error) {
        setupWaiter?.resume(throwing: e)
        setupWaiter = nil
    }

    /// DeviceClient keeps one frame in flight at a time, so writes never interleave.
    func write(_ bytes: [UInt8]) async throws {
        try await writePaced(bytes)
    }

    private func writePaced(_ bytes: [UInt8]) async throws {
        var i = 0
        while i < bytes.count {
            guard let p = peripheral, let c = characteristic, p.state == .connected else { throw TransportError("not connected") }
            let since = ContinuousClock.now - lastWrite
            if since < BLEConstants.pacing { try await Task.sleep(for: BLEConstants.pacing - since) }
            if !p.canSendWriteWithoutResponse {
                await withCheckedContinuation { readyWaiter = $0 }
            }
            let n = min(BLEConstants.chunkSize, bytes.count - i)
            p.writeValue(Data(bytes[i..<(i + n)]), for: c, type: .withoutResponse)
            lastWrite = .now
            i += n
        }
    }
}

extension BLETransport: CBPeripheralDelegate {
    nonisolated func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        MainActor.assumeIsolated {
            if let error { failSetup(error); return }
            guard let s = peripheral.services?.first(where: { $0.uuid == BLEConstants.service }) else {
                failSetup(TransportError("service FFE0 not found")); return
            }
            peripheral.discoverCharacteristics([BLEConstants.characteristic], for: s)
        }
    }

    nonisolated func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        MainActor.assumeIsolated {
            if let error { failSetup(error); return }
            guard let c = service.characteristics?.first(where: { $0.uuid == BLEConstants.characteristic }) else {
                failSetup(TransportError("characteristic FFE1 not found")); return
            }
            characteristic = c
            peripheral.setNotifyValue(true, for: c)
        }
    }

    nonisolated func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic, error: Error?) {
        MainActor.assumeIsolated {
            if let error { failSetup(error); return }
            setupWaiter?.resume()
            setupWaiter = nil
        }
    }

    nonisolated func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard error == nil, let v = characteristic.value, !v.isEmpty else { return }
        cont.yield(.bytes([UInt8](v)))
    }

    nonisolated func peripheralIsReady(toSendWriteWithoutResponse peripheral: CBPeripheral) {
        MainActor.assumeIsolated {
            readyWaiter?.resume()
            readyWaiter = nil
        }
    }
}
