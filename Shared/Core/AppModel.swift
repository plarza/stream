import AzaUI
import Foundation
import Observation
import SwiftUI

/// What the system needs of Stream: opening the library, the sound, links, Handoff, Siri. What's on screen
/// is the interface's (`ui/`), which reads the core itself.
@MainActor
@Observable
final class AppModel {
    static let shared = AppModel()

    /// There once the library is open.
    private(set) var core: Core!
    /// Why the library couldn't be opened, in words for people.
    private(set) var cannotOpen: String?
    private(set) var player = Playing()
    /// SoundCloud's sign-in page is up.
    var soundCloudAsks = false

    @ObservationIgnored private var opening: Task<Void, Never>?
    @ObservationIgnored private(set) var audio: AudioOutput!
    @ObservationIgnored private var nowPlaying: NowPlayingCenter?
    @ObservationIgnored private(set) var life: Life?
    @ObservationIgnored private var handoff: NSUserActivity?
    @ObservationIgnored private var launched = false

    /// Launched by a test (`-uiTesting YES`): its own library, silent, nothing kept. Arguments go in `-key value`
    /// pairs; AppKit misreads a bare flag followed by a pair.
    nonisolated static let isTesting = ProcessInfo.processInfo.arguments.contains("-uiTesting")

    nonisolated static func argument(_ name: String) -> String? {
        let a = ProcessInfo.processInfo.arguments
        guard let i = a.firstIndex(of: name), i + 1 < a.count else { return nil }
        return a[i + 1]
    }

    private init() {
        az_tell("model")
        // The colours before, if they were only ever the app's own.
        let d = UserDefaults.standard
        if ["FF375F", "FFB224"].contains(d.string(forKey: "accent")) { ["accent", "accent.own"].forEach(d.removeObject) }
        Stage.warm()
        begin()
        opening = Task { await open() }
    }

    // MARK: Opening

    /// Waits for the library: for what can come before any screen, as Siri and links do.
    func opened() async { await opening?.value }

    /// The library again from the start: another account's, or the same one's.
    func reopen() async {
        await opened()
        await close()
        begin()
        opening = Task { await open() }
        await opened()
    }

    /// After it couldn't be opened.
    func tryAgain() {
        guard core == nil, cannotOpen != nil else { return }
        cannotOpen = nil
        let failed = opens
        opens = nil
        opening = Task {
            if let failed { await close(failed) }
            try? await Task.sleep(for: .milliseconds(512)) // what said so is gone from the screen by then, and can come again
            begin()
            await open()
        }
    }

    private func close() async {
        guard let core else { return }
        stream_pause(core)
        Stage.shared.closing()
        audio.stop()
        self.core = nil
        await close(core)
    }

    private func close(_ core: Core) async {
        await withCheckedContinuation { (closed: CheckedContinuation<Void, Never>) in
            let held = Unmanaged.passRetained(Closed(closed)).toOpaque()
            // On a thread of the core's.
            stream_close(core, { @Sendable in Unmanaged<Closed>.fromOpaque($0!).takeRetainedValue().waiting.resume() }, held)
        }
    }

    /// The library is opened on a thread of its own, from the first moment on: its answer comes through `deliver`, as all do.
    private func begin() {
        said = nil
        opens = Listening.open { config, listener in
            stream_open(config, listener, { _, answer in
                let a = answer.pointee
                let refused = a.error == STREAM_OK ? nil : String(cString: a.message)
                MainActor.assumeIsolated { AppModel.shared.answered(refused) }
            }, nil)
        }
    }
    private func answered(_ refused: String?) {
        said = .some(refused)
        waiting?.resume()
        waiting = nil
    }
    /// What the library said to being opened: nothing yet, or why it can't be.
    @ObservationIgnored private var said: String??
    @ObservationIgnored private var waiting: CheckedContinuation<Void, Never>?

    private func open() async {
        // It has answered long before the system has made a window, but for the message to say so.
        if said == nil { deliver() }
        if said == nil { await withCheckedContinuation { waiting = $0 } }
        finish()
    }

    /// Before the window is there: the library answers in a few thousandths of a second, so what the window first shows is the library.
    func openAtOnce() {
        for _ in 0..<1024 where said == nil {
            deliver()
            if said == nil { usleep(128) }
        }
        if said != nil { finish() }
    }

