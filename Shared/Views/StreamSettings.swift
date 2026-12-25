import AzaUI
import StreamBindings
import SwiftUI

/// Stream's settings, as data: where music comes from, how it plays, and how it stands with the account. AzaUI draws them.
struct StreamSettings: View {
    @Environment(AppModel.self) private var model
    @Environment(Account.self) private var aza
    @State private var clientID = ""
    @State private var key = ""
    @State private var secret = ""
    #if os(macOS)
    @State private var folders: [String] = []
    @State private var downloads = ""
    #endif

    var body: some View {
        @Bindable var model = model
        let page = SettingsPage(sync: sync) {
            SettingGroup("Services", symbol: "square.stack", value: connected) {
                Setting.page("Your music", value: songs) { yourMusic }.picture(Image("Icon")).words("uploads", "files", "own")
                Setting.page("Spotify", value: spotifyValue) { spotify }.picture(Image("Spotify"))
                Setting.page("SoundCloud", value: value(.soundCloud, model.account.soundcloudUser ?? "On")) { soundCloud }.picture(Image("SoundCloud"))
                Setting.page("Last.fm", value: model.account.lastfmUser.map { model.preferences.scrobbling ? $0 : "Off" } ?? "Not connected") { lastfm }.picture(Image("LastFM")).words("scrobble")
            }
            SettingGroup("Playback", symbol: "play.circle", value: model.preferences.autoplay ? "Autoplay on" : "Autoplay off") {
                Setting.toggle("Normalise loudness", symbol: "speaker.wave.2", preference(\.normalization)).detail("Quiet and loud songs play alike").words("normalize", "volume")
                Setting.toggle("Autoplay similar songs", symbol: "infinity", preference(\.autoplay)).detail("Goes on when your music ends")
            }
            #if os(macOS)
            SettingGroup("Downloads", symbol: "arrow.down.circle", value: (downloads as NSString).lastPathComponent) {
                Setting.action("Change folder", symbol: "folder") { pickDownloads() }.detail((downloads as NSString).abbreviatingWithTildeInPath)
                Setting.action("Show in Finder", symbol: "macwindow") { showDownloads() }
            }
            #endif
        }
        .storage { storage }
        .signsOut {}
        .opens($model.settingsPath)
        page
            .onAppear {
                clientID = model.account.spotifyClientId ?? ""
                model.filesChanged()
            }
            #if os(macOS)
            .task {
                let f = await model.core.folders()
                (folders, downloads) = (f.music, f.downloads)
            }
            #endif
    }

    // MARK: Values

    private var songs: String? { model.files.flatMap { $0.songs > 0 ? Self.songs($0.songs) : nil } }
    private static func songs(_ n: UInt32) -> String { n == 1 ? "1 song" : "\(n.formatted()) songs" }

    private var connected: String {
        let names = [model.account.spotifyWeb ? "Spotify" : nil, model.account.soundcloudUser.map { _ in "SoundCloud" }, model.account.lastfmUser.map { _ in "Last.fm" }].compactMap { $0 }
        return names.isEmpty ? "Your music" : names.count == 1 ? names[0] : "\(names.count) connected"
    }
    private func value(_ s: Service, _ on: String) -> String { model.preferences.servicesOff.contains(s) ? "Off" : on }
    private var spotifyValue: String {
        let a = model.account
        return value(.spotify, model.signingIn ? "Signing in" : a.spotifyWeb ? (a.spotifyUser ?? (a.spotifyPremium ? "Premium" : "Free")) : "Not connected")
    }

    private func preference<V>(_ path: WritableKeyPath<Preferences, V>) -> Binding<V> {
        Binding { model.preferences[keyPath: path] } set: { new in
            var p = model.preferences
            p[keyPath: path] = new
            model.setPreferences(p)
        }
    }
    /// Off, a service stays signed in but leaves search, Library and playback.
    private func use(_ s: Service) -> Setting {
        .toggle("Use \(s.title)", Binding { !model.preferences.servicesOff.contains(s) } set: { on in
            var p = model.preferences
            p.servicesOff.removeAll { $0 == s }
            if !on { p.servicesOff.append(s) }
            model.setPreferences(p)
        }).detail("Off, you stay signed in")
    }

