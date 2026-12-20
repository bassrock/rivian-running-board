import SwiftUI
import WTClient
import WTProtocol

struct HomeView: View {
    let session: DeviceSession

    var body: some View {
        ScrollView {
            VStack(spacing: 16) {
                if session.isBootloader {
                    Banner(text: "The controller is in bootloader (DFU) mode. Open More › Firmware to finish or restart the update.",
                           color: .purple, icon: "arrow.down.app")
                }
                if let s = session.status {
                    banners(s)
                    HStack(spacing: 12) {
                        BoardTile(title: "Left", state: s.stateL, fault: s.faultL, end: s.endL, current: s.currentL, peak: s.peakL,
                                  runs: s.runsL, enabled: session.isApp && !session.busy,
                                  deploy: { session.move(.left, .deploy) }, retract: { session.move(.left, .retract) },
                                  stop: { session.stopBoards(.left) })
                        BoardTile(title: "Right", state: s.stateR, fault: s.faultR, end: s.endR, current: s.currentR, peak: s.peakR,
                                  runs: s.runsR, enabled: session.isApp && !session.busy,
                                  deploy: { session.move(.right, .deploy) }, retract: { session.move(.right, .retract) },
                                  stop: { session.stopBoards(.right) })
                    }
                    bothRow
                    DoorsView(doors: s.doors)
                    ModePicker(session: session, mode: s.mode)
                    vitals(s)
                } else if session.isApp {
                    ProgressView("Reading status…").padding(.top, 60)
                } else if !session.isBootloader {
                    ContentUnavailableView("Not connected", systemImage: "antenna.radiowaves.left.and.right.slash",
                                           description: Text("The controller is reachable only while the truck is awake."))
                }
            }
            .padding()
        }
        .refreshable { session.refreshStatus() }
        .navigationTitle(session.device.name)
        .navigationBarTitleDisplayMode(.inline)
    }

    @ViewBuilder private func banners(_ s: DeviceStatus) -> some View {
        if s.hasFault {
            Banner(text: faultText(s), color: .red, icon: "exclamationmark.octagon.fill")
        }
        if s.flags.contains(.imageUnconfirmed) {
            HStack {
                Banner(text: "New firmware is running unconfirmed and will roll back in 5 minutes.", color: .orange, icon: "clock.badge.exclamationmark")
                Button("Confirm") { session.confirmImage() }.buttonStyle(.borderedProminent).tint(.orange)
            }
        }
        if s.flags.contains(.inhibit) {
            Banner(text: "Inhibit input active: moves are blocked.", color: .yellow, icon: "hand.raised.fill")
        }
        if s.flags.contains(.no12V) {
            Banner(text: "No 12 V supply (bench power from the debug header).", color: .gray, icon: "powerplug")
        }
    }

    private func faultText(_ s: DeviceStatus) -> String {
        var parts: [String] = []
        if s.faultL != .none || s.stateL == .fault { parts.append("Left: \(s.faultL.name)") }
        if s.faultR != .none || s.stateR == .fault { parts.append("Right: \(s.faultR.name)") }
        if s.flags.contains(.safeMode) { parts.append("Safe mode (repeated watchdog resets)") }
        return "Fault — " + parts.joined(separator: ", ")
    }

    private var bothRow: some View {
        HStack(spacing: 12) {
            bothButton("Deploy both", "arrow.down.to.line") { session.move(.both, .deploy) }
                .buttonStyle(.bordered)
            bothButton("Stop all", "stop.fill") { session.stopBoards(.both) }
                .buttonStyle(.borderedProminent).tint(.red)
            bothButton("Retract both", "arrow.up.to.line") { session.move(.both, .retract) }
                .buttonStyle(.bordered)
        }
        .disabled(!session.isApp)
    }

    private func bothButton(_ title: String, _ icon: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            VStack(spacing: 4) {
                Image(systemName: icon).font(.title3)
                Text(title).font(.caption.weight(.semibold)).lineLimit(1).minimumScaleFactor(0.7)
            }
            .frame(maxWidth: .infinity, minHeight: 48)
        }
    }

    private func vitals(_ s: DeviceStatus) -> some View {
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 8) {
            GridRow {
                Vital(icon: "waveform.path", label: "CAN", value: s.flags.contains(.canAlive) ? "Alive · \(s.canFps)/s" : "Silent",
                      color: s.flags.contains(.canAlive) ? .green : .red)
                Vital(icon: "bolt.car", label: "Supply", value: String(format: "%.1f V", s.supplyVolts),
                      color: s.supplyDv < 105 && !s.flags.contains(.no12V) ? .orange : .primary)
            }
            GridRow {
                Vital(icon: "thermometer.medium", label: "Temperature", value: "\(s.tempC) °C", color: .primary)
                Vital(icon: "speedometer", label: "Speed",
                      value: s.flags.contains(.speedValid) ? String(format: "%.1f km/h", s.speedKph) : "—", color: .primary)
            }
            GridRow {
                Vital(icon: "timer", label: "Uptime", value: formatUptime(s.uptimeS), color: .primary)
                Vital(icon: "cpu", label: "Firmware", value: "v\(s.fwVersion)", color: .primary)
            }
        }
        .padding()
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(RoundedRectangle(cornerRadius: 14).fill(Color(.secondarySystemBackground)))
    }
}

func formatUptime(_ s: UInt32) -> String {
    let h = s / 3600, m = (s % 3600) / 60, sec = s % 60
    return h > 0 ? String(format: "%dh %02dm", h, m) : String(format: "%dm %02ds", m, sec)
}

struct Banner: View {
    let text: String
    let color: Color
    let icon: String
    var body: some View {
        Label(text, systemImage: icon)
            .font(.subheadline.weight(.semibold))
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(12)
            .background(RoundedRectangle(cornerRadius: 12).fill(color.opacity(0.18)))
            .foregroundStyle(color == .yellow ? Color.primary : color)
    }
}