    private func finish() {
        guard core == nil, cannotOpen == nil else { return }
        if let refused = said ?? nil {
            az_tell("refused")
            #if DEBUG
            // A test puts it right, and tries again as a person would.
            if Self.isTesting, let cure = Self.argument("-cure"), cannotOpen == nil {
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
                    try? FileManager.default.removeItem(atPath: cure)
                    self.tryAgain()
                }
            }
            #endif
            return cannotOpen = refused
        }
        guard let core = opens else { return }
        opens = nil
        self.core = core
        Stage.shared.opened(core)
        audio = AudioOutput(core: core, muted: Self.isTesting || Self.argument("-muteOutput") == "YES")
        audio.failed = { Stage.shared.say("The sound can’t be started right now") }
        audio.volume = volume
        playerChanged()
        if Self.isTesting, let m = Self.argument("-musicFolder") { setMusicFolders([m]) }
        stream_start(core)
        // What nobody sees comes after what they do.
        DispatchQueue.main.async { if self.core == core { self.settle() } }
    }

    private func settle() {
        #if os(iOS)
        let shares = true
        #else
        // A test must not take the media keys or Now Playing from what he's listening to.
        let shares = !Self.isTesting
        #endif
        if shares, nowPlaying == nil {
            nowPlaying = NowPlayingCenter()
            nowPlaying?.attach(model: self)
            nowPlaying?.update(player)
        }
        if !Self.isTesting, life == nil { life = Life(self) }
        life?.tellAll()
        watchFolders()
        if !launched {
            launched = true
            handleLaunchArguments()
        }
    }

    /// The core that is opening, for `deliver`.
    @ObservationIgnored private var opens: Core?

    // MARK: What the core says

    func deliver() {
        guard let core = core ?? opens else { return }
        // The interface's own answers are among them, and it draws on another thread.
        az_lock()
        stream_deliver(core)
        az_unlock()
        az_wake()
    }

    func changed(_ topics: UInt32) {
        guard core != nil else { return }
        if topics & (1 << UInt32(STREAM_PLAYER.rawValue)) != 0 { playerChanged() }
        if topics & (1 << UInt32(STREAM_FOLDERS.rawValue)) != 0 { watchFolders() }
        if topics & (1 << UInt32(STREAM_FILES.rawValue)) != 0 {
            let full = look(stream_files(core)) { $0.full } ?? false
            if full, !wasFull { Stage.shared.say("Your account is full: new songs stay on this device") }
            wasFull = full
        }
    }
    @ObservationIgnored private var wasFull = false

    private func playerChanged() {
        let now = Playing(core), before = player
        if now != before { player = now }
        audio.setPlaying(now.isPlaying)
        nowPlaying?.update(now)
        if now.id != before.id { updateHandoff() } else if handoff != nil, now != before { handoff?.userInfo = handoffInfo() }
        handoff?.needsSave = true
    }

    /// Asks for something, and says so when it can't be done.
    func ask(_ what: @escaping (Core) async throws -> Void) {
        Task {
            guard let core else { return }
            do { try await what(core) } catch is CancellationError {} catch { Stage.shared.say(error.localizedDescription) }
        }
    }

    // MARK: Playing

    /// Asked for by voice, which has taken the sound already: nothing goes on by itself after it.
    func pause() {
        guard let core else { return }
        audio.dontGoOn()
        stream_pause(core)
    }

    func resume() {
        guard let core else { return }
        if player.id == 0 { return playLast() }
        if !audio.goOnAfter() { stream_resume(core) }
    }

    func toggle() {
        guard let core else { return }
        if player.id == 0 { return playLast() }
        stream_toggle(core)
    }

    func next() { if let core { stream_next(core) } }
    /// Shuffle or repeat, on or off.
    func `switch`(shuffle: Bool) {
        guard let core, let p = stream_player(core) else { return }
        if shuffle { stream_set_shuffle(core, !p.pointee.shuffle) } else { stream_set_repeat(core, !p.pointee.repeat) }
        stream_release(p)
    }
    func previous() { if let core { stream_previous(core) } }

    /// Play with nothing on: goes on with what was played last.
    private func playLast() {
        let last = look(stream_home(core)) { h in (h.recents.count > 0 ? h.recents.items : h.songs.count > 0 ? h.songs.items : nil)?.pointee.id ?? 0 }
        guard let last, last != 0 else { return }
        play(last)
    }

    func play(_ id: StreamId, shuffle: Bool = false) {
        ask { core in try await answer(core) { stream_play_item(core, id, shuffle, $0, $1) } }
    }

    var volume = AppModel.isTesting ? 0 : UserDefaults.standard.object(forKey: "volume") as? Double ?? 1 {
        didSet {
            audio?.volume = volume
            if !Self.isTesting { UserDefaults.standard.set(volume, forKey: "volume") }
        }
    }

    func louder(_ by: Double) {
        volume = min(max(volume + by, 0), 1)
        Stage.shared.tell { ui_volume(Float(volume)) }
    }

    var position: Double { core.map { Double(stream_position_ms($0)) / 1000 } ?? 0 }
    func seek(_ seconds: Double) { if let core { stream_seek(core, UInt32(max(0, seconds) * 1000)) } }

    // MARK: Folders and accounts

    var musicFolders: [String] {
        look(stream_folders(core)) { f in (0..<Int(f.music_count)).map { String(cString: f.music![$0]) } } ?? []
    }

    func setMusicFolders(_ folders: [String]) {
        let all = folders.map { strdup($0) }
        defer { all.forEach { free($0) } }
        let names = all.map { UnsafePointer($0!) }
        stream_set_music_folders(core, names, UInt32(names.count))
    }

    func addMusicFolders(_ more: [String]) {
        guard core != nil else { return }
        let now = musicFolders
        setMusicFolders(now + more.filter { !now.contains($0) })
    }

    func moveDownloads(to folder: String) { if let core { stream_set_downloads_folder(core, folder) } }

    func scan() { if let core { stream_scan(core) } }

    private func watchFolders() {
        #if os(macOS)
        if !Self.isTesting { FolderWatcher.shared.watch(musicFolders) }
        #endif
    }

    func signInToSoundCloud(token: String) {
        ask { core in try await answer(core) { stream_soundcloud_sign_in(core, token, $0, $1) } }
    }

    // MARK: Links

    /// network-aza-stream://play?id=…[&shuffle=1|&track=<title>] · open?id=… · pin?id=… · seek?ms=… ·
    /// nowplaying?mode=lyrics|queue · search?q=… · settings?page=Spotify · newplaylist[?name=…&from=…&copies=…|?import=<link>]
    func handle(url: URL) { Task { await perform(url) } }

    @ObservationIgnored private(set) var lastSaid = ""
    /// Does what a link asks and returns once it's done: `play` once the song is playing, so a `seek` after it lands.
    func perform(_ url: URL) async {
        guard url.scheme == "network-aza-stream" else { return }
        await opened()
        guard core != nil else { return }
        let query = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []
        let value = { (name: String) in query.first { $0.name == name }?.value }
        do { try await perform(url.host() ?? "", value) } catch {
            lastSaid = error.localizedDescription
            Stage.shared.say(lastSaid)
        }
    }

    private func perform(_ what: String, _ value: (String) -> String?) async throws {
        let id = value("id").map { stream_id($0) } ?? 0
        switch what {
        case "reset" where Self.isTesting:
            stream_pause(core)
            stream_spotify_sign_out(core)
            Stage.shared.tell { ui_player(-1) }
        case "play":
            guard id != 0 else { return }
            let before = stream_generation(core, STREAM_QUEUE)
            if let title = value("track") {
                try await play(title, of: id)
            } else {
                try await answer(core) { stream_play_item(core, id, value("shuffle") == "1", $0, $1) }
            }
            await until { self.core.map { stream_generation($0, STREAM_QUEUE) != before && Playing($0).isPlaying } ?? true }
        case "open":
            guard id != 0 else { return }
            try await answer(core, reading: Self.show) { stream_look_up(core, id, $0, $1) }
        case "pin":
            guard id != 0 else { return }
            let core = core!
            try await answer(core, reading: { a in if let i = a.item { stream_set_pinned(core, i, true) } }) { stream_look_up(core, id, $0, $1) }
        case "seek":
            guard let ms = value("ms").flatMap(UInt32.init) else { return }
            stream_seek(core, ms)
            await until { self.core.map { stream_position_ms($0) >= ms } ?? true }
        case "search":
            Stage.shared.search(value("q") ?? "")
        case "settings":
            Stage.shared.tell { ui_settings(value("page") ?? "") }
        case "newplaylist":
            try await newPlaylist(value)
        case "beside":
            Stage.shared.tell { ui_beside(value("mode") == "lyrics" ? 1 : 2) }
        case "nowplaying":
            Stage.shared.tell { ui_player(value("mode") == "lyrics" ? 1 : value("mode") == "queue" ? 2 : 0) }
        default:
            break
        }
    }

    private static func show(_ answer: StreamAnswer) {
        if let item = answer.item { Stage.shared.show(item) }
    }

    private func newPlaylist(_ value: (String) -> String?) async throws {
        if let link = value("import") {
            // `import=<link>` brings it in straight away; `import=` alone asks for the link.
            guard !link.isEmpty else { return Stage.shared.tell { ui_new_playlist(true) } }
            return try await answer(core, reading: Self.show) { stream_import_link(core, link, 0, $0, $1) }
        }
        guard let name = value("name") else { return Stage.shared.tell { ui_new_playlist(false) } }
        let copies = (value("copies") ?? "").split(separator: ",").reduce(UInt32(0)) { all, c in
            all | (c == "Spotify" ? 1 << UInt32(STREAM_SPOTIFY.rawValue) : c == "SoundCloud" ? 1 << UInt32(STREAM_SOUNDCLOUD.rawValue) : 0)
        }
        try await answer(core, reading: Self.show) { done, context in
            guard let from = value("from") else { return stream_create_playlist(core, name, copies, nil, done, context) }
            var songs = stream_songs_of(stream_id(from))
            return stream_create_playlist(core, name, copies, &songs, done, context)
        }
    }

    /// An album or playlist from one of its songs.
    private func play(_ title: String, of id: StreamId) async throws {
        let list = stream_songs_of(id), order = StreamOrder(sort: STREAM_OWN_ORDER, reversed: false, find: nil)
        let songs = stream_songs_open(core, list, order), page = stream_page_open(core, id)
        defer {
            stream_songs_close(songs)
            stream_page_close(page)
        }
        await until { stream_songs(songs).map { stream_release($0); return true } ?? false }
        if look(stream_songs(songs), { $0.count }) ?? 0 == 0 {
            try await answer(core) { stream_page_refresh(page, $0, $1) }
            await until { look(stream_songs(songs)) { $0.count > 0 } ?? false }
        }
        let key = look(stream_songs(songs)) { all in
            (0..<Int(all.count)).lazy.map { all.rows![$0] }.first { String(cString: $0.track.pointee.title) == title }?.key ?? 0
        }
        guard let key, key != 0 else { return }
        try await answer(core) { stream_play(core, list, order, key, nil, false, $0, $1) }
    }

    /// Checks 16 times a second, for up to 8 seconds.
    private func until(_ done: @escaping () -> Bool) async {
        for _ in 0..<128 where !done() { try? await Task.sleep(for: .milliseconds(64)) }
    }

    /// `-url <link>` launch arguments, run in order once the library is scanned. A test's app then writes
    /// `tmp/links-done` in its container, so a script needn't guess how long to wait.
    private func handleLaunchArguments() {
        let args = ProcessInfo.processInfo.arguments
        let urls = args.indices.filter { args[$0] == "-url" && $0 + 1 < args.count }.compactMap { URL(string: args[$0 + 1]) }
        guard !urls.isEmpty else { return }
        let done = FileManager.default.temporaryDirectory.appendingPathComponent("links-done")
        try? FileManager.default.removeItem(at: done)
        Task {
            await until { look(stream_files(self.core)) { !$0.scanning } ?? false }
            for u in urls { await perform(u) }
            // Where the song is, and when: recordings line their audio up with it.
            let clock = "\(stream_position_ms(core)) \(Int(Date().timeIntervalSince1970 * 1000))"
            if Self.isTesting { FileManager.default.createFile(atPath: done.path, contents: Data(clock.utf8)) }
        }
    }

    // MARK: Handoff (Spotify songs only)

    private func updateHandoff() {
        guard player.isSpotify else {
            handoff?.invalidate()
            handoff = nil
            return
        }
        let activity = handoff ?? NSUserActivity(activityType: "network.aza.stream.playing")
        activity.title = "\(player.title) — \(player.artist)"
        activity.isEligibleForHandoff = true
        activity.userInfo = handoffInfo()
        activity.becomeCurrent()
        handoff = activity
    }

    private func handoffInfo() -> [String: Any] {
        var info: [String: Any] = ["position": stream_position_ms(core), "track": String(cString: stream_text(player.id))]
        // It goes on after this was written: the other device adds the time since.
        if player.isPlaying { info["since"] = Date.now.timeIntervalSince1970 }
        info["length"] = player.seconds
        if let from = player.from { info["contextTitle"] = from }
        return info
    }

    func continueActivity(_ activity: NSUserActivity) {
        guard let track = activity.userInfo?["track"] as? String else { return }
        let number = { (key: String) in (activity.userInfo?[key] as? NSNumber)?.doubleValue }
        var at = (number("position") ?? 0) / 1000
        if let since = number("since") { at += max(0, Date.now.timeIntervalSince1970 - since) }
        if let length = number("length"), length > 1 { at = min(at, length - 1) }
        let ms = UInt32(max(0, at) * 1000)
        Task {
            await opened()
            ask { core in try await answer(core) { stream_hand_off(core, stream_id(track), ms, 0, $0, $1) } }
        }
    }
}

