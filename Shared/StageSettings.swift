import AzaUI
import StreamBindings
import SwiftUI

/// Stream's settings, as rows for the menu in the engine.
extension Stage {
    func opened(settings page: String) {
        settings.removeAll { $0 == page }
        settings.append(page)
        if page == "Your music" || page.isEmpty { model_.filesChanged() }
        if page == "Spotify" { drafts["client"] = model_.account.spotifyClientId ?? "" }
        #if os(macOS)
        Task {
            let f = await model_.core.folders()
            (folders, downloads) = (f.music, f.downloads)
            sendSettings()
            wake()
        }
        #endif
        sendSettings()
    }

    private var model_: AppModel { .shared }

    func sendSettings() {
        for page in settings {
            let w = Words(), all = rows(page)
            let v = all.map { r in
                AzRow(kind: r.kind, id: w(r.id), title: w(r.title), value: w(r.value), detail: w(""), art: w(r.art), on: r.on, off: r.off, red: r.red, busy: r.busy, progress: r.progress, icon: r.icon)
            }
            withExtendedLifetime(w) { page.withCString { p in v.withUnsafeBufferPointer { az_menu_rows(p, $0.baseAddress, Int32($0.count)) } } }
        }
        wake()
    }

    private struct Row {
        var kind: AzRowKind, id = "", title = "", value = "", art = "", on = false, off = false, red = false, busy = false, progress: Float = 0, icon = AzIcon(0)
        static let gap = Row(kind: AZ_ROW_HEAD)
        static func page(_ title: String, _ value: String = "", _ icon: AzIcon = AzIcon(0), id: String? = nil) -> Row { Row(kind: AZ_ROW_PAGE, id: id ?? title, title: title, value: value, icon: icon) }
        static func toggle(_ id: String, _ title: String, _ on: Bool, _ icon: AzIcon = AzIcon(0)) -> Row { Row(kind: AZ_ROW_TOGGLE, id: id, title: title, on: on, icon: icon) }
        static func value(_ title: String, _ value: String, busy: Bool = false) -> Row { Row(kind: AZ_ROW_VALUE, id: title, title: title, value: value, busy: busy) }
        static func action(_ id: String, _ title: String, red: Bool = false, off: Bool = false, busy: Bool = false) -> Row { Row(kind: AZ_ROW_ACTION, id: id, title: title, off: off, red: red, busy: busy) }
    }

    private func on(_ s: Service) -> Bool { !model_.preferences.servicesOff.contains(s) }

