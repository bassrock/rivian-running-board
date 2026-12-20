import SwiftUI

@main
struct RunningBoardsApp: App {
    @State private var model = AppModel()

    var body: some Scene {
        WindowGroup {
            RootView()
                .environment(model)
                .onOpenURL { model.handleOpenURL($0) }
        }
    }
}

struct RootView: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        @Bindable var model = model
        Group {
            if let session = model.session {
                DeviceView(session: session)
            } else {
                DeviceListView()
            }
        }
        .task {
            // `-demo YES` launch argument: open the in-app demo controller (UI testing / screenshots).
            if UserDefaults.standard.bool(forKey: "demo") {
                model.addDemoDevice()
                if let d = model.store.devices.first(where: { $0.link == .demo }) { model.open(d) }
            }
        }
        .alert("Running Boards", isPresented: Binding(get: { model.message != nil }, set: { if !$0 { model.message = nil } })) {
            Button("OK") { model.message = nil }
        } message: {
            Text(model.message ?? "")
        }
    }
}
