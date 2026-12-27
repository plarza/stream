import StreamBindings
import AzaUI
import Foundation
import Observation
import QuartzCore
import SwiftUI

/// The app's single source of truth on the Swift side. Everything durable
/// lives in the Rust core; this mirrors what the UI needs and forwards actions.
@MainActor
@Observable
final class AppModel {
    static let shared = AppModel()

    /// There once the library is open; the app shows its screens from then on (`isOpen`).
    private(set) var core: StreamCore!
    private(set) var isOpen = false
    /// Why the library couldn't be opened, in words for people.
    private(set) var cannotOpen: String?
    @ObservationIgnored private var opening: Task<Void, Never>?
    private let bridge = Bridge()
    @ObservationIgnored private(set) var audio: AudioOutput!
    @ObservationIgnored private var nowPlaying: NowPlayingCenter?
    @ObservationIgnored private(set) var life: Life?

    var player = PlayerState(status: .stopped, track: nil, positionMs: 0, atMs: 0, waiting: false, shuffle: false, repeat: false,
                             queueVersion: 0, contextTitle: nil, contextId: nil)
    var account = AccountState(spotifyWeb: false, spotifyPlayback: false, signIn: .idle, spotifyUser: nil, spotifyPremium: false,
                               spotifyClientId: nil, lastfmUser: nil, lastfmKey: false, soundcloudUser: nil)
    /// Nil until the library first answered.
    private(set) var home: Home?
    /// Your playlists, for "Add to Playlist", newest first.
    let playlists = Listed<Item>()
    private(set) var preferences = Preferences(normalization: true, autoplay: true, scrobbling: true, servicesOff: [])
    /// Your own files between your devices.
    private(set) var files: FilesStatus?
    @ObservationIgnored private var askingFiles: Task<Void, Never>?
    /// The download queue, as the core last told it.
    private(set) var downloads = DownloadStatus(current: nil, progress: 0, queued: [], done: 0, total: 0, secondsLeft: nil)
    /// `downloads.queued` as a set, for rows to look themselves up in.
    @ObservationIgnored private(set) var queuedDownloads: Set<String> = []
    var showNowPlaying = false
    /// iPhone's Settings sheet (the account button, and prompts to connect Spotify).
    var showSettings = false
    /// "New Playlist" was asked for, with the songs to start it with.
    var newPlaylist: NewPlaylistRequest?
    /// The page to open in Settings: `["Spotify"]`.
    var settingsPath: [String] = []
    /// Whether there's a network, and whether it costs money.
    var online = true
    var metered = false
    /// SoundCloud's page gave its token and the core is trying it; what was wrong with it.
    private(set) var soundCloudSigningIn = false
    /// Its sign-in page is up.
    var soundCloudAsks = false
    private(set) var soundCloudProblem: String?
    var nowPlayingMode: NowPlayingMode = .artwork
    /// Output volume, 0…1 (always 0 under UI tests).
    var volume: Double = AppModel.isTesting ? 0 : (UserDefaults.standard.object(forKey: "volume") as? Double ?? 1) {
        didSet {
            audio?.volume = volume
            if !AppModel.isTesting { UserDefaults.standard.set(volume, forKey: "volume") }
        }
    }

    /// Launched by the UI tests (`-uiTesting YES`): isolated library, silent, nothing persisted.
    /// Arguments go in `-key value` pairs; AppKit misreads a bare flag followed by a pair.
    static let isTesting = ProcessInfo.processInfo.arguments.contains("-uiTesting")
    /// Under test, choices kept in defaults (sorts, filters) start fresh, so one test's
    /// choices can't change what the next one sees.
    static func forgetChoices() {
        guard let id = Bundle.main.bundleIdentifier else { return }
        UserDefaults.standard.removePersistentDomain(forName: id)
    }
    static func argument(_ name: String) -> String? {
        let a = ProcessInfo.processInfo.arguments
        guard let i = a.firstIndex(of: name), i + 1 < a.count else { return nil }
        return a[i + 1]
    }
    /// A page to open after Now Playing closes (Go to Album / Artist).
    var pendingNavigation: Item?
    /// The album, artist or playlist page on screen, so opening it again doesn't stack a copy.
    @ObservationIgnored var currentPage: String?
    var handoff: NSUserActivity?

