import SwiftUI
import WTProtocol

struct SettingsView: View {
    let session: DeviceSession
    @State private var draft: ConfigBlob?
    @State private var saving = false
    @State private var confirmDefaults = false
    @State private var savedNote: String?

    var body: some View {
        Group {
            if !session.isApp {
                ContentUnavailableView("Settings need the app firmware", systemImage: "slider.horizontal.3",
                                       description: Text("Connect to the controller running its app image."))
            } else if let draft = Binding($draft) {
                form(draft)
            } else {
                ProgressView("Reading config…")
            }
        }
        .navigationTitle("Settings")
        .navigationBarTitleDisplayMode(.inline)
        .task(id: session.connection) {
            guard session.isApp, draft == nil else { return }
            await session.loadConfig()
            draft = session.config
        }
    }

    private func form(_ c: Binding<ConfigBlob>) -> some View {
        let errors = c.wrappedValue.validate()
        let warnings = c.wrappedValue.warnings()
        let dirty = c.wrappedValue != session.config
        return Form {
            if !errors.isEmpty || !warnings.isEmpty {
                Section("Validation") {
                    ForEach(errors, id: \.description) { Label($0.description, systemImage: "xmark.octagon.fill").foregroundStyle(.red) }
                    ForEach(warnings, id: \.description) { Label($0.description, systemImage: "exclamationmark.triangle.fill").foregroundStyle(.orange) }
                }
            }
            Section {
                NumberRow("Dwell before auto-retract", value: c.dwellMs, unit: "ms")
                NumberRow("Max run time", value: c.maxRunMs, unit: "ms", note: "hard max 3500")
                NumberRow("Over-current threshold", value: c.ocCounts, unit: "counts")
                NumberRow("Over-current hold", value: c.ocHoldMs, unit: "ms")
                NumberRow("Over-current blanking", value: c.ocBlankMs, unit: "ms")
                NumberRow("Relay dead time", value: c.deadMs, unit: "ms")
                NumberRow("Weld detect threshold", value: c.weldCounts, unit: "counts")
                NumberRow("Minimum supply", value: c.minSupplyDv, unit: "dV")
                NumberRow("Retract delay", value: c.retractDelayMs, unit: "ms")
                NumberRow8("Max deploys per minute", value: c.maxDeploysPerMin, unit: "")
            } header: { Text("Motor") }
            Section {
                Picker("Bit rate", selection: c.bitrateIdx) {
                    ForEach(Bitrate.allCases) { Text($0.name).tag($0.rawValue) }
                }
                NumberRow("CAN silent after", value: c.silentMs, unit: "ms")
                NumberRow("Retract if silent & open", value: c.silentOpenRetractS, unit: "s", note: "0 = never, else 300–7200")
                Toggle("Disable sleep", isOn: c.sleepDisabled)
                Toggle(isOn: c.benchSleep) {
                    VStack(alignment: .leading) {
                        Text("Sleep without 12 V")
                        Text("Bench test only").font(.caption2).foregroundStyle(.secondary)
                    }
                }
            } header: { Text("CAN & power") }
            Section {
                ForEach(c.rules.indices, id: \.self) { i in
                    NavigationLink {
                        RuleEditor(rule: c.rules[i], index: i)
                    } label: {
                        RuleRow(rule: c.wrappedValue.rules[i], index: i)
                    }
                }
                .onDelete { c.wrappedValue.rules.remove(atOffsets: $0) }
                .onMove { c.wrappedValue.rules.move(fromOffsets: $0, toOffset: $1) }
                if c.wrappedValue.rules.count < ConfigBlob.maxRules {
                    Button { c.wrappedValue.rules.append(DoorRule(canID: 0x245, byte: 2, mask: 0, valueOpen: 0, valueClosed: 0, side: .none)) } label: {
                        Label("Add rule", systemImage: "plus")
                    }
                }
            } header: { Text("Door rules (\(c.wrappedValue.rules.count)/12)") } footer: {
                Text("Rules 1–4 are the doors FL, FR, RL, RR shown on the Home screen.")
            }
            Section("Speed rule") {
                NavigationLink { SpeedRuleEditor(rule: c.speed) } label: {
                    let s = c.wrappedValue.speed
                    LabeledContent(s.enabled ? "Enabled" : "Disabled",
                                   value: String(format: "0x%03X byte %d · deploy ≤ %.1f km/h", s.canID, s.byte, Double(s.deployMaxKphX100) / 100))
                }
            }
            Section {
                Button(saving ? "Saving…" : "Validate & save to device") {
                    Task {
                        saving = true
                        if await session.saveConfig(c.wrappedValue) { draft = session.config; savedNote = "Saved" }
                        saving = false
                    }
                }
                .disabled(!errors.isEmpty || !dirty || saving)
                Button("Revert changes") { draft = session.config }.disabled(!dirty)
                Button("Restore factory defaults", role: .destructive) { confirmDefaults = true }
            } footer: {
                if let savedNote, !dirty { Text(savedNote) }
            }
        }
        .confirmationDialog("Restore factory defaults?", isPresented: $confirmDefaults, titleVisibility: .visible) {
            Button("Restore defaults", role: .destructive) {
                Task { await session.factoryDefaults(); draft = session.config }
            }
        }
        .toolbar { EditButton() }
    }
}