    // MARK: Services

    @SettingsBuilder private var yourMusic: [SettingGroup] {
        let f = model.files
        SettingGroup("In your account", note: "The music in your Mac’s folders goes to your account, and from there to all your devices.") {
            if !signedIn {
                Setting.status("Your music", "Sign in to have it everywhere")
            } else {
                Setting.status("From your other devices", f.map { Self.songs($0.songs) } ?? "", f == nil ? .working : .plain)
                if let f, f.downloaded > 0 { Setting.status("Downloaded here", Self.songs(f.downloaded)) }
                if let f { Setting.status("Storage", Format.bytes(f.used)) }
                if let f, f.toSend > 0, !f.full {
                    Setting.progress("Uploading \(Self.songs(f.toSend))", Double(f.used) / Double(max(1, f.used + f.bytesToSend)), note: "\(Format.bytes(f.used)) of \(Format.bytes(f.used + f.bytesToSend))").id("Uploading")
                }
            }
        }
    }

    @SettingsBuilder private var spotify: [SettingGroup] {
        let a = model.account
        if a.spotifyWeb {
            SettingGroup("Account") {
                use(.spotify)
                Setting.status("Account", a.spotifyUser ?? "Signed in")
                Setting.status("Plan", a.spotifyPremium ? "Premium" : "Free").detail(a.spotifyPremium ? nil : "Playing needs Premium")
                if a.spotifyPlayback, !model.signingIn {
                    Setting.status("Playback", "Connected")
                    Setting.action("Refresh library") { try await said { try await $0.refreshLibrary(force: true) } }
                }
            }
        } else {
            SettingGroup("Your Spotify app", note: "Made at developer.spotify.com, with the Web API on and http://127.0.0.1:8989/login as its redirect.") {
                Setting.text("Client ID", $clientID, prompt: "32 letters and digits", .code) { id in await model.core.setSpotifyClientId(id: id) }.enabled(!model.signingIn)
            }
        }
        if !(a.spotifyWeb && a.spotifyPlayback) || model.signingIn {
            let step = switch a.signIn { case let .approving(s): Int(s); case .connecting: 3; default: 0 }
            SettingGroup("Sign in") {
                Setting.status("Your account", "", a.spotifyWeb ? .done : step == 1 ? .working : .todo).detail(step == 1 && !a.spotifyWeb ? "Approve it in Spotify’s sheet" : "Your library and search")
                Setting.status("Playback", "", a.spotifyPlayback ? .done : step > 1 ? .working : .todo).detail(step == 2 ? "Approve it in Spotify’s sheet" : step == 3 ? "Connecting to Spotify" : "Needs Premium").id("Connect")
                Setting.action(a.spotifyWeb ? "Connect playback" : "Sign in with Spotify") { try await model.signInToSpotify(clientID: a.spotifyWeb ? nil : clientID) }
                    .id("spotify.signIn").enabled(a.spotifyWeb || !clientID.trimmingCharacters(in: .whitespaces).isEmpty)
                if model.signingIn { Setting.action("Cancel") { model.core.spotifyCancel() } }
            }
        }
        if a.spotifyWeb, !model.signingIn { signOut("Spotify") { await $0.spotifySignOut() } }
    }

    @SettingsBuilder private var soundCloud: [SettingGroup] {
        SettingGroup("Account", note: model.account.soundcloudUser == nil ? "Search and playing work without an account. With one, your likes and playlists are here too." : nil) {
            use(.soundCloud)
            if let user = model.account.soundcloudUser {
                Setting.status("Account", user)
            } else if model.soundCloudSigningIn {
                Setting.status("Account", "Signing in", .working)
            } else {
                Setting.page("Sign in to SoundCloud", view: { SoundCloudSignIn() }).problem(model.soundCloudProblem)
            }
        }
        if model.account.soundcloudUser != nil { signOut("SoundCloud") { await $0.soundcloudSignOut() } }
    }