    enum NowPlayingMode: Hashable { case artwork, lyrics, queue }

    private init() {
        bridge.model = self
        opening = Task { await open() }
    }

    /// Waits for the library: for what can come before any screen, as Siri and links do.
    func opened() async { await opening?.value }

    /// The library again from the start: another account's, or the same one's.
    func reopen() async {
        core?.pause()
        audio?.stop()
        (isOpen, home, files, pages, historyDays) = (false, nil, nil, [:], nil)
        opening = Task { await open() }
        await opened()
    }

    private func open() async {
        do { core = try await StreamCore.open(config: Self.config(), listener: bridge) } catch {
            cannotOpen = Self.message(error)
            return
        }
        Cover.folder = URL(filePath: await core.folders().covers, directoryHint: .isDirectory)
        player = core.state()
        account = core.account()
        preferences = core.preferences()
        audio = AudioOutput(core: core, muted: Self.isTesting || Self.argument("-muteOutput") == "YES")
        audio.volume = volume
        // A test must not take the media keys or Now Playing from what he's listening to.
        #if os(iOS)
        let shares = true
        #else
        let shares = !Self.isTesting
        #endif
        if shares {
            if nowPlaying == nil {
                nowPlaying = NowPlayingCenter()
                nowPlaying?.attach(model: self)
            }
            nowPlaying?.update(state: player)
        }
        playlists.follow(near: { [core] in Near(core!.placedItems(shelf: .playlists, find: "")) }) { [core] in await core!.shelf(shelf: .playlists, find: "") }
        followHome()
        // UI tests' fixture library, on both: the iPhone has no music folders of its own otherwise.
        if Self.isTesting, let m = Self.argument("-musicFolder") { await core.setMusicFolders(folders: [m]) }
        // All that the first screens show, so that the app's first frame has it.
        picked = await core.picked()
        home = await core.homeNow()
        isOpen = true
        // The pages a tap away, one between frames.
        Task {
            historyDays = await core.historyDays()
            for item in (home?.pins ?? []) + (home?.recents ?? []) {
                _ = page(item.id)
                await Task.yield()
            }
        }
        trackDidChange(player.track)
        await core.start()
        if !Self.isTesting {
            SyncedDefaults.start(core)
            if life == nil { life = Life(self) }
        }
        #if os(macOS)
        if !Self.isTesting { FolderWatcher.shared.watch(await core.folders().music) }
        #endif
        if !launched {
            launched = true
            handleLaunchArguments()
        }
    }

    @ObservationIgnored private var launched = false