struct RuleRow: View {
    let rule: DoorRule
    let index: Int
    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            HStack {
                Text(index < 4 ? Door(rawValue: index)!.shortName : "Rule \(index + 1)").font(.headline)
                if !rule.enabled { Text("off").font(.caption).padding(.horizontal, 6).background(Capsule().fill(.gray.opacity(0.2))) }
                Spacer()
                Text(rule.side.name).foregroundStyle(.secondary)
            }
            Text(String(format: "0x%03X  byte %d  mask 0x%02X  open 0x%02X  closed 0x%02X", rule.canID, rule.byte, rule.mask, rule.valueOpen, rule.valueClosed))
                .font(.caption.monospaced()).foregroundStyle(.secondary)
        }
    }
}

struct RuleEditor: View {
    @Binding var rule: DoorRule
    let index: Int

    var body: some View {
        Form {
            Section("Signal") {
                HexRow("CAN id", value: $rule.canID, digits: 3)
                Stepper("Byte \(rule.byte)", value: $rule.byte, in: 0...7)
                HexRow8("Mask", value: $rule.mask)
                HexRow8("Open value", value: $rule.valueOpen)
                HexRow8("Closed value", value: $rule.valueClosed)
                Picker("Board side", selection: Binding(get: { rule.side }, set: { rule.side = $0 })) {
                    ForEach(BoardSide.allCases) { Text($0.name).tag($0) }
                }
                Toggle("Enabled", isOn: $rule.enabled)
            }
            Section("Integrity") {
                Picker("Checksum", selection: $rule.checksum) {
                    Text("None").tag(UInt8(0))
                    Text("Rivian CRC-8 (byte 0)").tag(UInt8(1))
                }
                Stepper("Counter byte \(rule.counterByte)", value: $rule.counterByte, in: 0...7)
                HexRow8("Counter mask", value: $rule.counterMask)
                Stepper("Debounce \(rule.debounce) frames", value: $rule.debounce, in: 0...50)
                NumberRow("Timeout", value: $rule.timeoutMs, unit: "ms")
            }
            Section("Preview") {
                Text(preview).font(.caption.monospaced())
            }
        }
        .navigationTitle(index < 4 ? "Door \(Door(rawValue: index)!.shortName)" : "Rule \(index + 1)")
    }

    private var preview: String {
        String(format: "door = (data[%d] & 0x%02X)\nopen if == 0x%02X, closed if == 0x%02X, else invalid", rule.byte, rule.mask, rule.valueOpen, rule.valueClosed)
    }
}

