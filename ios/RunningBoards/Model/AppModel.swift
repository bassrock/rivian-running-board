import Foundation
import Observation
import WTClient
import WTProtocol

@MainActor
@Observable
final class AppModel {
    let store = DeviceStore()
    private(set) var session: DeviceSession?
    /// A firmware file opened from the share sheet / Files, waiting for the Firmware screen.
    var pendingFirmwareURL: URL?
    var pendingKeyStoreURL: URL?
    var message: String?

    func open(_ device: PairedDevice) {
        if session?.device.serial == device.serial { return }
        session?.stop()
        guard let key = store.key(for: device) else {
            message = "No key stored for \(device.serial). Pair the device again."
            return
        }
        let s = DeviceSession(device: device, key: key, transport: makeTransport(for: device))
        session = s
        s.start()
    }

    func close() {
        session?.stop()
        session = nil
    }

    private func makeTransport(for device: PairedDevice) -> ByteTransport {
        switch device.link {
        case let .ble(id):
            let t = BLETransport(name: device.serial, peripheralID: id)
            let store = self.store
            t.onResolvedIdentifier = { uuid in store.updateLink(serial: device.serial, link: .ble(peripheralID: uuid)) }
            return t
        case let .tcp(host, port):
            return TCPTransport(host: host, port: port)
        case .demo:
            var opts = DemoDevice.Options()
            opts.serial = device.serial
            opts.simulateActivity = true
            opts.responseDelay = .milliseconds(40)
            return DemoTransport(device: DemoDevice(key: PairedDevice.demoKey, options: opts), name: "Demo device")
        }
    }

    func handleOpenURL(_ url: URL) {
        let ext = url.pathExtension.lowercased()
        if ext == "json" {
            pendingKeyStoreURL = url
            importKeyStore(url)
        } else {
            pendingFirmwareURL = url
            if let session { session.importFirmware(url: url); pendingFirmwareURL = nil }
        }
    }

    func importKeyStore(_ url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        do {
            let n = try store.importKeyStore(try Data(contentsOf: url))
            message = "Imported \(n) device key\(n == 1 ? "" : "s")"
        } catch {
            message = "Import failed: \(error)"
        }
        pendingKeyStoreURL = nil
    }

    func addDemoDevice() {
        try? store.add(PairedDevice(serial: PairedDevice.demoSerial, name: "Demo truck", link: .demo), key: PairedDevice.demoKey)
    }
}
