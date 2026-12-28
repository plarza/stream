import AppKit
import AzaUI
import SwiftUI

@main
struct StreamMacApp: App {
    @NSApplicationDelegateAdaptor(AppDelegate.self) private var delegate
    @State private var model = AppModel.shared
    @Environment(\.openWindow) private var openWindow

    var body: some Scene {
        Window("Stream", id: "main") {
            StageScreen().ignoresSafeArea()
                .frame(minWidth: 900, minHeight: 600)
                .sheet(isPresented: $model.soundCloudAsks) { SoundCloudWeb { model.soundCloudAsks = false; model.signInToSoundCloud(token: $0) }.frame(width: 480, height: 640) }
                .azaUI(Life.app, accent: Life.accent, asksAtLaunch: false)
                .preferredColorScheme(.dark)
                .onContinueUserActivity("network.aza.stream.playing") { model.continueActivity($0) }
                .onOpenURL { model.handle(url: $0) }
                .onAppear { if !AppModel.isTesting { NSApp.setActivationPolicy(.regular) } }
                // Closing the window keeps music playing from the menu bar.
                .onDisappear { NSApp.setActivationPolicy(.accessory) }
        }
        .windowStyle(.hiddenTitleBar)
        .defaultSize(width: 1280, height: 800)
        .defaultLaunchBehavior(.presented)
        .commands {
            CommandGroup(replacing: .appSettings) { Button("Settings…") { Stage.shared.tell { ui_settings("") } }.keyboardShortcut(",", modifiers: .command) }
            CommandGroup(replacing: .newItem) { Button("New Playlist") { Stage.shared.tell { ui_new_playlist(false) } }.keyboardShortcut("n", modifiers: .command) }
            CommandGroup(after: .textEditing) {
                Button("Search") { Stage.shared.search() }.keyboardShortcut("f", modifiers: .command)
                Button("Go to…") { Stage.shared.search() }.keyboardShortcut("k", modifiers: .command)
            }
            CommandGroup(after: .newItem) {
                Button("Import Playlist…") { Stage.shared.tell { ui_new_playlist(true) } }.keyboardShortcut("i", modifiers: .command)
                Button("Refresh Library") { Stage.shared.tell { ui_refresh() } }.keyboardShortcut("r", modifiers: .command)
            }
            CommandGroup(after: .toolbar) {
                Button("Back") { Stage.shared.tell { _ = ui_back() } }.keyboardShortcut("[", modifiers: .command)
                Divider()
                Button("Zoom In") { Stage.shared.zoom(1) }.keyboardShortcut("+", modifiers: .command)
                Button("Zoom Out") { Stage.shared.zoom(-1) }.keyboardShortcut("-", modifiers: .command)
                Button("Actual Size") { Stage.shared.zoom(0) }.keyboardShortcut("0", modifiers: .command)
                Divider()
            }
            CommandMenu("Playback") {
                Button(model.player.isPlaying ? "Pause" : "Play") { model.toggle() }
                Button("Next") { model.next() }.keyboardShortcut(.rightArrow, modifiers: .command)
                Button("Previous") { model.previous() }.keyboardShortcut(.leftArrow, modifiers: .command)
                Button("Louder") { model.louder(0.0625) }.keyboardShortcut(.upArrow, modifiers: .command)
                Button("Quieter") { model.louder(-0.0625) }.keyboardShortcut(.downArrow, modifiers: .command)
                Divider()
                Button("Now Playing") { Stage.shared.tell { ui_player(0) } }.keyboardShortcut("p", modifiers: [.command, .shift])
                Button("Lyrics") { Stage.shared.tell { ui_beside(1) } }.keyboardShortcut("l", modifiers: .command)
                Button("Queue") { Stage.shared.tell { ui_beside(2) } }.keyboardShortcut("u", modifiers: .command)
            }
        }

        MenuBarExtra(isInserted: .constant(!AppModel.isTesting)) { MenuBarCard() } label: { MenuBarLabel() }
            .menuBarExtraStyle(.window)
    }
}

/// The menu bar's icon is there from launch, so it also makes sure that a window is: sometimes the system opens none.
private struct MenuBarLabel: View {
    @Environment(\.openWindow) private var openWindow

    var body: some View {
        Image(systemName: "music.note").task {
            try? await Task.sleep(for: .milliseconds(512))
            guard !NSApp.windows.contains(where: { $0.isVisible && $0.identifier?.rawValue.hasPrefix("main") == true }) else { return }
            openWindow(id: "main")
            NSApp.activate()
        }
    }
}

/// What plays, its place and its buttons, from the menu bar.
private struct MenuBarCard: View {
    @Environment(\.openWindow) private var openWindow
    @State private var cover: CGImage?
    @State private var dragging: Double?
    private let model = AppModel.shared