struct SpeedRuleEditor: View {
    @Binding var rule: SpeedRule
    var body: some View {
        Form {
            Toggle("Enabled", isOn: $rule.enabled)
            HexRow("CAN id", value: $rule.canID, digits: 3)
            Stepper("Byte \(rule.byte)", value: $rule.byte, in: 0...7)
            Picker("Length", selection: $rule.length) { Text("1 byte").tag(UInt8(1)); Text("2 bytes").tag(UInt8(2)) }
            Toggle("Big-endian", isOn: $rule.bigEndian)
            NumberRow("Scale ×100", value: $rule.scaleX100, unit: "", note: "kph×100 = raw × scale / 100")
            NumberRow("Deploy only below", value: $rule.deployMaxKphX100, unit: "km/h×100")
            NumberRow("Retract above", value: $rule.retractAboveKphX100, unit: "km/h×100")
        }
        .navigationTitle("Speed rule")
    }
}

// MARK: - Field rows

struct NumberRow: View {
    let title: String
    @Binding var value: UInt16
    let unit: String
    var note: String?
    init(_ title: String, value: Binding<UInt16>, unit: String, note: String? = nil) {
        self.title = title; self._value = value; self.unit = unit; self.note = note
    }
    var body: some View {
        LabeledContent {
            HStack(spacing: 4) {
                TextField("0", value: $value, format: .number.grouping(.never))
                    .keyboardType(.numberPad).multilineTextAlignment(.trailing).frame(maxWidth: 90)
                Text(unit).foregroundStyle(.secondary).frame(minWidth: 30, alignment: .leading)
            }
        } label: {
            VStack(alignment: .leading) {
                Text(title)
                if let note { Text(note).font(.caption2).foregroundStyle(.secondary) }
            }
        }
    }
}

struct NumberRow8: View {
    let title: String
    @Binding var value: UInt8
    let unit: String
    init(_ title: String, value: Binding<UInt8>, unit: String) { self.title = title; self._value = value; self.unit = unit }
    var body: some View {
        LabeledContent(title) {
            TextField("0", value: $value, format: .number)
                .keyboardType(.numberPad).multilineTextAlignment(.trailing).frame(maxWidth: 90)
        }
    }
}

struct HexRow: View {
    let title: String
    @Binding var value: UInt16
    let digits: Int
    @State private var text = ""
    init(_ title: String, value: Binding<UInt16>, digits: Int = 4) { self.title = title; self._value = value; self.digits = digits }
    var body: some View {
        LabeledContent(title) {
            HStack(spacing: 2) {
                Text("0x").foregroundStyle(.secondary)
                TextField("", text: $text)
                    .font(.body.monospaced()).textInputAutocapitalization(.characters).autocorrectionDisabled()
                    .multilineTextAlignment(.trailing).frame(maxWidth: 70)
                    .onChange(of: text) { _, t in if let v = UInt16(t, radix: 16) { value = v } }
            }
        }
        .onAppear { text = String(format: "%0\(digits)X", value) }
    }
}

struct HexRow8: View {
    let title: String
    @Binding var value: UInt8
    @State private var text = ""
    init(_ title: String, value: Binding<UInt8>) { self.title = title; self._value = value }
    var body: some View {
        LabeledContent(title) {
            HStack(spacing: 2) {
                Text("0x").foregroundStyle(.secondary)
                TextField("", text: $text)
                    .font(.body.monospaced()).textInputAutocapitalization(.characters).autocorrectionDisabled()
                    .multilineTextAlignment(.trailing).frame(maxWidth: 50)
                    .onChange(of: text) { _, t in if let v = UInt8(t, radix: 16) { value = v } }
                Text(String(value, radix: 2).leftPad(8)).font(.caption.monospaced()).foregroundStyle(.secondary)
            }
        }
        .onAppear { text = String(format: "%02X", value) }
    }
}

extension String {
    func leftPad(_ n: Int, with c: Character = "0") -> String { count >= n ? self : String(repeating: c, count: n - count) + self }
}