    @SettingsBuilder private var lastfm: [SettingGroup] {
        if let user = model.account.lastfmUser {
            SettingGroup("Account") {
                Setting.toggle("Scrobble to Last.fm", preference(\.scrobbling)).detail("What you play is added to your Last.fm")
                Setting.status("Account", user)
            }
            signOut("Last.fm") { await $0.lastfmSignOut() }
        } else {
            SettingGroup("Account", note: model.account.lastfmKey ? nil : "The key and secret of your own API account, from last.fm/api.") {
                if !model.account.lastfmKey {
                    Setting.text("API key", $key, prompt: "32 letters and digits", .code)
                    Setting.text("Shared secret", $secret, .secret)
                }
                Setting.action("Sign in to Last.fm") {
                    let (key, secret) = (key, secret)
                    try await said { core in
                        if !key.isEmpty { await core.setLastfmKey(key: key, secret: secret) }
                        try await core.lastfmSignIn()
                    }
                }
                .enabled(model.account.lastfmKey || !(key.isEmpty || secret.isEmpty))
            }
        }
    }

    private func signOut(_ name: String, _ leave: @escaping (StreamCore) async throws -> Void) -> SettingGroup {
        SettingGroup { Setting.action("Sign out of \(name)", red: true, asks: .init("Sign out of \(name)?", yes: "Sign out")) { try await said(leave) } }
    }

    /// Asks the core, and passes on what it says is wrong in its own words.
    private func said(_ what: (StreamCore) async throws -> Void) async throws {
        do { try await what(model.core) } catch { throw Refused(AppModel.message(error)) }
    }

    // MARK: Sync and storage

    private var signedIn: Bool { aza.profile != nil }

    private var sync: SyncStatus {
        guard let f = model.files else { return SyncStatus(model.online ? .syncing : .offline) }
        let state: SyncStatus.State = f.full ? .full : f.problem.map { .problem($0) } ?? (!model.online ? .offline : f.toSend > 0 ? .syncing : .done(nil))
        return SyncStatus(state, waiting: Int(f.toSend), inAccount: Int64(f.used))
    }

    @SettingsBuilder private var storage: [Setting] {
        if let lost = model.files?.lost, !lost.isEmpty {
            Setting.status(lost.count == 1 ? "1 song wasn’t sent: its file is gone" : "\(lost.count) songs weren’t sent: their files are gone", symbol: "exclamationmark.icloud")
                .detail(lost.prefix(8).joined(separator: "\n") + (lost.count > 8 ? "\nand \(lost.count - 8) more" : "")).id("lost")
        }
        #if os(macOS)
        Setting.list("Music folders", Binding { folders } set: { watch($0) }, prompt: "Add a folder") { path in
            var folder: ObjCBool = false
            let full = (path as NSString).expandingTildeInPath
            return FileManager.default.fileExists(atPath: full, isDirectory: &folder) && folder.boolValue ? full : nil
        }
        Setting.action("Choose a music folder", symbol: "folder.badge.plus") { pickMusic() }
        #endif
    }

    #if os(macOS)
    private func watch(_ new: [String]) {
        folders = new
        model.ask { await $0.setMusicFolders(folders: new) }
        FolderWatcher.shared.watch(new)
    }

    private func pickMusic() {
        let panel = NSOpenPanel()
        (panel.canChooseDirectories, panel.canChooseFiles, panel.allowsMultipleSelection) = (true, false, true)
        guard panel.runModal() == .OK else { return }
        watch(folders + panel.urls.map(\.path).filter { !folders.contains($0) })
    }

    private func pickDownloads() {
        let panel = NSOpenPanel()
        (panel.canChooseDirectories, panel.canChooseFiles, panel.canCreateDirectories, panel.prompt) = (true, false, true, "Choose")
        panel.directoryURL = URL(fileURLWithPath: downloads).deletingLastPathComponent()
        guard panel.runModal() == .OK, let url = panel.url, url.path != downloads else { return }
        downloads = url.path
        model.ask { await $0.setDownloadsFolder(folder: url.path) }
    }

    private func showDownloads() {
        let url = URL(fileURLWithPath: downloads, isDirectory: true)
        try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        NSWorkspace.shared.activateFileViewerSelecting([url])
    }
    #endif
}

/// What went wrong, in words for people.
struct Refused: LocalizedError {
    let errorDescription: String?
    init(_ text: String) { errorDescription = text }
}
