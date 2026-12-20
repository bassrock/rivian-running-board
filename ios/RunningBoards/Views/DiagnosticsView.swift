import SwiftUI
import WTProtocol

struct DiagnosticsView: View {
    let session: DeviceSession

    var body: some View {
        List {
            if let h = session.busHealth {
                Section("CAN bus") {
                    LabeledContent("Bit rate", value: Bitrate(rawValue: h.bitrateIdx)?.name ?? "idx \(h.bitrateIdx)")
                    LabeledContent("Frames/s", value: "\(h.fps)")
                    LabeledContent("Last frame", value: h.lastAgeMs == 65535 ? "> 65 s ago" : "\(h.lastAgeMs) ms ago")
                    LabeledContent("Frames total", value: "\(h.frames)")
                    LabeledContent("FIFO overruns", value: "\(h.overruns)")
                    LabeledContent("REC / TEC", value: "\(h.rec) / \(h.tec)")
                    LabeledContent("Last error code", value: lecName(h.lec))
                }
                if let d = h.diagnostics {
                    Section {
                        LabeledContent("Wakes", value: "\(d.wakes)")
                        LabeledContent("Sleeps", value: "\(d.sleeps)")
                        LabeledContent("Bus-silent episodes", value: "\(d.silentEpisodes)")
                        LabeledContent("Longest silence", value: formatDuration(ms: d.longestSilentMs))
                    } header: { Text("Sleep & bus loss (since boot)") }
                }
                Section("Rules") {
                    ForEach(Array(h.rules.enumerated()), id: \.offset) { i, r in
                        VStack(alignment: .leading, spacing: 2) {
                            HStack {
                                Text(i < 4 ? Door(rawValue: i)!.shortName : "Rule \(i + 1)").font(.headline)
                                Spacer()
                                Text(String(format: "value 0x%02X", r.value)).font(.caption.monospaced())
                            }
                            Text("age \(r.ageMs == 65535 ? "∞" : "\(r.ageMs) ms") · checksum fails \(r.checksumFailures) · counter fails \(r.counterFailures)")
                                .font(.caption).foregroundStyle(r.ageMs > 500 ? .orange : .secondary)
                            if let stale = h.diagnostics?.staleEpisodes, i < stale.count {
                                Text("stale episodes \(stale[i] == 255 ? "≥ 255" : "\(stale[i])")")
                                    .font(.caption).foregroundStyle(stale[i] > 0 ? .orange : .secondary)
                            }
                        }
                    }
                }
            } else if session.isApp {
                Section { ProgressView("Reading bus health…") }
            }
            if let s = session.status {
                Section("Motors") {
                    LabeledContent("Current L / R", value: "\(s.currentL) / \(s.currentR)")
                    LabeledContent("Peak L / R", value: "\(s.peakL) / \(s.peakR)")
                    LabeledContent("Runs L / R", value: "\(s.runsL) / \(s.runsR)")
                    LabeledContent("Timeouts L / R", value: "\(s.timeoutsL) / \(s.timeoutsR)")
                    LabeledContent("ADC chain restarts", value: s.adcRestarts == 255 ? "≥ 255" : "\(s.adcRestarts)")
                }
                Section("Status flags") {
                    flag("CAN alive", s.flags.contains(.canAlive))
                    flag("Inhibit (PB0 low)", s.flags.contains(.inhibit))
                    flag("PB14", s.flags.contains(.pb14))
                    flag("Safe mode", s.flags.contains(.safeMode))
                    flag("Image unconfirmed", s.flags.contains(.imageUnconfirmed))
                    flag("Speed valid", s.flags.contains(.speedValid))
                    flag("Session authenticated", s.flags.contains(.sessionAuth))
                    flag("No 12 V", s.flags.contains(.no12V))
                }
            }
            Section("Link") {
                LabeledContent("Transport", value: session.transportName)
                LabeledContent("Dropped frames (CRC/COBS)", value: "\(session.linkStats.dropped)")
                LabeledContent("Rejected tags", value: "\(session.linkStats.rejected)")
                if let at = session.statusAt { LabeledContent("Last status", value: at.formatted(date: .omitted, time: .standard)) }
            }
        }
        .navigationTitle("Diagnostics")
        .refreshable { await session.refreshBusHealth() }
        .task(id: session.connection) {
            while !Task.isCancelled && session.isApp {
                await session.refreshBusHealth()
                try? await Task.sleep(for: .seconds(2))
            }
        }
    }

    private func flag(_ name: String, _ on: Bool) -> some View {
        LabeledContent(name) { Image(systemName: on ? "checkmark.circle.fill" : "circle").foregroundStyle(on ? .green : .secondary) }
    }

    private func formatDuration(ms: UInt32) -> String {
        if ms < 10_000 { return "\(ms) ms" }
        let s = ms / 1000
        if s < 120 { return "\(s) s" }
        if s < 7200 { return "\(s / 60) min \(s % 60) s" }
        return "\(s / 3600) h \(s % 3600 / 60) min"
    }

    private func lecName(_ l: UInt8) -> String {
        ["None", "Stuff", "Form", "Ack", "Bit recessive", "Bit dominant", "CRC", "Software"][Int(min(l, 7))]
    }
}
