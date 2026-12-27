import StreamBindings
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
            CommandGroup(replacing: .appSettings) { Button("Settings…") { model.showSettings = true }.keyboardShortcut(",", modifiers: .command) }
            CommandGroup(replacing: .newItem) { Button("New Playlist") { model.newPlaylist = NewPlaylistRequest() }.keyboardShortcut("n", modifiers: .command) }
            CommandGroup(after: .textEditing) { Button("Search") { model.searchRequest = "" }.keyboardShortcut("f", modifiers: .command) }
            CommandMenu("Playback") {
                Button(model.player.status == .playing ? "Pause" : "Play") { model.toggle() }
                Button("Next") { model.next() }.keyboardShortcut(.rightArrow, modifiers: .command)
                Button("Previous") { model.previous() }.keyboardShortcut(.leftArrow, modifiers: .command)
                Divider()
                Button("Now Playing") { show(.artwork) }.keyboardShortcut("p", modifiers: [.command, .shift])
                Button("Lyrics") { show(.lyrics) }.keyboardShortcut("l", modifiers: .command)
                Button("Queue") { show(.queue) }.keyboardShortcut("u", modifiers: .command)
            }
        }

        MenuBarExtra("Stream", systemImage: "music.note", isInserted: .constant(!AppModel.isTesting)) {
            if let t = model.player.track { Text(t.title); Text(t.artist); Divider() }
            Button(model.player.status == .playing ? "Pause" : "Play") { model.toggle() }
            Button("Next") { model.next() }
            Button("Previous") { model.previous() }
            Divider()
            Button("Open Stream") { openWindow(id: "main"); NSApp.activate() }
            Button("Quit") { NSApp.terminate(nil) }
        }
    }

    private func show(_ mode: AppModel.NowPlayingMode) { model.nowPlayingMode = mode; model.showNowPlaying = true }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationDidFinishLaunching(_ notification: Notification) {
        MainActor.assumeIsolated {
            NSApp.setActivationPolicy(AppModel.isTesting ? .accessory : .regular)
            let model = AppModel.shared
            // Space plays and pauses anywhere except while typing.
            NSEvent.addLocalMonitorForEvents(matching: .keyDown) { e in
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
        let work = DispatchWorkItem { MainActor.assumeIsolated { AppModel.shared.ask { await $0.scan() } } }
        pending = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 3, execute: work)
    }
}