    private func rows(_ page: String) -> [Row] {
        let model = model_, a = model.account, p = model.preferences, me = Account.shared, f = model.files
        switch page {
        case "":
            var r = [Row(kind: AZ_ROW_PROFILE, id: "account", title: me.profile?.name ?? "Sign in", value: me.profile?.handle.map { "@\($0)" } ?? "", art: me.profile == nil ? "" : "me"), .gap,
                     .page("Spotify", !on(.spotify) ? "Off" : a.spotifyWeb ? a.spotifyUser ?? "On" : "", AZ_WAVE), .page("SoundCloud", !on(.soundCloud) ? "Off" : a.soundcloudUser ?? "", AZ_PODCAST), .page("Last.fm", a.lastfmUser ?? "", AZ_CLOCK), .gap,
                     .toggle("loudness", "Normalise loudness", p.normalization, AZ_LOUD), .toggle("autoplay", "Autoplay similar songs", p.autoplay, AZ_REPEAT), .gap]
            #if os(macOS)
            r += [.page("Music folders", folders.isEmpty ? "" : "\(folders.count)", AZ_SHELF), .page("Downloads", (downloads as NSString).lastPathComponent, AZ_SAVE), .gap]
            #endif
            if let f, f.toSend > 0, !f.full { r.append(Row(kind: AZ_ROW_PROGRESS, id: "sending", title: "Uploading \(f.toSend.formatted())", value: "\(Format.bytes(f.used)) of \(Format.bytes(f.used + f.bytesToSend))", progress: Float(f.used) / Float(max(1, f.used + f.bytesToSend)))) }
            if let f, f.used > 0 || f.songs > 0 { r.append(.value("Your files", "\(f.songs.formatted()) songs · \(Format.bytes(f.used))")) }
            if let problem = f?.problem { r.append(.value("Sync", problem)) } else if f?.full == true { r.append(.value("Sync", "Account full")) }
            if (f?.songs ?? 0) > 0 { r.append(.action("uploads", "Uploads")) }
            if (f?.downloaded ?? 0) > 0 { r.append(.action("downloaded", "Downloaded")) }
            r += [.page("Import playlist", "", AZ_PLUS, id: "import")]
            return r
        case "account":
            guard let profile = me.profile else { return [.gap, .action("signin", "Sign in with aza", busy: me.state == .asking(qr: nil))] }
            return [.gap, .value("Name", profile.name), .value("Handle", profile.handle.map { "@\($0)" } ?? ""), .value("ID", profile.shortID ?? ""), .gap, .action("signout", "Sign out", red: true)]
        case "Spotify":
            var r: [Row] = [.gap]
            if a.spotifyWeb { r += [.toggle("spotify", "Use Spotify", on(.spotify)), .value("Account", a.spotifyUser ?? ""), .value("Plan", a.spotifyPremium ? "Premium" : "Free")] }
            else { r += [Row(kind: AZ_ROW_TEXT, id: "client", title: "Client ID", value: drafts["client"] ?? "", off: model.signingIn)] }
            r.append(.gap)
            if model.signingIn { r += [.value("Signing in", "", busy: true), .action("spotify.cancel", "Cancel")] }
            else if !a.spotifyWeb || !a.spotifyPlayback { r.append(.action("spotify.signin", a.spotifyWeb ? "Connect playback" : "Sign in", off: !a.spotifyWeb && (drafts["client"] ?? "").trimmingCharacters(in: .whitespaces).isEmpty)) }
            else { r.append(.action("spotify.refresh", "Refresh library")) }
            if a.spotifyWeb, !model.signingIn { r += [.gap, .action("spotify.signout", "Sign out", red: true)] }
            return r
        case "SoundCloud":
            var r: [Row] = [.gap, .toggle("soundcloud", "Use SoundCloud", on(.soundCloud))]
            if let user = a.soundcloudUser { r += [.value("Account", user), .gap, .action("soundcloud.signout", "Sign out", red: true)] }
            else { r += [.gap, .action("soundcloud.signin", "Sign in", busy: model.soundCloudSigningIn)] }
            return r
        case "Last.fm":
            if let user = a.lastfmUser { return [.gap, .toggle("scrobble", "Scrobble", p.scrobbling), .value("Account", user), .gap, .action("lastfm.signout", "Sign out", red: true)] }
            var r: [Row] = [.gap]
            if !a.lastfmKey { r += [Row(kind: AZ_ROW_TEXT, id: "key", title: "API key", value: drafts["key"] ?? ""), Row(kind: AZ_ROW_SECRET, id: "secret", title: "Shared secret", value: drafts["secret"] ?? ""), .gap] }
            return r + [.action("lastfm.signin", "Sign in", off: !a.lastfmKey && ((drafts["key"] ?? "").isEmpty || (drafts["secret"] ?? "").isEmpty))]
        #if os(macOS)
        case "Music folders": return [.gap] + folders.map { .action("folder \($0)", ($0 as NSString).abbreviatingWithTildeInPath, red: true) } + [.gap, .action("folders.add", "Add folder")]
        case "Downloads": return [.gap, .value("Folder", (downloads as NSString).abbreviatingWithTildeInPath), .action("downloads.move", "Change folder"), .action("downloads.show", "Show in Finder")]
        #endif
        case "new": return [.gap, Row(kind: AZ_ROW_TEXT, id: "name", title: "Name", value: drafts["name"] ?? ""), .gap, .action("create", "Create", off: (drafts["name"] ?? "").trimmingCharacters(in: .whitespaces).isEmpty)]
        case "import": return [.gap, Row(kind: AZ_ROW_TEXT, id: "link", title: "Link", value: drafts["link"] ?? ""), .gap, .action("bring", "Import", off: (drafts["link"] ?? "").isEmpty)]
        case let p where p.hasPrefix("rename "): return [.gap, Row(kind: AZ_ROW_TEXT, id: "name", title: "Name", value: drafts["name"] ?? ""), .gap, .action("rename", "Rename", off: (drafts["name"] ?? "").trimmingCharacters(in: .whitespaces).isEmpty)]
        default: return []
        }
    }

