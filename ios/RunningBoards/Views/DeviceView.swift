import SwiftUI
import WTClient
import WTProtocol

struct DeviceView: View {
    @Environment(AppModel.self) private var model
    let session: DeviceSession
    /// `-startTab N` launch argument selects the initial tab.
    @State private var selection = UserDefaults.standard.integer(forKey: "startTab")

    var body: some View {
        TabView(selection: $selection) {
            tab { HomeView(session: session) }
                .tabItem { Label("Home", systemImage: "car.side") }.tag(0)
            tab { SettingsView(session: session) }
                .tabItem { Label("Settings", systemImage: "slider.horizontal.3") }.tag(1)
            tab { EventLogView(session: session) }
                .tabItem { Label("Log", systemImage: "list.bullet.rectangle") }.tag(2)
            tab { CANToolsView(session: session) }
                .tabItem { Label("CAN", systemImage: "waveform.path.ecg") }.tag(3)
            tab { MoreView(session: session) }
                .tabItem { Label("More", systemImage: "ellipsis.circle") }.tag(4)
        }
        .alert("Error", isPresented: Binding(get: { session.lastError != nil }, set: { if !$0 { session.lastError = nil } })) {
            Button("OK") { session.lastError = nil }
        } message: { Text(session.lastError ?? "") }
        .onAppear {
            if let url = model.pendingFirmwareURL { session.importFirmware(url: url); model.pendingFirmwareURL = nil }
        }
    }

    private func tab<C: View>(@ViewBuilder _ content: () -> C) -> some View {
        NavigationStack {
            VStack(spacing: 0) {
                ConnectionBar(session: session)
                content()
            }
            .toolbar {
                ToolbarItem(placement: .topBarLeading) {
                    Button { model.close() } label: { Label("Devices", systemImage: "chevron.left") }
                }
            }
        }
    }
}

struct MoreView: View {
    let session: DeviceSession
    var body: some View {
        List {
            NavigationLink { FirmwareView(session: session) } label: { Label("Firmware", systemImage: "arrow.down.app") }
            NavigationLink { DiagnosticsView(session: session) } label: { Label("Diagnostics", systemImage: "stethoscope") }
        }
        .navigationTitle("More")
    }
}

/// Thin status strip: link state, and a reconnect button when not ready.
struct ConnectionBar: View {
    let session: DeviceSession

    var body: some View {
        let (text, color, spinning) = describe(session.connection)
        HStack(spacing: 8) {
            if spinning { ProgressView().controlSize(.small) } else { Circle().fill(color).frame(width: 8, height: 8) }
            Text(text).font(.caption)
            Spacer()
            Text(session.hello?.serial ?? session.device.serial).font(.caption.monospaced()).foregroundStyle(.secondary)
            if !session.connection.isReady && !spinning {
                Button("Connect") { session.connect() }.font(.caption.bold())
            }
        }
        .padding(.horizontal).padding(.vertical, 6)
        .background(.bar)
    }

    private func describe(_ s: ConnectionState) -> (String, Color, Bool) {
        switch s {
        case .disconnected: ("Disconnected", .gray, false)
        case .connecting: ("Connecting…", .orange, true)
        case .authenticating: ("Authenticating…", .orange, true)
        case .ready(.app): ("Connected", .green, false)
        case .ready(.bootloader): ("Bootloader (DFU)", .purple, false)
        case .resetting: ("Device restarting…", .orange, true)
        case let .failed(m): ("Failed: \(m)", .red, false)
        }
    }
}