struct Vital: View {
    let icon: String, label: String, value: String, color: Color
    var body: some View {
        HStack(spacing: 8) {
            Image(systemName: icon).frame(width: 22).foregroundStyle(.secondary)
            VStack(alignment: .leading, spacing: 0) {
                Text(label).font(.caption).foregroundStyle(.secondary)
                Text(value).font(.subheadline.weight(.medium)).foregroundStyle(color)
            }
        }
    }
}

struct BoardTile: View {
    let title: String
    let state: MotorState
    let fault: MotorFault
    let end: EndReason
    let current: UInt16
    let peak: UInt16
    let runs: UInt32
    let enabled: Bool
    let deploy: () -> Void
    let retract: () -> Void
    let stop: () -> Void

    private var color: Color {
        switch state {
        case .deployed: .green
        case .retracted: .blue
        case .deploying, .retracting: .orange
        case .fault: .red
        case .unknown: .gray
        }
    }

    private var icon: String {
        switch state {
        case .deployed: "rectangle.bottomhalf.filled"
        case .retracted: "rectangle.tophalf.filled"
        case .deploying: "arrow.down.circle"
        case .retracting: "arrow.up.circle"
        case .fault: "exclamationmark.triangle.fill"
        case .unknown: "questionmark.circle"
        }
    }

    var body: some View {
        VStack(spacing: 10) {
            Text(title).font(.headline)
            Image(systemName: icon)
                .font(.system(size: 44))
                .foregroundStyle(color)
                .symbolEffect(.pulse, isActive: state == .deploying || state == .retracting)
                .frame(height: 56)
            Text(state.name).font(.title3.bold()).foregroundStyle(color)
            VStack(spacing: 2) {
                if fault != .none { Text("Fault: \(fault.name)").foregroundStyle(.red) }
                Text("Last stop: \(end.name)")
                Text("I \(current) · peak \(peak)")
                Text("\(runs) runs")
            }
            .font(.caption).foregroundStyle(.secondary)
            VStack(spacing: 6) {
                Button(action: deploy) { Label("Deploy", systemImage: "arrow.down").frame(maxWidth: .infinity) }
                    .buttonStyle(.borderedProminent)
                Button(action: retract) { Label("Retract", systemImage: "arrow.up").frame(maxWidth: .infinity) }
                    .buttonStyle(.bordered)
                Button(action: stop) { Label("Stop", systemImage: "stop.fill").frame(maxWidth: .infinity) }
                    .buttonStyle(.bordered).tint(.red)
            }
            .disabled(!enabled)
        }
        .padding()
        .frame(maxWidth: .infinity)
        .background(RoundedRectangle(cornerRadius: 18).fill(color.opacity(0.10)))
        .overlay(RoundedRectangle(cornerRadius: 18).stroke(color.opacity(0.4), lineWidth: 1))
    }
}

/// Top-down truck with four door indicators.
struct DoorsView: View {
    let doors: Doors

    var body: some View {
        VStack(spacing: 8) {
            Text("Doors").font(.headline).frame(maxWidth: .infinity, alignment: .leading)
            HStack(spacing: 24) {
                VStack(spacing: 28) { door(.frontLeft); door(.rearLeft) }
                ZStack {
                    RoundedRectangle(cornerRadius: 22).stroke(Color.secondary, lineWidth: 2).frame(width: 90, height: 170)
                    VStack {
                        Image(systemName: "arrow.up").foregroundStyle(.secondary)
                        Spacer()
                    }
                    .frame(height: 150)
                }
                VStack(spacing: 28) { door(.frontRight); door(.rearRight) }
            }
        }
        .padding()
        .background(RoundedRectangle(cornerRadius: 14).fill(Color(.secondarySystemBackground)))
    }

    private func door(_ d: Door) -> some View {
        let s = doors[d]
        let (color, text) = switch s {
        case .open: (Color.orange, "Open")
        case .closed: (Color.green, "Closed")
        case .invalid: (Color.gray, "—")
        }
        return VStack(spacing: 2) {
            Image(systemName: s == .open ? "door.left.hand.open" : "door.left.hand.closed")
                .font(.title2).foregroundStyle(color)
            Text(d.shortName).font(.caption.bold())
            Text(text).font(.caption2).foregroundStyle(color)
        }
        .frame(width: 64)
    }
}

struct ModePicker: View {
    let session: DeviceSession
    let mode: OperatingMode?
    @State private var confirmDisable = false

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text("Mode").font(.headline)
            Picker("Mode", selection: Binding(get: { mode ?? .auto }, set: { new in
                if new == .disabled { confirmDisable = true } else { session.setMode(new) }
            })) {
                ForEach(OperatingMode.allCases) { Text($0.name).tag($0) }
            }
            .pickerStyle(.segmented)
            .disabled(!session.isApp)
            Text(description(mode)).font(.caption).foregroundStyle(.secondary)
        }
        .padding()
        .background(RoundedRectangle(cornerRadius: 14).fill(Color(.secondarySystemBackground)))
        .confirmationDialog("Disable the running boards?", isPresented: $confirmDisable, titleVisibility: .visible) {
            Button("Disable", role: .destructive) { session.setMode(.disabled) }
        } message: { Text("Boards will not move, not even from this app, until another mode is chosen.") }
    }

    private func description(_ m: OperatingMode?) -> String {
        switch m {
        case .auto: "Boards follow the doors (CAN)."
        case .manual: "Boards move only on command."
        case .observe: "Doors are decoded and logged; boards do not move automatically."
        case .disabled: "All motion is blocked."
        case nil: "Unknown mode"
        }
    }
}
