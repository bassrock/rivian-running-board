import SwiftUI
import WTProtocol

struct CANToolsView: View {
    let session: DeviceSession
    @State private var tab = 0

    var body: some View {
        VStack(spacing: 0) {
            Picker("", selection: $tab) {
                Text("Census").tag(0)
                Text("Watch (\(session.watched.count))").tag(1)
                Text("Snapshot").tag(2)
            }
            .pickerStyle(.segmented)
            .padding()
            switch tab {
            case 0: CensusList(session: session)
            case 1: WatchList(session: session)
            default: SnapshotPanel(session: session)
            }
        }
        .navigationTitle("CAN tools")
        .navigationBarTitleDisplayMode(.inline)
    }
}

func hexBytes(_ b: [UInt8]) -> String { b.map { String(format: "%02X", $0) }.joined(separator: " ") }

struct CensusList: View {
    let session: DeviceSession
    var body: some View {
        List {
            Section {
                ForEach(session.census) { e in
                    let watched = session.watched.contains { $0.id == e.id }
                    Button { session.toggleWatch(e.id) } label: {
                        HStack(alignment: .firstTextBaseline) {
                            Image(systemName: watched ? "eye.fill" : "eye").foregroundStyle(watched ? Color.accentColor : .secondary)
                            Text(String(format: "%03X", e.id)).font(.body.monospaced().bold()).frame(width: 44, alignment: .leading)
                            VStack(alignment: .leading, spacing: 2) {
                                Text(hexBytes(Array(e.data.prefix(Int(e.dlc))))).font(.caption.monospaced())
                                Text("\(e.count) frames · \(e.periodMs == 0 ? "—" : "\(e.periodMs) ms") · dlc \(e.dlc)")
                                    .font(.caption2).foregroundStyle(.secondary)
                            }
                        }
                    }
                    .foregroundStyle(.primary)
                }
            } header: {
                Text("\(session.census.count) IDs seen · tap to watch (max 8)")
            }
        }
        .refreshable { await session.refreshCensus() }
        .task(id: session.connection) { if session.isApp && session.census.isEmpty { await session.refreshCensus() } }
        .overlay {
            if session.census.isEmpty {
                ContentUnavailableView("No census", systemImage: "waveform.path.ecg", description: Text("Pull to read the IDs seen on the bus."))
            }
        }
    }
}

struct WatchList: View {
    let session: DeviceSession
    var body: some View {
        TimelineView(.periodic(from: .now, by: 0.25)) { ctx in
            List {
                if session.watched.isEmpty {
                    Text("Select IDs in the Census tab to watch them live. Changed bytes are highlighted.").foregroundStyle(.secondary)
                }
                ForEach(session.watched) { w in
                    VStack(alignment: .leading, spacing: 6) {
                        HStack {
                            Text(String(format: "0x%03X", w.id)).font(.headline.monospaced())
                            Spacer()
                            Text("\(w.count) updates").font(.caption).foregroundStyle(.secondary)
                            Button { session.toggleWatch(w.id) } label: { Image(systemName: "xmark.circle.fill") }
                                .buttonStyle(.plain).foregroundStyle(.secondary)
                        }
                        HStack(spacing: 4) {
                            ForEach(Array(w.data.enumerated()), id: \.offset) { i, b in
                                let recent = w.changedAt[i].map { ctx.date.timeIntervalSince($0) < 1.5 } ?? false
                                VStack(spacing: 1) {
                                    Text(String(format: "%02X", b)).font(.body.monospaced())
                                        .padding(.horizontal, 4).padding(.vertical, 2)
                                        .background(RoundedRectangle(cornerRadius: 4).fill(recent ? Color.yellow.opacity(0.6) : Color.clear))
                                    Text("\(i)").font(.system(size: 9)).foregroundStyle(.tertiary)
                                }
                            }
                        }
                        if !w.previous.isEmpty {
                            Text("prev " + hexBytes(w.previous)).font(.caption2.monospaced()).foregroundStyle(.secondary)
                        }
                    }
                }
                if session.canDrops > 0 {
                    Text("Device dropped \(session.canDrops) records (rate limited)").font(.caption).foregroundStyle(.orange)
                }
            }
        }
    }
}

struct SnapshotPanel: View {
    let session: DeviceSession
    @State private var trigger = ""
    @State private var pre = 20

    var body: some View {
        List {
            Section {
                LabeledContent("Trigger id (hex, empty = now)") {
                    TextField("now", text: $trigger).font(.body.monospaced()).multilineTextAlignment(.trailing)
                        .textInputAutocapitalization(.characters).autocorrectionDisabled().frame(maxWidth: 80)
                }
                Stepper("Frames before trigger: \(pre)", value: $pre, in: 0...255, step: 5)
                Button("Arm") { session.armSnapshot(trigger: UInt16(trigger, radix: 16), pre: UInt8(pre)) }
                Button("Refresh / read") { session.refreshSnapshot() }
                Button("Clear (back to rolling black box)") { session.clearSnapshot() }
                if let st = session.snapshotState {
                    LabeledContent("State", value: "\(st.state?.name ?? "state \(st.rawState)") · \(st.count) frames")
                    if st.isFrozen || st.state == .freezing {
                        LabeledContent("Reason", value: SnapshotReason.name(st.rawReason))
                    }
                    if st.hasTriggerInfo && (st.isFrozen || st.state == .armed && st.triggerAgeMs > 0) {
                        LabeledContent("Trigger frame", value: "#\(st.triggerIndex)")
                        LabeledContent("Trigger age", value: String(format: "%.1f s ago", Double(st.triggerAgeMs) / 1000))
                    }
                }
            } footer: {
                Text("From boot the controller records every frame in a 256-frame ring and freezes it on an anomaly (CAN-silent move, door rule timeout while deployed, checksum burst, retract right after a wake). Arming a manual capture disables automatic freezes until Clear.")
            }
            if !session.snapshot.isEmpty {
                Section {
                    ForEach(Array(session.snapshot.enumerated()), id: \.offset) { i, f in
                        let isTrigger = isTriggerFrame(i)
                        HStack {
                            Image(systemName: "bolt.fill").font(.caption2).foregroundStyle(isTrigger ? Color.pink : Color.clear)
                            Text("\(f.tMs) ms").font(.caption.monospaced()).frame(width: 70, alignment: .leading)
                            Text(String(format: "%03X", f.id)).font(.caption.monospaced().bold())
                            Text(hexBytes(Array(f.data.prefix(Int(f.dlc))))).font(.caption.monospaced())
                        }
                        .listRowBackground(isTrigger ? Color.pink.opacity(0.12) : nil)
                    }
                } header: {
                    HStack {
                        Text("\(session.snapshot.count) frames")
                        Spacer()
                        ShareLink(item: csv, preview: SharePreview("can-snapshot.csv")) { Image(systemName: "square.and.arrow.up") }
                    }
                }
            }
        }
    }

    /// The first frame at or after the trigger (only meaningful for a frozen capture).
    private func isTriggerFrame(_ i: Int) -> Bool {
        guard let st = session.snapshotState, st.isFrozen, st.hasTriggerInfo else { return false }
        return i == Int(st.triggerIndex)
    }

    private var csv: String {
        "t_ms,id,dlc,data,trigger\n" + session.snapshot.enumerated().map { i, f in
            "\(f.tMs),\(String(format: "0x%03X", f.id)),\(f.dlc),\(hexBytes(Array(f.data.prefix(Int(f.dlc))))),\(isTriggerFrame(i) ? 1 : 0)"
        }.joined(separator: "\n")
    }
}