    var body: some View {
        let p = model.player
        VStack(alignment: .leading, spacing: 12) {
            HStack(spacing: 12) {
                ZStack {
                    RoundedRectangle(cornerRadius: 6).fill(.quaternary)
                    if let cover { Image(decorative: cover, scale: 2).resizable().scaledToFill() } else { Image(systemName: "music.note").foregroundStyle(.secondary) }
                }
                .frame(width: 56, height: 56).clipShape(.rect(cornerRadius: 6))
                VStack(alignment: .leading, spacing: 2) {
                    Text(p.id == 0 ? "Not playing" : p.title).fontWeight(.semibold).lineLimit(1)
                    if p.id != 0 { Text(p.artist).font(.callout).foregroundStyle(.secondary).lineLimit(1) }
                }
            }
            if p.id != 0 {
                TimelineView(.periodic(from: .now, by: p.isPlaying ? 0.5 : 60)) { _ in
                    let at = dragging ?? min(p.seconds, model.position)
                    HStack(spacing: 8) {
                        Text(Self.clock(at)).frame(width: 36, alignment: .trailing)
                        Slider(value: Binding { at } set: { dragging = $0 }, in: 0...max(p.seconds, 1)) { on in
                            if !on, let to = dragging { model.seek(to); dragging = nil }
                        }
                        .controlSize(.mini).labelsHidden()
                        Text("-" + Self.clock(p.seconds - at)).frame(width: 40, alignment: .leading)
                    }
                    .font(.caption.monospacedDigit()).foregroundStyle(.secondary)
                }
            }
            HStack(spacing: 32) {
                Button("Previous", systemImage: "backward.fill") { model.previous() }.disabled(p.id == 0)
                Button(p.isPlaying ? "Pause" : "Play", systemImage: p.isPlaying ? "pause.fill" : "play.fill") { model.toggle() }.font(.title)
                Button("Next", systemImage: "forward.fill") { model.next() }.disabled(p.id == 0)
            }
            .labelStyle(.iconOnly).buttonStyle(.plain).font(.title3).frame(maxWidth: .infinity)
            HStack {
                Button("Open Stream") {
                    NSApp.setActivationPolicy(.regular)
                    openWindow(id: "main")
                    NSApp.activate()
                }
                Spacer()
                Button("Quit") { NSApp.terminate(nil) }
            }
            .buttonStyle(.plain).font(.callout).foregroundStyle(.secondary)
        }
        .padding(16).frame(width: 296)
        .task(id: p.art) { cover = await NowPlayingCenter.cover(p.art) }
    }

    private static func clock(_ s: Double) -> String { let s = Int(max(0, s)); return "\(s / 60):" + String(format: "%02d", s % 60) }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationDidFinishLaunching(_ notification: Notification) {
        MainActor.assumeIsolated {
            NSApp.setActivationPolicy(AppModel.isTesting ? .accessory : .regular)
            let model = AppModel.shared
            // Space plays and pauses anywhere except while typing; ⌘= zooms in as ⌘+ does.
            NSEvent.addLocalMonitorForEvents(matching: .keyDown) { e in
                if e.charactersIgnoringModifiers == "=", e.modifierFlags.intersection([.command, .option, .control, .shift]) == .command {
                    MainActor.assumeIsolated { Stage.shared.zoom(1) }
                    return nil
                }
                let typing = NSApp.keyWindow?.firstResponder is NSText
                guard e.keyCode == 49, e.modifierFlags.intersection([.command, .option, .control, .shift]).isEmpty, !typing else { return e }
                MainActor.assumeIsolated { model.toggle() }
                return nil
            }
        }
    }

    /// Coming back to the Mac picks up what another device played meanwhile.
    func applicationDidBecomeActive(_ notification: Notification) {
        MainActor.assumeIsolated { AppModel.shared.life?.awake() }
    }
}

/// Rescans when files change under the music folders (FSEvents, debounced).
final class FolderWatcher: @unchecked Sendable {
    static let shared = FolderWatcher()
    private var stream: FSEventStreamRef?
    private var pending: DispatchWorkItem?

    func watch(_ folders: [String]) {
        if let s = stream {
            FSEventStreamStop(s)
            FSEventStreamInvalidate(s)
            FSEventStreamRelease(s)
            stream = nil
        }
        guard !folders.isEmpty else { return }
        var ctx = FSEventStreamContext(version: 0, info: Unmanaged.passUnretained(self).toOpaque(), retain: nil, release: nil, copyDescription: nil)
        let cb: FSEventStreamCallback = { _, info, _, _, _, _ in
            guard let info else { return }
            Unmanaged<FolderWatcher>.fromOpaque(info).takeUnretainedValue().changed()
        }
        guard let s = FSEventStreamCreate(nil, cb, &ctx, folders as CFArray, FSEventStreamEventId(kFSEventStreamEventIdSinceNow), 2.0,
                                          FSEventStreamCreateFlags(kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagNoDefer)) else { return }
        FSEventStreamSetDispatchQueue(s, .main)
        FSEventStreamStart(s)
        stream = s
    }

    private func changed() {
        pending?.cancel()
        let work = DispatchWorkItem { MainActor.assumeIsolated { AppModel.shared.scan() } }
        pending = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 3, execute: work)
    }
}
