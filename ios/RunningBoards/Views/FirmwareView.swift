import SwiftUI
import UniformTypeIdentifiers
import WTClient
import WTProtocol

struct FirmwareView: View {
    let session: DeviceSession
    @State private var importing = false
    @State private var confirmInstall = false
    @State private var confirmReboot = false

    var body: some View {
        List {
            if let fw = session.fwInfo {
                Section("Running") {
                    LabeledContent("Image", value: fw.runningSlot.map { "Slot \($0) · v\(fw[$0].version)" } ?? "Bootloader")
                    LabeledContent("Bootloader", value: "v\(fw.bootVersion)")
                    LabeledContent("Last reset", value: fw.reset?.name ?? "code \(fw.resetReason)")
                    LabeledContent("App boots", value: "\(fw.bootCount)")
                    if let h = session.hello {
                        LabeledContent("Protocol", value: "\(h.protoMajor).\(h.protoMinor)")
                        LabeledContent("Git", value: String(format: "%08x", h.git))
                    }
                }
                SlotSection(slot: .a, info: fw.slotA, running: fw.runningSlot == .a)
                SlotSection(slot: .b, info: fw.slotB, running: fw.runningSlot == .b)
                if let r = fw.runningSlot, !fw[r].confirmed {
                    Section {
                        Button("Confirm running image") { session.confirmImage() }
                    } footer: {
                        Text("An unconfirmed image reboots after 5 minutes; after 3 tries the previous slot runs again.")
                    }
                }
            } else {
                Section { ProgressView("Reading FW_INFO…") }
            }

            Section {
                Button { importing = true } label: { Label("Import release (.zip or .bin)", systemImage: "doc.badge.plus") }
                if let b = session.bundle {
                    LabeledContent("File", value: session.bundleName ?? "")
                    LabeledContent("Version", value: "v\(b.version)")
                    LabeledContent("Images", value: b.images.keys.sorted { $0.rawValue < $1.rawValue }
                        .map { "\($0): \(b.images[$0]!.size) B" }.joined(separator: ", "))
                    Button { confirmInstall = true } label: { Label("Install", systemImage: "arrow.down.circle.fill") }
                        .disabled(session.otaRunning || !session.connection.isReady)
                }
            } header: { Text("Update") } footer: {
                Text("A release .zip holds images for both slots; the device picks the target slot. A single .bin works only if it was built for that slot. The image tag is computed here with the device key.")
            }

            otaSection

            Section {
                Button("Refresh") { session.refreshFwInfo() }
                Button("Reboot controller", role: .destructive) { confirmReboot = true }.disabled(session.otaRunning)
            }
        }
        .navigationTitle("Firmware")
        .fileImporter(isPresented: $importing, allowedContentTypes: [.zip, .data]) { result in
            if case let .success(url) = result { session.importFirmware(url: url) }
        }
        .confirmationDialog("Install firmware v\(session.bundle?.version.description ?? "")?", isPresented: $confirmInstall, titleVisibility: .visible) {
            Button("Install") { session.startOTA() }
        } message: {
            Text("Relays are switched off during the update. Keep the phone near the truck; an interrupted update resumes where it stopped.")
        }
        .confirmationDialog("Reboot the controller?", isPresented: $confirmReboot, titleVisibility: .visible) {
            Button("Reboot", role: .destructive) { session.reboot() }
        }
        .task(id: session.connection) { if session.connection.isReady { session.refreshFwInfo() } }
    }

    @ViewBuilder private var otaSection: some View {
        switch session.ota {
        case .idle:
            EmptyView()
        case let .running(p):
            Section("Progress") {
                ProgressRow(progress: p)
                Button("Cancel", role: .destructive) { session.cancelOTA() }
            }
        case let .failed(msg, p):
            Section("Update stopped") {
                if let p { ProgressRow(progress: p) }
                Label(msg, systemImage: "xmark.octagon.fill").foregroundStyle(.red)
                Button("Resume") { session.startOTA() }.disabled(session.bundle == nil)
            }
        case let .done(msg):
            Section("Update complete") {
                Label(msg, systemImage: "checkmark.seal.fill").foregroundStyle(.green)
            }
        }
    }
}

struct ProgressRow: View {
    let progress: OTAProgress
    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            HStack {
                Text(progress.phase.rawValue).font(.headline)
                Spacer()
                if let t = progress.targetSlot { Text("→ slot \(t.description)").foregroundStyle(.secondary) }
            }
            if progress.pagesTotal > 0 {
                ProgressView(value: progress.fraction)
                Text("\(progress.pagesDone)/\(progress.pagesTotal) pages" + (progress.pagesSkipped > 0 ? " (\(progress.pagesSkipped) already on device)" : ""))
                    .font(.caption).foregroundStyle(.secondary)
            } else {
                ProgressView()
            }
            if !progress.message.isEmpty { Text(progress.message).font(.caption).foregroundStyle(.secondary) }
        }
    }
}

struct SlotSection: View {
    let slot: Slot
    let info: SlotInfo
    let running: Bool
    var body: some View {
        Section {
            if info.valid {
                LabeledContent("Version", value: "v\(info.version)")
                LabeledContent("Git", value: String(format: "%08x", info.git))
                LabeledContent("Size", value: "\(info.size) B")
                LabeledContent("Install seq", value: "\(info.seq)")
                LabeledContent("State", value: info.bad ? "Marked bad" : info.confirmed ? "Confirmed" : "Unconfirmed, \(info.triesLeft) tries left")
            } else {
                Text("Empty / invalid").foregroundStyle(.secondary)
            }
        } header: {
            HStack { Text("Slot \(slot.description)"); if running { Text("running").foregroundStyle(.green) } }
        }
    }
}
