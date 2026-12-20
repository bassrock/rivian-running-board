import SwiftUI
import UniformTypeIdentifiers
import WTProtocol

struct DeviceListView: View {
    @Environment(AppModel.self) private var model
    @State private var showPairing = false
    @State private var showSimulator = false
    @State private var importKeys = false

    var body: some View {
        NavigationStack {
            List {
                if model.store.devices.isEmpty {
                    ContentUnavailableView("No devices", systemImage: "car.side",
                                           description: Text("Pair a running-board controller with its device key, or try the demo device."))
                }
                Section("Paired devices") {
                    ForEach(model.store.devices) { d in
                        Button { model.open(d) } label: {
                            HStack {
                                Image(systemName: icon(for: d.link)).frame(width: 28)
                                VStack(alignment: .leading) {
                                    Text(d.name).font(.headline)
                                    Text(subtitle(for: d)).font(.caption).foregroundStyle(.secondary)
                                }
                                Spacer()
                                Image(systemName: "chevron.right").foregroundStyle(.tertiary)
                            }
                        }
                        .foregroundStyle(.primary)
                    }
                    .onDelete { idx in idx.map { model.store.devices[$0] }.forEach(model.store.remove) }
                }
                Section {
                    Button { showPairing = true } label: { Label("Pair a device", systemImage: "plus.circle") }
                    Button { importKeys = true } label: { Label("Import devices.json", systemImage: "square.and.arrow.down") }
                    Button { showSimulator = true } label: { Label("Connect to host simulator (TCP)", systemImage: "desktopcomputer") }
                    Button { model.addDemoDevice() } label: { Label("Add demo device", systemImage: "wand.and.stars") }
                }
            }
            .navigationTitle("Running Boards")
            .sheet(isPresented: $showPairing) { PairingView() }
            .sheet(isPresented: $showSimulator) { SimulatorPairingView() }
            .fileImporter(isPresented: $importKeys, allowedContentTypes: [.json]) { result in
                if case let .success(url) = result { model.importKeyStore(url) }
            }
        }
    }

    private func icon(for link: DeviceLink) -> String {
        switch link {
        case .ble: "antenna.radiowaves.left.and.right"
        case .tcp: "desktopcomputer"
        case .demo: "wand.and.stars"
        }
    }

    private func subtitle(for d: PairedDevice) -> String {
        switch d.link {
        case .ble: "\(d.serial) · Bluetooth"
        case let .tcp(h, p): "\(d.serial) · \(h):\(p)"
        case .demo: "In-app simulated controller"
        }
    }
}

/// Add a TCP simulator target (fw/sim on the Mac, reachable as localhost from the iOS Simulator).
struct SimulatorPairingView: View {
    @Environment(AppModel.self) private var model
    @Environment(\.dismiss) private var dismiss
    @State private var host = "127.0.0.1"
    @State private var port = "7590"
    @State private var serial = "WTTBSIM00000001"
    @State private var keyText = ""

    var body: some View {
        NavigationStack {
            Form {
                Section("Simulator") {
                    TextField("Host", text: $host).textInputAutocapitalization(.never).autocorrectionDisabled()
                    TextField("Port", text: $port).keyboardType(.numberPad)
                }
                Section {
                    TextField("Serial", text: $serial).textInputAutocapitalization(.characters).autocorrectionDisabled()
                    TextField("Device key (32 hex) or wt1: code", text: $keyText, axis: .vertical)
                        .font(.body.monospaced()).textInputAutocapitalization(.never).autocorrectionDisabled()
                } header: { Text("Identity") } footer: {
                    Text("Use the key the simulator was provisioned with.")
                }
            }
            .navigationTitle("Host simulator")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Add") {
                        guard let code = PairingCode(keyText), let p = UInt16(port) else { return }
                        let s = code.serial ?? serial
                        do {
                            try model.store.add(PairedDevice(serial: s, name: "Simulator \(s)", link: .tcp(host: host, port: p)), key: code.key)
                            dismiss()
                        } catch { model.message = "\(error)" }
                    }
                    .disabled(PairingCode(keyText) == nil || UInt16(port) == nil)
                }
            }
        }
    }
}