    /// A field was left, or return pressed.
    func done(_ field: String) {
        if field == "client", let id = drafts["client"] { Task { await model_.core.setSpotifyClientId(id: id.trimmingCharacters(in: .whitespaces)) } }
        sendSettings()
    }

    private func use(_ s: Service, _ on: Bool) {
        var p = model_.preferences
        p.servicesOff.removeAll { $0 == s }
        if !on { p.servicesOff.append(s) }
        model_.setPreferences(p)
    }

    func did(_ page: String, _ row: String, _ on: Bool, _ text: String) {
        let model = model_
        var p = model.preferences
        switch row {
        case "loudness": p.normalization = on; model.setPreferences(p)
        case "autoplay": p.autoplay = on; model.setPreferences(p)
        case "scrobble": p.scrobbling = on; model.setPreferences(p)
        case "spotify": use(.spotify, on)
        case "soundcloud": use(.soundCloud, on)
        case "signin": Task { await Account.shared.signIn(label: nil) { await Self.open($0) } }
        case "signout": Account.shared.signOut(); az_menu_close()
        case "spotify.signin": Task { do { try await model.signInToSpotify(clientID: model.account.spotifyWeb ? nil : drafts["client"]) } catch is CancellationError {} catch { model.show(error.localizedDescription) } }
        case "spotify.cancel": model.core.spotifyCancel()
        case "spotify.refresh": model.ask { try await $0.refreshLibrary(force: true) }
        case "spotify.signout": model.ask { await $0.spotifySignOut() }
        case "soundcloud.signin": model.soundCloudAsks = true
        case "soundcloud.signout": model.ask { await $0.soundcloudSignOut() }
        case "lastfm.signin":
            let (key, secret) = (drafts["key"] ?? "", drafts["secret"] ?? "")
            model.ask { core in if !key.isEmpty { await core.setLastfmKey(key: key, secret: secret) }; try await core.lastfmSignIn() }
        case "uploads": show(list: Self.uploads)
        case "downloaded": show(list: Self.downloaded)
        case "lastfm.signout": model.ask { await $0.lastfmSignOut() }
        case "create":
            let (name, songs) = (drafts["name"] ?? "", adding)
            adding = nil
            az_menu_close()
            model.ask { core in let i = try await core.createPlaylist(name: name, copies: [], songs: songs); if songs == nil { self.show(i) } }
        case "rename":
            let (name, id) = (drafts["name"] ?? "", String(page.dropFirst("rename ".count)))
            az_menu_close()
            model.ask { await $0.rename(playlist: id, name: name) }
        case "bring":
            let link = drafts["link"] ?? ""
            drafts["link"] = ""
            az_menu_close()
            model.ask { self.show(try await $0.importFromLink(link: link, copies: [])) }
        #if os(macOS)
        case "folders.add":
            let panel = NSOpenPanel()
            (panel.canChooseDirectories, panel.canChooseFiles, panel.allowsMultipleSelection) = (true, false, true)
            if panel.runModal() == .OK { watch(folders + panel.urls.map(\.path).filter { !folders.contains($0) }) }
        case "downloads.move":
            let panel = NSOpenPanel()
            (panel.canChooseDirectories, panel.canChooseFiles, panel.canCreateDirectories) = (true, false, true)
            if panel.runModal() == .OK, let url = panel.url, url.path != downloads { downloads = url.path; model.ask { await $0.setDownloadsFolder(folder: url.path) } }
        case "downloads.show":
            let url = URL(fileURLWithPath: downloads, isDirectory: true)
            try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
            NSWorkspace.shared.activateFileViewerSelecting([url])
        case let r where r.hasPrefix("folder "): watch(folders.filter { "folder \($0)" != r })
        #endif
        default: break
        }
        sendSettings()
    }

    #if os(macOS)
    private func watch(_ new: [String]) {
        folders = new
        model_.ask { await $0.setMusicFolders(folders: new) }
        FolderWatcher.shared.watch(new)
    }
    private static func open(_ url: URL) async -> Bool { NSWorkspace.shared.open(url) }
    #else
    private static func open(_ url: URL) async -> Bool { await UIApplication.shared.open(url) }
    #endif
}
