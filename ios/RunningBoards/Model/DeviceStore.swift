import Foundation
import Security
import WTProtocol

/// Device keys live in the Keychain, one generic-password item per serial.
enum KeychainKeys {
    static let service = "dev.bassrock.runningboards.devicekey"

    static func save(_ key: DeviceKey, serial: String) throws {
        let data = Data(key.hex.utf8)
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: serial,
        ]
        SecItemDelete(query as CFDictionary)
        var add = query
        add[kSecValueData as String] = data
        add[kSecAttrAccessible as String] = kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly
        let status = SecItemAdd(add as CFDictionary, nil)
        guard status == errSecSuccess else {
            throw NSError(domain: NSOSStatusErrorDomain, code: Int(status),
                          userInfo: [NSLocalizedDescriptionKey: "Keychain error \(status)"])
        }
    }

    static func load(serial: String) -> DeviceKey? {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: serial,
            kSecReturnData as String: true,
            kSecMatchLimit as String: kSecMatchLimitOne,
        ]
        var out: CFTypeRef?
        guard SecItemCopyMatching(query as CFDictionary, &out) == errSecSuccess, let d = out as? Data else { return nil }
        return DeviceKey(hex: String(decoding: d, as: UTF8.self))
    }

    static func delete(serial: String) {
        let query: [String: Any] = [
            kSecClass as String: kSecClassGenericPassword,
            kSecAttrService as String: service,
            kSecAttrAccount as String: serial,
        ]
        SecItemDelete(query as CFDictionary)
    }
}

/// How to reach a paired device.
enum DeviceLink: Codable, Hashable {
    case ble(peripheralID: UUID?)
    case tcp(host: String, port: UInt16)
    case demo
}

/// Non-secret metadata for a paired device (UserDefaults); the key itself is in the Keychain.
struct PairedDevice: Codable, Identifiable, Hashable {
    var serial: String
    var name: String
    var link: DeviceLink
    var id: String { serial }

    static let demoSerial = "WTTB00000000001"
    static let demoKey = DeviceKey(hex: "00112233445566778899aabbccddeeff")!
}

@MainActor
@Observable
final class DeviceStore {
    private(set) var devices: [PairedDevice] = []
    private let defaultsKey = "pairedDevices.v1"

    init() {
        if let d = UserDefaults.standard.data(forKey: defaultsKey),
           let list = try? JSONDecoder().decode([PairedDevice].self, from: d) {
            devices = list
        }
    }

    private func persist() {
        if let d = try? JSONEncoder().encode(devices) { UserDefaults.standard.set(d, forKey: defaultsKey) }
    }

    func key(for device: PairedDevice) -> DeviceKey? {
        if device.link == .demo { return PairedDevice.demoKey }
        return KeychainKeys.load(serial: device.serial)
    }

    func add(_ device: PairedDevice, key: DeviceKey) throws {
        if device.link != .demo { try KeychainKeys.save(key, serial: device.serial) }
        devices.removeAll { $0.serial == device.serial }
        devices.append(device)
        devices.sort { $0.name < $1.name }
        persist()
    }

    func updateLink(serial: String, link: DeviceLink) {
        guard let i = devices.firstIndex(where: { $0.serial == serial }) else { return }
        devices[i].link = link
        persist()
    }

    func remove(_ device: PairedDevice) {
        KeychainKeys.delete(serial: device.serial)
        devices.removeAll { $0.serial == device.serial }
        persist()
    }

    /// Imports the shared `devices.json` key store (spec section 10). Returns the number imported.
    func importKeyStore(_ data: Data) throws -> Int {
        let entries = try KeyStoreFile.parse(data)
        for e in entries {
            try add(PairedDevice(serial: e.serial, name: e.serial, link: .ble(peripheralID: nil)), key: e.key)
        }
        return entries.count
    }
}
