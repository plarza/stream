import AppKit
import AzaUI
import SwiftUI

/// The Mac's window, menus and menu bar card. All plain AppKit, so that the window is there, whole, a tenth of a second after the app is opened.
@main @MainActor
final class MacApp: NSObject, NSApplicationDelegate, NSWindowDelegate, NSMenuDelegate, NSMenuItemValidation, NSPopoverDelegate {
    static let shared = MacApp()
    static func main() {
        // The library and the GPU open while the system says hello to its window server, which takes longer than both.
        _ = AppModel.shared
        let app = NSApplication.shared
        az_tell("application")
        app.delegate = shared
        app.setActivationPolicy(AppModel.isTesting ? .accessory : .regular)
        app.run()
    }

    private let model = AppModel.shared
    private let window = NSWindow(contentRect: CGRect(x: 0, y: 0, width: 1280, height: 800), styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: true)
    private var status: NSStatusItem?
    private let card = NSPopover()

    func applicationWillFinishLaunching(_ notification: Notification) {
        az_tell("launching")
        NSApp.mainMenu = menu()
        window.title = "Stream"
        window.titleVisibility = .hidden
        window.titlebarAppearsTransparent = true
        window.appearance = NSAppearance(named: .darkAqua)
        window.backgroundColor = .black
        window.isReleasedWhenClosed = false
        window.contentMinSize = CGSize(width: 900, height: 600)
        window.collectionBehavior = .fullScreenPrimary
        window.tabbingMode = .disallowed
        window.contentView = Stage.shared.surface
        model.openAtOnce()
        window.delegate = self
        window.center()
        if !AppModel.isTesting {
            window.setFrameUsingName("main")
            window.setFrameAutosaveName("main")
        }
        Stage.shared.fit()
        az_tell("window")
        followTrouble()
        if AppModel.isTesting { window.orderFront(nil) } else { window.makeKeyAndOrderFront(nil) }
    }

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Space plays and pauses anywhere except while typing; ⌘= zooms in as ⌘+ does.
        NSEvent.addLocalMonitorForEvents(matching: .keyDown) { e in
            let held = e.modifierFlags.intersection([.command, .option, .control, .shift])
            if e.charactersIgnoringModifiers == "=", held == .command {
                MainActor.assumeIsolated { Stage.shared.zoom(1) }
                return nil
            }
            let editor = NSApp.keyWindow?.firstResponder as? NSText
            // With ⌘ the arrows are the text's while there is one, and the menu's otherwise.
            if let editor, held == .command, (123...126).contains(e.keyCode) {
                editor.keyDown(with: e)
                return nil
            }
            guard e.keyCode == 49, held.isEmpty, NSApp.keyWindow === MacApp.shared.window, editor == nil else { return e }
            if e.isARepeat { return nil }
            MainActor.assumeIsolated { AppModel.shared.toggle() }
            return nil
        }
        // What the sign-ins put over the window is SwiftUI's: it hangs from a view that is not there to see.
        let sheets = NSHostingView(rootView: Sheets())
        sheets.frame = .zero
        window.contentView?.addSubview(sheets)
        guard !AppModel.isTesting else { return }
        NSApp.activate()
        let item = NSStatusBar.system.statusItem(withLength: NSStatusItem.squareLength)
        item.button?.image = NSImage(systemSymbolName: "music.note", accessibilityDescription: "Stream")
        item.button?.target = self
        item.button?.action = #selector(showCard)
        status = item
        card.behavior = .transient
        card.delegate = self
        card.appearance = NSAppearance(named: .darkAqua)
    }

    /// The library can't be opened: why, and another try.
    private func followTrouble() {
        let why = withObservationTracking { model.cannotOpen } onChange: { Task { @MainActor in MacApp.shared.followTrouble() } }
        guard let why, !AppModel.isTesting else { return }
        DispatchQueue.main.async { [self] in
            let alert = NSAlert()
            alert.messageText = "Your library can’t be opened"
            alert.informativeText = why
            alert.addButton(withTitle: "Try Again")
            alert.addButton(withTitle: "Quit")
            alert.beginSheetModal(for: window) { [self] answer in
                if answer == .alertFirstButtonReturn { model.tryAgain() } else { NSApp.terminate(nil) }
            }
        }
    }

    func show() {
        card.performClose(nil)
        NSApp.setActivationPolicy(.regular)
        window.makeKeyAndOrderFront(nil)
        NSApp.activate()
    }
    @objc private func showCard() {
        if card.isShown { return card.performClose(nil) }
        guard let button = status?.button else { return }
        card.contentViewController = NSHostingController(rootView: MenuBarCard())
        card.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
        card.contentViewController?.view.window?.makeKey()
    }
    func popoverDidClose(_ notification: Notification) { card.contentViewController = nil }

    /// Paused and told to the other devices first, for two seconds at most. Nobody sees it wait.
    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        guard let core = model.core, !leaving else { return .terminateNow }
        leaving = true
        window.orderOut(nil)
        card.performClose(nil)
        if let status { NSStatusBar.system.removeStatusItem(status) }
        let was = model.player.isPlaying
        stream_pause(core)
        Task {
            if was { try? await Task.sleep(for: .milliseconds(128)) } // until the pause is written down
            try? await answer(core) { stream_leave(core, $0, $1) }
            reply()
        }
        // By a timer, not a task: asked to quit from the main queue, that queue stands still until there is an answer.
        let limit = Timer(timeInterval: 2, repeats: false) { _ in MainActor.assumeIsolated { MacApp.shared.reply() } }
        RunLoop.main.add(limit, forMode: .common)
        RunLoop.main.add(limit, forMode: .modalPanel)
        return .terminateLater
    }
    private var leaving = false, replied = false
    private func reply() {
        guard !replied else { return }
        replied = true
        NSApp.reply(toApplicationShouldTerminate: true)
    }

    // Closing the window keeps music playing from the menu bar.
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }
    func windowWillClose(_ notification: Notification) { NSApp.setActivationPolicy(.accessory) }
    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows: Bool) -> Bool {
        if !hasVisibleWindows { show() }
        return true
    }
    func applicationSupportsSecureRestorableState(_ app: NSApplication) -> Bool { true }

    /// Coming back to the Mac picks up what another device played meanwhile, and a new name or picture.
    func applicationDidBecomeActive(_ notification: Notification) {
        model.life?.awake()
        let account = Account.shared
        Task { if account.state == .unknown { await account.configure(Life.app) } else { await account.refresh() } }
    }
    func application(_ application: NSApplication, open urls: [URL]) {
        // What only plays or pins does so unseen; the rest is to be looked at.
        if urls.contains(where: { !["play", "pin", "seek"].contains($0.host() ?? "") }) { show() }
        for url in urls {
            Task { _ = await Account.shared.receive(url) }
            model.handle(url: url)
        }
    }
    func application(_ application: NSApplication, continue activity: NSUserActivity, restorationHandler: @escaping ([any NSUserActivityRestoring]) -> Void) -> Bool {
        guard activity.activityType == "network.aza.stream.playing" else { return false }
        show()
        model.continueActivity(activity)
        return true
    }

    // MARK: Menus

    private var doing: [() -> Void] = []
    @objc private func chosen(_ item: NSMenuItem) { doing[item.tag]() }
    private func item(_ title: String, _ key: String = "", _ mask: NSEvent.ModifierFlags = .command, _ what: @escaping () -> Void) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: #selector(chosen), keyEquivalent: key)
        i.keyEquivalentModifierMask = mask
        i.target = self
        i.tag = doing.count
        doing.append(what)
        return i
    }
    /// One the system does itself, wherever the keyboard is.
    private func its(_ title: String, _ action: String, _ key: String = "", _ mask: NSEvent.ModifierFlags = .command) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: Selector(action), keyEquivalent: key)
        i.keyEquivalentModifierMask = mask
        return i
    }
    private func submenu(_ title: String, _ items: [NSMenuItem]) -> NSMenuItem {
        let i = NSMenuItem(title: title, action: nil, keyEquivalent: ""), m = NSMenu(title: title)
        m.items = items
        i.submenu = m
        return i
    }
    private let play = NSMenuItem()
    private var shuffle: NSMenuItem?, again: NSMenuItem?, lyrics: NSMenuItem?, queue: NSMenuItem?
    private var ofWhatPlays: Set<Int> = []
    func menuNeedsUpdate(_ menu: NSMenu) {
        play.title = model.player.isPlaying ? "Pause" : "Play"
        guard let core = model.core, let p = stream_player(core) else { return }
        shuffle?.state = p.pointee.shuffle ? .on : .off
        again?.state = p.pointee.repeat ? .on : .off
        stream_release(p)
        az_lock()
        let beside = ui_is_beside()
        az_unlock()
        lyrics?.state = beside == 1 ? .on : .off
        queue?.state = beside == 2 ? .on : .off
    }
    /// With nothing playing there is nothing to skip.
    func validateMenuItem(_ item: NSMenuItem) -> Bool { !ofWhatPlays.contains(item.tag) || item.action != #selector(chosen) || model.player.id != 0 }

    private func menu() -> NSMenu {
        let stage = Stage.shared, model = model, bar = NSMenu(), up = String(UnicodeScalar(NSUpArrowFunctionKey)!), down = String(UnicodeScalar(NSDownArrowFunctionKey)!)
        let left = String(UnicodeScalar(NSLeftArrowFunctionKey)!), right = String(UnicodeScalar(NSRightArrowFunctionKey)!)
        let services = submenu("Services", []), windows = submenu("Window", [its("Minimize", "performMiniaturize:", "m"), its("Zoom", "performZoom:"), .separator(), its("Bring All to Front", "arrangeInFront:")])
        let toggle = item("Play") { model.toggle() }
        (play.title, play.action, play.target, play.tag) = (toggle.title, toggle.action, toggle.target, toggle.tag)
        let playback = submenu("Playback", [
            play, item("Next", right) { model.next() }, item("Previous", left) { model.previous() }, .separator(),
            item("Shuffle", "s", [.command, .option]) { model.switch(shuffle: true) }, item("Repeat", "r", [.command, .option]) { model.switch(shuffle: false) }, .separator(),
            item("Louder", up) { model.louder(0.0625) }, item("Quieter", down) { model.louder(-0.0625) }, .separator(),
            item("Now Playing", "p", [.command, .shift]) { stage.tell { ui_player(0) } }, item("Lyrics", "l") { stage.tell { ui_beside(1) } }, item("Queue", "u") { stage.tell { ui_beside(2) } },
        ])
        playback.submenu?.delegate = self
        let named = Dictionary(uniqueKeysWithValues: (playback.submenu?.items ?? []).map { ($0.title, $0) }.filter { !$0.0.isEmpty })
        (shuffle, again, lyrics, queue) = (named["Shuffle"], named["Repeat"], named["Lyrics"], named["Queue"])
        ofWhatPlays = Set(["Next", "Previous", "Shuffle", "Repeat", "Now Playing"].compactMap { named[$0]?.tag })
        bar.items = [
            submenu("Stream", [
                its("About Stream", "orderFrontStandardAboutPanel:"), .separator(), item("Settings…", ",") { stage.tell { ui_settings("") } }, .separator(), services, .separator(),
                its("Hide Stream", "hide:", "h"), its("Hide Others", "hideOtherApplications:", "h", [.command, .option]), its("Show All", "unhideAllApplications:"), .separator(), its("Quit Stream", "terminate:", "q"),
            ]),
            submenu("File", [
                item("New Playlist", "n") { stage.tell { ui_new_playlist(false) } }, item("Import Playlist…", "i") { stage.tell { ui_new_playlist(true) } }, item("Refresh Library", "r") { stage.tell { ui_refresh() } }, .separator(),
                its("Close Window", "performClose:", "w"),
            ]),
            submenu("Edit", [
                its("Undo", "undo:", "z"), its("Redo", "redo:", "z", [.command, .shift]), .separator(), its("Cut", "cut:", "x"), its("Copy", "copy:", "c"), its("Paste", "paste:", "v"), its("Select All", "selectAll:", "a"), .separator(),
                item("Search", "f") { stage.search() }, item("Go to…", "k") { stage.search() },
            ]),
            submenu("View", [
                item("Back", "[") { stage.tell { _ = ui_back() } }, .separator(), item("Zoom In", "+") { stage.zoom(1) }, item("Zoom Out", "-") { stage.zoom(-1) }, item("Actual Size", "0") { stage.zoom(0) }, .separator(),
                its("Enter Full Screen", "toggleFullScreen:", "f", [.command, .control]),
            ]),
            playback, windows,
        ]
        NSApp.servicesMenu = services.submenu
        NSApp.windowsMenu = windows.submenu
        return bar
    }
}

/// The sign-ins' sheets, over the window.
private struct Sheets: View {
    @State private var model = AppModel.shared
    var body: some View {
        Color.clear
            .sheet(isPresented: $model.soundCloudAsks) { VStack(spacing: 0) {
                    SoundCloudWeb { model.soundCloudAsks = false; model.signInToSoundCloud(token: $0) }
                    HStack {
                        Spacer()
                        Button("Cancel", role: .cancel) { model.soundCloudAsks = false }.keyboardShortcut(.cancelAction)
                    }
                    .padding(12)
                }
                .frame(width: 480, height: 680)
            }
            .azaUI(Life.app, accent: Life.accent, asksAtLaunch: false)
            .preferredColorScheme(.dark)
    }
}

/// What plays, its place and its buttons, from the menu bar.
private struct MenuBarCard: View {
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
                Button("Open Stream") { MacApp.shared.show() }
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