private nonisolated final class Closed {
    let waiting: CheckedContinuation<Void, Never>
    init(_ waiting: CheckedContinuation<Void, Never>) { self.waiting = waiting }
}

/// What the core is opened with, and what it calls. Its calls come on its own threads but for those of `deliver`.
private nonisolated enum Listening {
    private static let keychain = StreamKeychain(service: "network.aza.stream")
    private static let memory = Memory()

    /// Secrets of a test, which leaves the Keychain alone.
    private final class Memory: @unchecked Sendable {
        private var all: [String: String] = [:]
        private let lock = NSLock()
        subscript(key: String) -> String? {
            get { lock.withLock { all[key] } }
            set { lock.withLock { all[key] = newValue } }
        }
    }

    @MainActor
    static func open(_ open: (UnsafePointer<StreamConfig>, UnsafePointer<StreamListener>) -> Core) -> Core {
        var support = URL.applicationSupportDirectory.appending(path: "network.aza.stream")
        var caches = URL.cachesDirectory.appending(path: "network.aza.stream")
        if AppModel.isTesting {
            // `-dataFolder`: the same library again, for a test that starts the app twice.
            let root = AppModel.argument("-dataFolder").map { URL(filePath: $0) } ?? FileManager.default.temporaryDirectory.appending(path: "stream-uitest-\(UUID().uuidString)")
            (support, caches) = (root.appending(path: "data"), root.appending(path: "cache"))
        }
        #if os(iOS)
        // Where the old Wi-Fi sync put the Mac's files; any that are songs in the account become downloads.
        let old: String? = AppModel.isTesting ? nil : URL.documentsDirectory.appending(path: "Music").path, downloads: String? = nil, phone = true
        #else
        // Downloads go to Music → Stream until another folder is picked in Settings.
        let old: String? = nil, downloads: String? = AppModel.isTesting ? nil : URL.musicDirectory.appending(path: "Stream").path, phone = false
        #endif
        var names: [(String, String)] = []
        if AppModel.isTesting {
            // Tests never reach a service: nothing listens here, unless the test brings its own.
            names = ["spotify-ap", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node", "deezer", "itunes"].map { ($0, "http://127.0.0.1:9") }
            names.append(("spotify-accounts", AppModel.argument("-spotifyAccounts") ?? "http://127.0.0.1:9"))
            names.append(("spotify", AppModel.argument("-spotifyApi") ?? "http://127.0.0.1:9"))
        }
        // The core copies all of it before it answers.
        var strings: [UnsafeMutablePointer<CChar>] = []
        defer { strings.forEach { free($0) } }
        let c = { (s: String) -> UnsafePointer<CChar> in
            strings.append(strdup(s))
            return UnsafePointer(strings.last!)
        }
        let instead = names.map { StreamInstead(name: c($0.0), address: c($0.1)) }
        var listener = listener
        return instead.withUnsafeBufferPointer { i in
            var config = StreamConfig(data: c(support.path), cache: c(caches.path), downloads: downloads.map(c), old_music: old.map(c), phone: phone,
                                      instead: i.baseAddress, instead_count: UInt32(i.count))
            return open(&config, &listener)
        }
    }

    private static var listener: StreamListener {
        StreamListener(
            context: nil,
            wake: { _ in DispatchQueue.main.async { MainActor.assumeIsolated { AppModel.shared.deliver() } } },
            secret: { _, key in
                let key = String(cString: key)
                return (AppModel.isTesting ? Listening.memory[key] : Listening.keychain.get(key)).flatMap { strdup($0) }
            },
            set_secret: { _, key, value in
                let (key, value) = (String(cString: key), text(value))
                if AppModel.isTesting { Listening.memory[key] = value } else { Listening.keychain.set(key, value) }
            },
            changed: { _, topics in MainActor.assumeIsolated { AppModel.shared.changed(topics) } },
            message: { _, said in
                let said = String(cString: said)
                MainActor.assumeIsolated { Stage.shared.say(said) }
            },
            open_url: { _, address in
                guard let url = URL(string: String(cString: address)) else { return }
                MainActor.assumeIsolated {
                    WebAuth.shared.open(url) {
                        guard let core = AppModel.shared.core else { return }
                        if url.host()?.hasSuffix("last.fm") == true { stream_lastfm_cancel(core) } else { stream_spotify_cancel(core) }
                    }
                }
            },
            signed_out: { _ in MainActor.assumeIsolated { Account.shared.turnedAway() } }
        )
    }
}