    private static func config() -> Config {
        let fm = FileManager.default
        var support = URL.applicationSupportDirectory.appending(path: "network.aza.stream")
        var caches = URL.cachesDirectory.appending(path: "network.aza.stream")
        if isTesting {
            // `-dataFolder`: the same library again, for a test that starts the app twice.
            let root = argument("-dataFolder").map { URL(filePath: $0) } ?? fm.temporaryDirectory.appending(path: "stream-uitest-\(UUID().uuidString)")
            support = root.appending(path: "data")
            caches = root.appending(path: "cache")
            forgetChoices()
        }
        #if os(iOS)
        // Where the old Wi-Fi sync put the Mac's files; any that are songs in the account become downloads.
        let old: String? = isTesting ? nil : URL.documentsDirectory.appending(path: "Music").path
        let downloads: String? = nil, phone = true
        #else
        let old: String? = nil, phone = false
        // Downloads go to Music → Stream until another folder is picked in Settings.
        let downloads: String? = isTesting ? nil : URL.musicDirectory.appending(path: "Stream").path
        #endif
        var instead: [String: String] = [:]
        if isTesting {
            // Tests never reach a service: nothing listens here, unless the test brings its own (tests/Shared/FakeSpotify.swift).
            for name in ["spotify-accounts", "spotify", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node"] { instead[name] = "http://127.0.0.1:9" }
            if let a = argument("-spotifyAccounts") { instead["spotify-accounts"] = a }
            if let a = argument("-spotifyApi") { instead["spotify"] = a }
        }
        return Config(data: support.path, cache: caches.path, downloads: downloads, oldMusic: old, phone: phone, instead: instead)
    }

    /// A page as it was last shown, or as the library has it.
    func page(_ id: String) -> Page? {
        if let known = pages[id] { return known }
        guard let page = core?.pageNow(id: id) else { return nil }
        pages[id] = page
        return page
    }

    // MARK: What the core says

    func playerChanged(_ state: PlayerState) {
        let trackChanged = state.track?.id != player.track?.id
        // Once shown, the next change is forward again: songs end by themselves.
        defer { if trackChanged { Task { wentBack = false } } }
        // What moves with it says so itself: an animation here would take along every row on screen.
        player = state
        audio?.setPlaying(state.status == .playing)
        nowPlaying?.update(state: state)
        if trackChanged { trackDidChange(state.track) }
        if let h = handoff {
            h.userInfo = handoffInfo()
            h.needsSave = true
        }
    }

    func downloadsChanged(_ status: DownloadStatus) {
        queuedDownloads = Set(status.queued)
        downloads = status
    }

    /// Where a song's download is: here, on its way now, waiting its turn, or none.
    func downloadState(_ id: String, downloaded: Bool) -> DownloadState {
        if downloads.current == id { return .downloading(Double(downloads.progress)) }
        if queuedDownloads.contains(id) { return .waiting }
        return downloaded ? .downloaded : .none
    }

    func settingsChanged() {
        preferences = core.preferences()
        if !Self.isTesting { SyncedDefaults.take(core) }
    }

    func setPreferences(_ p: Preferences) {
        guard p != preferences else { return }
        preferences = p
        Task { await core.setPreferences(p: p) }
    }

    /// Files were scanned, sent or arrived: asks how it stands, once for all that came meanwhile.
    func filesChanged() {
        guard isOpen, askingFiles == nil else { return }
        askingFiles = Task {
            let was = files?.full ?? false
            files = await core.filesStatus()
            if files?.full == true, !was { show("Your account is full: new songs stay on this device") }
            askingFiles = nil
        }
    }

    private func followHome() {
        Task {
            let mine = core!
            let feed = await mine.home()
            while mine === core, let next = try? await feed.next() { if mine === core { home = next } }
        }
    }

    /// Pins are on Home already; no need to ask the core per row.
    func isPinned(_ id: String) -> Bool { home?.pins.contains { $0.id == id } == true }

    /// Pages seen lately, so one opened again has its songs and colours at once.
    @ObservationIgnored var pages: [String: Page] = [:]
    /// How many songs were played on each day, for History's first frame.
    @ObservationIgnored var historyDays: [HistoryDay]?
    /// What was picked from search, read before anyone opens it.
    @ObservationIgnored var picked: [Item] = []

    func show(_ message: String) { st_say(message); Stage.shared.wake() }

    /// Spotify's own page in Settings, where it's connected.
    func connectSpotify() {
        settingsPath = ["Spotify"]
        showNowPlaying = false
        showSettings = true
    }

    /// Asks the core for something, and says so when it can't.
    func ask(_ what: @escaping (StreamCore) async throws -> Void) {
        Task { do { try await what(core) } catch { show(Self.message(error)) } }
    }

    private func trackDidChange(_ track: Track?) {
        updateHandoff(track)
        // The song's lyrics and the next one's, before anyone opens them.
        Task { for t in [track, core.beside().after] { if let t { _ = await lyrics(of: t) } } }
    }

    /// A song's lyrics once they were looked for: nil inside where it has none.
    @ObservationIgnored private(set) var lyrics: [String: Lyrics?] = [:]

    func lyrics(of track: Track) async -> Lyrics? {
        if let known = lyrics[track.id] { return known }
        let found = await core.lyrics(track: track)
        if lyrics.count >= 64 { lyrics.removeAll() }
        // None may only mean no network: it's looked for again the next time.
        if found != nil { lyrics[track.id] = found }
        return found
    }

    // MARK: Actions

    /// Plays a list as it's shown, from one of its rows on.
    func play(_ list: SongList, _ order: SongOrder = .own, at key: String? = nil, from: Item? = nil, shuffle: Bool = false) {
        Haptic.tick.play()
        ask { try await $0.play(list: list, order: order, key: key, from: from, shuffle: shuffle) }
    }

    func play(_ item: Item, shuffle: Bool = false) {
        Haptic.tick.play()
        ask { try await $0.playItem(id: item.id, shuffle: shuffle) }
    }

    func toggle() { Haptic.tick.play(); core.toggle() }
    /// Which way the last skip went, for the cover to come in from that side.
    @ObservationIgnored private(set) var wentBack = false

    func next() { Haptic.tick.play(); wentBack = false; core.next() }
    func previous() { Haptic.tick.play(); wentBack = true; core.previous() }

    /// Lyrics or the queue, from the Mac's bar and menus: beside the page where there's room, in the player otherwise.
    func toggle(_ mode: NowPlayingMode) {
        if showNowPlaying {
            nowPlayingMode = nowPlayingMode == mode ? .artwork : mode
        } else if roomBeside {
            beside = beside == mode ? nil : mode
        } else {
            nowPlayingMode = mode
            showNowPlaying = true
        }
    }

    /// What's open beside the Mac's page, and whether its window is wide enough for it.
    var beside: NowPlayingMode?
    @ObservationIgnored var roomBeside = false
    func seek(to ms: UInt32) { core.seek(ms: ms) }

    func setShuffle(_ on: Bool) {
        Haptic.tick.play()
        player.shuffle = on
        core.setShuffle(on: on)
    }

    /// Repeat is one thing here: this song, forever.
    func setRepeat(_ on: Bool) {
        Haptic.tick.play()
        player.repeat = on
        core.setRepeat(on: on)
    }

    /// Opens a page from anywhere, closing Now Playing first if it's up.
    func open(_ item: Item) {
        pendingNavigation = item
        #if os(iOS)
        // iPhone pushes the page straight away, under Now Playing as it closes.
        openRequested &+= 1
        #else
        if showNowPlaying {
            move(.move) { showNowPlaying = false }
        } else {
            openRequested &+= 1
        }
        #endif
    }

    func openArtist(of track: Track) {
        if let first = track.artists.first { return openArtist(first, source: track.source) }
        guard let id = track.artistId else { return }
        open(Item(id: id, kind: .artist, source: track.source, title: track.artist, subtitle: "Artist", art: nil, downloaded: false))
    }

    func openArtist(_ artist: ArtistCredit, source: Source) {
        open(Item(id: artist.id, kind: .artist, source: source, title: artist.name, subtitle: "Artist", art: nil, downloaded: false))
    }

    func openAlbum(of track: Track) {
        guard let id = track.albumId else { return }
        open(Item(id: id, kind: .album, source: track.source, title: track.album, subtitle: track.artist, art: track.art, downloaded: false))
    }

    /// Play with nothing on: goes on with what was played last.
    func playLast() {
        guard let last = home?.recents.first ?? home?.songs.first else { return }
        play(last)
    }

    func togglePin(_ item: Item) {
        Haptic.done.play()
        let on = !isPinned(item.id)
        ask { await $0.setPinned(item: item, pinned: on) }
    }

    /// Downloads a song, album or playlist to play offline, or removes the download.
    func setDownloaded(_ item: Item, _ on: Bool) {
        Haptic.tick.play()
        ask { core in
            // Downloading shows on the songs themselves, and on Library → Downloaded.
            if on { return try await core.download(songs: item.songs) }
            await core.removeDownload(songs: item.songs)
        }
    }

    #if os(macOS)
    /// Opens a Finder window with the song's file selected.
    func showInFinder(_ track: Track) {
        Task {
            guard let path = await core.filePath(track: track.id) else { return show("“\(track.title)” isn’t on this Mac") }
            NSWorkspace.shared.activateFileViewerSelecting([URL(fileURLWithPath: path)])
        }
    }
    #endif

    func playNext(_ songs: SongList) {
        Haptic.tick.play()
        ask { try await $0.playNext(songs: songs) }
    }

    func playLater(_ songs: SongList) {
        Haptic.tick.play()
        ask { try await $0.playLater(songs: songs) }
    }

    /// Current position, cheap enough to call every frame.
    func position() -> Double { Double(core.positionMs()) / 1000 }

    /// Pull to refresh: fetches the Spotify library now (no-op when signed out).
    func refreshSpotify() async {
        guard account.spotifyWeb else { return }
        do { try await core.refreshLibrary(force: true) } catch { show(Self.message(error)) }
    }

    /// True while a Spotify sign-in is under way (the core reports each step).
    var signingIn: Bool {
        switch account.signIn {
        case .approving, .connecting: true
        case .idle, .failed: false
        }
    }

    /// Signs in to Spotify: the core does whichever steps are still missing and reports them in `account.signIn`.
    func signInToSpotify(clientID: String?) async throws {
        guard !signingIn else { return }
        if let clientID { await core.setSpotifyClientId(id: clientID) }
        // Called off, it ends without an error and without a connection.
        do { try await core.spotifySignIn() } catch {
            throw Refused(Self.message(error))
        }
        if !core.account().spotifyPlayback { throw CancellationError() }
    }

    func signInToSoundCloud(token: String) {
        guard !soundCloudSigningIn else { return }
        soundCloudSigningIn = true
        soundCloudProblem = nil
        Task {
            do {
                try await core.soundcloudSignIn(token: token)
                Haptic.done.play()
            } catch {
                soundCloudProblem = Self.message(error)
                Haptic.no.play()
            }
            soundCloudSigningIn = false
        }
    }

    /// The core's own message rather than Swift's generic description of the error enum.
    static func message(_ error: Error) -> String {
        if case let CoreError.Failed(message) = error { return message }
        return error.localizedDescription
    }

    /// network-aza-stream://play?id=…[&shuffle=1|&track=<title>] · open?id=… · seek?ms=… · nowplaying?mode=lyrics|queue · beside?mode=lyrics|queue (Mac) · search?q=… · library?section=Uploads
    func handle(url: URL) {
        Task { await perform(url) }
    }

    /// Does what a deep link asks and returns once it's done: `play` once the song is
    /// playing, so a `seek` after it lands.
    func perform(_ url: URL) async {
        guard url.scheme == "network-aza-stream" else { return }
        await opened()
        guard isOpen else { return }
        let q = URLComponents(url: url, resolvingAgainstBaseURL: false)?.queryItems ?? []
        let value = { (name: String) in q.first { $0.name == name }?.value }
        switch url.host() {
        case "reset" where Self.isTesting:
            // UI tests share one launch; this puts the app back on Home, silent and with nothing open.
            core.pause()
            await core.spotifySignOut()
            Self.forgetChoices()
            showNowPlaying = false
            resetRequested &+= 1
        case "play":
            guard let id = value("id") else { return }
            let before = core.state().queueVersion
            do {
                if let title = value("track") {
                    // An album or playlist from one of its songs.
                    var rows = await core.rows(list: .of(id: id), order: .own, at: Array(0..<1024))
                    if rows.isEmpty {
                        try await core.page(id: id).refresh()
                        rows = await core.rows(list: .of(id: id), order: .own, at: Array(0..<1024))
                    }
                    guard let key = rows.first(where: { $0.track.title == title })?.key else { return }
                    try await core.play(list: .of(id: id), order: .own, key: key, from: await core.item(id: id), shuffle: false)
                } else {
                    try await core.playItem(id: id, shuffle: value("shuffle") == "1")
                }
            } catch { return show(Self.message(error)) }
            await until { let p = self.core.state(); return p.queueVersion != before && p.status == .playing }
        case "open":
            guard let id = value("id") else { return }
            pendingNavigation = await core.item(id: id)
                ?? Item(id: id, kind: Self.kind(of: id), source: Self.source(of: id), title: "", subtitle: "", art: nil, downloaded: false)
            openRequested &+= 1
        case "pin":
            guard let id = value("id") else { return }
            if await core.item(id: id) == nil { try? await core.page(id: id).refresh() }
            if let item = await core.item(id: id) { await core.setPinned(item: item, pinned: true) }
        case "seek":
            guard let ms = value("ms").flatMap(UInt32.init) else { return }
            seek(to: ms)
            await until { self.core.positionMs() >= ms }
        case "search":
            searchRequest = value("q") ?? ""
            showNowPlaying = false
        case "library":
            showNowPlaying = false
        case "settings":
            // `page=Spotify` opens that service's own page.
            settingsPath = value("page").map { [$0] } ?? []
            showNowPlaying = false
            showSettings = true
        case "newplaylist" where value("import") != nil:
            // `import=<link>` imports it straight away; `import=` alone asks for the link.
            guard let link = value("import"), !link.isEmpty else {
                newPlaylist = NewPlaylistRequest(importing: true)
                return
            }
            do {
                pendingNavigation = try await core.importFromLink(link: link, copies: [])
                openRequested &+= 1
            } catch { show(Self.message(error)) }
        case "newplaylist":
            // With a name, made straight away (with an album's or playlist's songs from `from`) and opened.
            let from = value("from")
            let songs = from.map { SongList.of(id: $0) }
            guard let name = value("name") else {
                newPlaylist = NewPlaylistRequest(songs: songs)
                return
            }
            let copies = (value("copies") ?? "").split(separator: ",").compactMap { c in [Service.spotify, .soundCloud].first { $0.title == c } }
            do {
                pendingNavigation = try await core.createPlaylist(name: name, copies: copies, songs: songs)
                openRequested &+= 1
            } catch { show(Self.message(error)) }
        case "beside":
            // The Mac's side panel: `mode=queue` or `lyrics`.
            beside = value("mode") == "lyrics" ? .lyrics : .queue
            if beside == .lyrics, let id = player.track?.id { await until { self.lyricsShown == id } }
        case "shot" where Self.isTesting:
            // What's on screen now, in a file; before it, a tap at x, y or a word typed.
            let number = { (n: String, d: Double) in value(n).flatMap(Double.init) ?? d }
            let (w, h) = (Int(number("w", 402)), Int(number("h", 874))), wide = value("wide") == "1"
            Stage.shared.shot(to: "/dev/null", width: w, height: h, wide: wide)
            if let x = value("x").flatMap(Float.init), let y = value("y").flatMap(Float.init) { let t = CACurrentMediaTime(); st_touch(0, x, y, t); st_touch(2, x, y, t + 0.05) }
            if let word = value("type") { az_text_changed(word) }
            if let key = value("key").flatMap(Int32.init) { _ = st_key(key) }
            await Stage.shared.run(number("wait", 1.2))
            for _ in 0..<3 { Stage.shared.shot(to: value("to") ?? "/dev/null", width: w, height: h, wide: wide); await Stage.shared.run(0.4) }
            Stage.shared.shot(to: value("to") ?? "/dev/null", width: w, height: h, wide: wide)
        case "nowplaying":
            nowPlayingMode = switch value("mode") { case "lyrics": .lyrics; case "queue": .queue; default: .artwork }
            showNowPlaying = true
            if nowPlayingMode == .lyrics, let id = player.track?.id {
                await until { self.lyricsShown == id }
            }
        default:
            break
        }
    }

    /// Checks every 50ms, for up to 10 seconds.
    private func until(_ done: @escaping () -> Bool) async {
        for _ in 0..<200 where !done() { try? await Task.sleep(for: .milliseconds(50)) }
    }

    /// `-url <deep link>` launch arguments, run in order once the library is scanned (handy
    /// from scripts and Xcode schemes). Under `-uiTesting` the app then writes `tmp/links-done`
    /// in its container, so a script can take its screenshot without guessing how long to wait.
    func handleLaunchArguments() {
        let args = ProcessInfo.processInfo.arguments
        let urls = args.indices.filter { args[$0] == "-url" && $0 + 1 < args.count }.compactMap { URL(string: args[$0 + 1]) }
        guard !urls.isEmpty else { return }
        let done = FileManager.default.temporaryDirectory.appendingPathComponent("links-done")
        try? FileManager.default.removeItem(at: done)
        Task {
            while await core.filesStatus().scanning { try? await Task.sleep(for: .milliseconds(64)) }
            for u in urls { await perform(u) }
            // Let the last screen settle into place.
            try? await Task.sleep(for: .milliseconds(600))
            // Where the song is, and when: recordings line their audio up with it.
            let clock = "\(core.positionMs()) \(Int(Date().timeIntervalSince1970 * 1000))"
            if Self.isTesting { FileManager.default.createFile(atPath: done.path, contents: Data(clock.utf8)) }
        }
    }

    /// The song whose lyrics the lyrics view has finished loading (found or not).
    var lyricsShown: String?

    /// Bumped when a deep link asks to open a page.
    var openRequested = 0

    /// A deep link's search: the Search tab shows it, then clears this.
    var searchRequest: String?

    /// Bumped when UI tests reset the app between tests.
    var resetRequested = 0

    static func source(of id: String) -> Source {
        if id.hasPrefix("local:") || id.hasPrefix("stream:") { return .local }
        if id.hasPrefix("soundcloud:") { return .soundCloud }
        return .spotify
    }

    static func kind(of id: String) -> ItemKind {
        if id.contains(":album:") { return .album }
        if id.contains(":artist:") { return .artist }
        if id.contains(":playlist:") { return .playlist }
        if id.contains(":show:") { return .show }
        return .track
    }

    // MARK: Handoff (Spotify songs only)

    private func updateHandoff(_ track: Track?) {
        guard let track, track.source == .spotify else {
            handoff?.invalidate()
            handoff = nil
            return
        }
        let activity = handoff ?? NSUserActivity(activityType: "network.aza.stream.playing")
        activity.title = "\(track.title) — \(track.artist)"
        activity.isEligibleForHandoff = true
        activity.needsSave = true
        activity.userInfo = handoffInfo()
        activity.becomeCurrent()
        handoff = activity
    }

    func handoffInfo() -> [String: Any] {
        var info: [String: Any] = ["position": core.positionMs()]
        if let t = player.track { info["track"] = t.id }
        if let c = player.contextTitle { info["contextTitle"] = c }
        return info
    }

    func continueActivity(_ activity: NSUserActivity) {
        guard let track = activity.userInfo?["track"] as? String else { return }
        let position = (activity.userInfo?["position"] as? NSNumber)?.uint32Value ?? 0
        Task {
            await opened()
            guard isOpen else { return }
            ask { try await $0.handOff(track: track, ms: position, context: nil) }
        }
    }
}

/// Receives what the core says on its own threads and hops to the main actor.
nonisolated final class Bridge: Listener, @unchecked Sendable {
    @MainActor weak var model: AppModel?
    private let keychain = StreamKeychain(service: "network.aza.stream")
    private let testing = ProcessInfo.processInfo.arguments.contains("-uiTesting")
    private var memory: [String: String] = [:]
    private let lock = NSLock()

    private func tell(_ what: @escaping @MainActor (AppModel) -> Void) {
        Task { @MainActor in if let model = self.model { what(model) } }
    }

    func playerChanged(state: PlayerState) { tell { $0.playerChanged(state) } }
    func accountChanged(state: AccountState) { tell { model in move { model.account = state } } }
    func downloadsChanged(status: DownloadStatus) { tell { $0.downloadsChanged(status) } }
    func filesChanged() { tell { $0.filesChanged() } }
    func signedOut() { Task { @MainActor in Account.shared.turnedAway() } }
    func settingsChanged() { tell { if $0.isOpen { $0.settingsChanged() } } }
    func message(text: String) { tell { $0.show(text) } }

    func openUrl(url: String) {
        guard let u = URL(string: url) else { return }
        tell { model in WebAuth.shared.open(u) { model.core.spotifyCancel() } }
    }

    func secret(key: String) -> String? {
        guard testing else { return keychain.get(key) }
        return lock.withLock { memory[key] }
    }

    func setSecret(key: String, value: String?) {
        guard testing else { return keychain.set(key, value) }
        lock.withLock { memory[key] = value }
    }
}

/// Where a song's download is.
enum DownloadState: Equatable { case none, waiting, downloading(Double), downloaded }

/// What a new playlist was asked for with: songs to start it with, or a link to bring one from.
struct NewPlaylistRequest { var songs: SongList?, importing = false }

/// What went wrong, in words for people.
struct Refused: LocalizedError {
    let errorDescription: String?
    init(_ text: String) { errorDescription = text }
}

extension Service {
    var title: String { switch self { case .files: "Your music"; case .spotify: "Spotify"; case .soundCloud: "SoundCloud" } }
}
