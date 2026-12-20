import SwiftUI
import WTProtocol

struct EventLogView: View {
    let session: DeviceSession

    var body: some View {
        List {
            if session.log.isEmpty {
                ContentUnavailableView("No events loaded", systemImage: "list.bullet.rectangle",
                                       description: Text("Pull to read the controller's event log."))
            }
            ForEach(session.log) { r in
                HStack(alignment: .top, spacing: 10) {
                    Image(systemName: icon(r.type)).foregroundStyle(color(r.type)).frame(width: 22)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(r.summary).font(.subheadline)
                        Text("#\(r.seq) · \(formatUptime(r.timeS)) after boot").font(.caption).foregroundStyle(.secondary)
                    }
                }
            }
        }
        .refreshable { await session.refreshLog() }
        .task(id: session.connection) { if session.isApp { await session.refreshLog() } }
        .navigationTitle("Event log")
        .navigationBarTitleDisplayMode(.inline)
        .toolbar {
            ShareLink(item: csv, preview: SharePreview("event-log.csv")) { Image(systemName: "square.and.arrow.up") }
                .disabled(session.log.isEmpty)
        }
    }

    private var csv: String {
        "seq,time_s,type,side,a,b,summary\n" + session.log.reversed().map {
            "\($0.seq),\($0.timeS),\($0.rawType),\($0.side),\($0.a),\($0.b),\"\($0.summary)\""
        }.joined(separator: "\n")
    }

    private func icon(_ t: EventType?) -> String {
        switch t {
        case .boot: "power"
        case .door: "door.left.hand.open"
        case .moveStart: "play.fill"
        case .moveEnd: "stop.fill"
        case .fault: "exclamationmark.triangle.fill"
        case .canSilent: "waveform.path.badge.minus"
        case .mode: "dial.medium"
        case .cfg: "slider.horizontal.3"
        case .ota: "arrow.down.app"
        case nil: "questionmark"
        }
    }

    private func color(_ t: EventType?) -> Color {
        switch t {
        case .fault: .red
        case .canSilent: .orange
        case .moveStart, .moveEnd: .blue
        case .ota, .boot: .purple
        default: .secondary
        }
    }
}
