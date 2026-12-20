@preconcurrency import AVFoundation
import SwiftUI
import WTProtocol

/// Pick a nearby controller (advertised name = serial) and enter or scan its device key.
struct PairingView: View {
    @Environment(AppModel.self) private var model
    @Environment(\.dismiss) private var dismiss
    @ObservedObject private var ble = BLECentral.shared
    @State private var selected: DiscoveredPeripheral?
    @State private var manualSerial = ""
    @State private var keyText = ""
    @State private var scanning = false
    @State private var error: String?

    private var code: PairingCode? { PairingCode(keyText) }
    private var serial: String? {
        code?.serial ?? selected?.name ?? (manualSerial.isEmpty ? nil : manualSerial.uppercased())
    }

    var body: some View {
        NavigationStack {
            Form {
                Section {
                    if ble.state != .poweredOn {
                        Label(bluetoothText, systemImage: "exclamationmark.triangle").foregroundStyle(.orange)
                    }
                    ForEach(ble.sortedDiscovered) { p in
                        Button { selected = p } label: {
                            HStack {
                                Image(systemName: selected?.id == p.id ? "checkmark.circle.fill" : "circle")
                                Text(p.name).font(.body.monospaced())
                                Spacer()
                                Text("\(p.rssi) dBm").font(.caption).foregroundStyle(.secondary)
                            }
                        }
                        .foregroundStyle(.primary)
                    }
                    if ble.discovered.isEmpty && ble.state == .poweredOn {
                        HStack { ProgressView(); Text("Scanning for WTTB… controllers").foregroundStyle(.secondary) }
                    }
                } header: { Text("Nearby controllers") } footer: {
                    Text("Scans for service FFE0 / names starting with WTTB. Wake the truck so the controller advertises.")
                }

                Section {
                    TextField("Serial (if not listed)", text: $manualSerial)
                        .textInputAutocapitalization(.characters).autocorrectionDisabled()
                        .font(.body.monospaced())
                    TextField("32 hex characters or wt1:… code", text: $keyText, axis: .vertical)
                        .font(.body.monospaced()).textInputAutocapitalization(.never).autocorrectionDisabled()
                    Button { scanning = true } label: { Label("Scan QR code", systemImage: "qrcode.viewfinder") }
                    if !keyText.isEmpty && code == nil {
                        Text("Not a valid key: expected 32 hex characters").font(.caption).foregroundStyle(.red)
                    }
                    if let c = code, let s = c.serial, let sel = selected, sel.name != s {
                        Text("QR code is for \(s), selected \(sel.name)").font(.caption).foregroundStyle(.orange)
                    }
                } header: { Text("Device key") } footer: {
                    Text("The key was printed as hex and as a QR code by tools/provision.py. It is stored in the Keychain on this phone only.")
                }
                if let error { Text(error).foregroundStyle(.red) }
            }
            .navigationTitle("Pair device")
            .toolbar {
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
                ToolbarItem(placement: .confirmationAction) {
                    Button("Save") { save() }.disabled(code == nil || serial == nil)
                }
            }
            .sheet(isPresented: $scanning) {
                QRScannerSheet { text in
                    keyText = text
                    scanning = false
                }
            }
            .onAppear { ble.startScan() }
            .onDisappear { ble.stopScan() }
        }
    }

    private var bluetoothText: String {
        switch ble.state {
        case .poweredOff: "Bluetooth is off"
        case .unauthorized: "Bluetooth permission denied (Settings › Running Boards)"
        case .unsupported: "Bluetooth LE unavailable (the iOS Simulator has no Bluetooth: use the demo or TCP simulator)"
        default: "Waiting for Bluetooth…"
        }
    }

    private func save() {
        guard let code, let serial else { return }
        let peripheral = selected?.name == serial ? selected?.id : ble.discovered.values.first { $0.name == serial }?.id
        do {
            try model.store.add(PairedDevice(serial: serial, name: serial, link: .ble(peripheralID: peripheral)), key: code.key)
            dismiss()
        } catch {
            self.error = error.localizedDescription
        }
    }
}

struct QRScannerSheet: View {
    let onCode: (String) -> Void
    @Environment(\.dismiss) private var dismiss
    @State private var denied = false

    var body: some View {
        NavigationStack {
            Group {
                if denied {
                    ContentUnavailableView("Camera unavailable", systemImage: "camera.fill",
                                           description: Text("Allow camera access in Settings, or type the key."))
                } else if AVCaptureDevice.default(for: .video) == nil {
                    ContentUnavailableView("No camera", systemImage: "camera.fill",
                                           description: Text("This device has no camera (e.g. the iOS Simulator). Type the key instead."))
                } else {
                    QRScannerView(onCode: onCode).ignoresSafeArea()
                }
            }
            .navigationTitle("Scan device key")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar { ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } } }
            .task {
                switch AVCaptureDevice.authorizationStatus(for: .video) {
                case .notDetermined: denied = !(await AVCaptureDevice.requestAccess(for: .video))
                case .denied, .restricted: denied = true
                default: break
                }
            }
        }
    }
}

/// AVFoundation QR reader. Reports the first code that parses as a device key.
struct QRScannerView: UIViewControllerRepresentable {
    let onCode: (String) -> Void

    func makeUIViewController(context: Context) -> ScannerController {
        let c = ScannerController()
        c.onCode = onCode
        return c
    }

    func updateUIViewController(_ vc: ScannerController, context: Context) {}

    final class ScannerController: UIViewController, AVCaptureMetadataOutputObjectsDelegate {
        var onCode: ((String) -> Void)?
        private let session = AVCaptureSession()
        private var preview: AVCaptureVideoPreviewLayer?
        private var done = false

        override func viewDidLoad() {
            super.viewDidLoad()
            view.backgroundColor = .black
            guard let cam = AVCaptureDevice.default(for: .video), let input = try? AVCaptureDeviceInput(device: cam),
                  session.canAddInput(input) else { return }
            session.addInput(input)
            let out = AVCaptureMetadataOutput()
            guard session.canAddOutput(out) else { return }
            session.addOutput(out)
            out.setMetadataObjectsDelegate(self, queue: .main)
            out.metadataObjectTypes = [.qr]
            let layer = AVCaptureVideoPreviewLayer(session: session)
            layer.videoGravity = .resizeAspectFill
            view.layer.addSublayer(layer)
            preview = layer
        }

        override func viewDidLayoutSubviews() {
            super.viewDidLayoutSubviews()
            preview?.frame = view.bounds
        }

        override func viewWillAppear(_ animated: Bool) {
            super.viewWillAppear(animated)
            nonisolated(unsafe) let s = session
            DispatchQueue.global(qos: .userInitiated).async { s.startRunning() }
        }

        override func viewWillDisappear(_ animated: Bool) {
            super.viewWillDisappear(animated)
            nonisolated(unsafe) let s = session
            DispatchQueue.global(qos: .userInitiated).async { s.stopRunning() }
        }

        nonisolated func metadataOutput(_ output: AVCaptureMetadataOutput, didOutput objects: [AVMetadataObject],
                                        from connection: AVCaptureConnection) {
            let strings = objects.compactMap { ($0 as? AVMetadataMachineReadableCodeObject)?.stringValue }
            MainActor.assumeIsolated {
                guard !done, let s = strings.first(where: { PairingCode($0) != nil }) else { return }
                done = true
                UINotificationFeedbackGenerator().notificationOccurred(.success)
                onCode?(s)
            }
        }
    }
}
