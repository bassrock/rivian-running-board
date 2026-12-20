import Foundation

/// A device key as entered or scanned. The provisioning QR code is `wt1:<serial>:<key hex>` (spec section 10);
/// a bare 32-hex-character key is also accepted (the serial then comes from the BLE advertisement).
public struct PairingCode: Equatable, Sendable {
    public var serial: String?
    public var key: DeviceKey

    public init(serial: String?, key: DeviceKey) {
        self.serial = serial
        self.key = key
    }

    public init?(_ text: String) {
        let t = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if t.lowercased().hasPrefix("wt1:") {
            let parts = t.split(separator: ":", omittingEmptySubsequences: false)
            guard parts.count == 3, !parts[1].isEmpty, parts[1].count <= 16,
                  let key = DeviceKey(hex: String(parts[2])) else { return nil }
            self.serial = String(parts[1])
            self.key = key
        } else {
            guard let key = DeviceKey(hex: t) else { return nil }
            self.serial = nil
            self.key = key
        }
    }

    public var qrString: String { "wt1:\(serial ?? ""):\(key.hex)" }
}

/// The shared client key store `~/.config/wtctl/devices.json` (spec section 10), for import into the app.
public enum KeyStoreFile {
    public struct Entry: Equatable, Sendable {
        public var serial: String
        public var key: DeviceKey
        public var address: String?
    }

    public enum Error: Swift.Error, Equatable, Sendable {
        case notAnObject
        case badKey(serial: String)
    }

    /// Parses the JSON object keyed by serial. Unknown fields are ignored. Entries are sorted by serial.
    public static func parse(_ data: Data) throws -> [Entry] {
        guard let obj = try JSONSerialization.jsonObject(with: data) as? [String: Any] else { throw Error.notAnObject }
        var out: [Entry] = []
        for (serial, value) in obj {
            guard let dict = value as? [String: Any], let hex = dict["key"] as? String, let key = DeviceKey(hex: hex) else {
                throw Error.badKey(serial: serial)
            }
            out.append(Entry(serial: serial, key: key, address: dict["address"] as? String))
        }
        return out.sorted { $0.serial < $1.serial }
    }
}
