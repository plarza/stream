import AzaUI
import SwiftUI

@main
struct StreamApp: App {
    @State private var model = AppModel.shared
    @Environment(\.scenePhase) private var phase

    var body: some Scene {
        WindowGroup {
            StageScreen().ignoresSafeArea()
                .sheet(isPresented: $model.soundCloudAsks) { SoundCloudWeb { model.soundCloudAsks = false; model.signInToSoundCloud(token: $0) } }
                .alert("Your library can’t be opened", isPresented: Binding { model.cannotOpen != nil } set: { _ in }) { Button("Try Again") { model.tryAgain() } } message: { Text(model.cannotOpen ?? "") }
                .azaUI(Life.app, accent: Life.accent, asksAtLaunch: false)
                .preferredColorScheme(.dark)
                .onContinueUserActivity("network.aza.stream.playing") { model.continueActivity($0) }
                .onOpenURL { model.handle(url: $0) }
                .onChange(of: phase) { _, p in
                    if p == .active { model.life?.awake() }
                    if p == .background { model.life?.left() }
                }
        }
    }
}
