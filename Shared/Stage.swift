import AzaMedia
import AzaUI
import QuartzCore
import StreamBindings
import SwiftUI

/// Between the interface, which is C (`ui/stream.c`), and the model: gives it what the library says, does what it asks for.
final class Stage {
    static let shared = Stage()
    private let model = AppModel.shared
    /// Draws again, from a standstill if need be.
    var wake: () -> Void = {}
    private(set) var gpu: OpaquePointer?
    let device = MTLCreateSystemDefaultDevice()!
    private var pages: [String: Open] = [:]
    private var lists = (playlists: Listed<Item>(), albums: Listed<Item>(), uploaded: Listed<Item>())
    private var shelf: [Item] = [], found: [Item] = []
    /// The covers of what was added to a playlist last, and for which of its versions that was looked up.
    private var behind: [String: [String]] = [:]
    private var searching: Task<Void, Never>?
    private var acts: [String: () -> Void] = [:]
    var settings: [String] = []
    var drafts: [String: String] = [:]
    /// The Mac's folders, as the settings show them.
    var folders: [String] = [], downloads = ""
    private var ticking: Timer?
    private var seen = (open: 0, reset: 0)

    // MARK: Start

    func start() {
        guard gpu == nil else { return }
        let home = Bundle.main.resourceURL!
        let font = try! Data(contentsOf: home.appending(path: "SF.ttf")) as NSData, room = try! Data(contentsOf: home.appending(path: "studio.room")) as NSData
        // Read for as long as the app runs.
        _ = Unmanaged.passRetained(font)
        az_init(font.bytes, font.length, room.bytes.assumingMemoryBound(to: Float.self))
        az_system_letters()
        gpu = az_gpu(device, home.path + "/", AzRoom(covers: 20, thumbs: Int32(AZ_THUMBS), wood: false))
        az_gpu_room(gpu, room.bytes + 144)
        st_connect({ what, id, n, v in
            let id = String(cString: id!)
            MainActor.assumeIsolated { Stage.shared.asked(StAsk(UInt32(what)), id, Int(n), v) }
        }, { art, layer, pixels in
            let art = String(cString: art!)
            MainActor.assumeIsolated { Stage.shared.picture(art, Int(layer), Int(pixels)) }
        }, { page in
            let page = String(cString: page!)
            MainActor.assumeIsolated { Stage.shared.opened(settings: page) }
        }, { page, row, on, text in
            let (page, row, text) = (String(cString: page!), String(cString: row!), String(cString: text!))
            MainActor.assumeIsolated { Stage.shared.did(page, row, on, text) }
        })
        Task {
            await model.opened()
            guard model.isOpen else { return st_say(model.cannotOpen ?? "Couldn’t open the library") }
            library()
        }
    }

    /// The library is open: follows all of it.
    private func library() {
        let core = model.core!
        for (list, shelf) in [(lists.playlists, Shelf.playlists), (lists.albums, .albums), (lists.uploaded, .uploadedAlbums)] {
            list.follow(near: { Near(core.placedItems(shelf: shelf, find: "")) }) { await core.shelf(shelf: shelf, find: "") }
        }
        follow { self.sendWall() }
        follow { self.sendPlayer() }
        follow { self.sendMe() }
        follow { self.sendSettings() }
        follow { self.linked() }
    }

    /// Does it now, and again whenever anything it read has changed.
    private func follow(while alive: @escaping @MainActor () -> Bool = { true }, _ what: @escaping @MainActor () -> Void) {
        guard alive() else { return }
        withObservationTracking { what() } onChange: { Task { @MainActor in self.follow(while: alive, what) } }
        wake()
    }

    // MARK: The library

    /// What's pinned, then what was played last, then every playlist and album, once each.
    private func sendWall() {
        guard model.isOpen else { return }
        let all = { (l: Listed<Item>) in (0..<(l.total ?? 0)).compactMap { l[$0] } }
        let kinds: Set<ItemKind> = [.album, .playlist]
        let (playlists, albums) = (all(lists.playlists), all(lists.albums) + all(lists.uploaded))
        var rest: [Item] = []
        for i in 0..<max(playlists.count, albums.count) { rest += [i < playlists.count ? playlists[i] : nil, i < albums.count ? albums[i] : nil].compactMap { $0 } }
        var known: Set<String> = []
        shelf = ((model.home?.pins ?? []) + (model.home?.recents ?? [])).filter { kinds.contains($0.kind) } + rest
        shelf = shelf.filter { known.insert($0.id).inserted }
        put(shelf) { st_wall($0, $1) }
        for item in shelf where item.kind == .playlist && behind[item.id] == nil { look(behind: item) }
    }

    private func look(behind item: Item) {
        behind[item.id] = []
        Task {
            var arts: [String] = []
            for row in await model.core.rows(list: .of(id: item.id), order: SongOrder(sort: .own, reversed: true, find: ""), at: Array(0..<64)) {
                if let art = row.track.art, !art.isEmpty, art != item.art, !arts.contains(art) { arts.append(art) }
                if arts.count == (item.art?.isEmpty ?? true ? 4 : 3) { break }
            }
            guard !arts.isEmpty else { return }
            behind[item.id] = arts
            put(shelf) { st_wall($0, $1) }
            wake()
        }
    }

    private func put(_ items: [Item], _ give: (UnsafePointer<StItem>?, Int32) -> Void) {
        let w = Words()
        let v = items.map { i in
            // One without a cover of its own wears its newest album's.
            var b = behind[i.id] ?? [], art = i.art
            if art?.isEmpty ?? true, !b.isEmpty { art = b.removeFirst() }
            // Search says what a thing is before whose it is; here the interface does.
            let by = ["Song", "Album", "Playlist", "Artist", "Podcast"].first { i.subtitle == $0 || i.subtitle.hasPrefix($0 + " · ") }.map { String(i.subtitle.dropFirst($0.count).drop { " ·".contains($0) }) } ?? i.subtitle
            return StItem(id: w(i.id), title: w(i.title), by: w(by), art: w(art), behind: (w(b.first), w(b.dropFirst().first), w(b.dropFirst(2).first)), kind: Int32(Self.kind(i.kind).rawValue))
        }
        withExtendedLifetime(w) { v.withUnsafeBufferPointer { give($0.baseAddress, Int32($0.count)) } }
    }

    private static func kind(_ k: ItemKind) -> StKind {
        switch k { case .track: ST_SONG; case .album: ST_ALBUM; case .artist: ST_ARTIST; case .playlist: ST_PLAYLIST; case .show: ST_SHOW }
    }

    private func item(_ id: String) -> Item? {
        shelf.first { $0.id == id } ?? found.first { $0.id == id } ?? pages[id]?.page?.item ?? pages.values.lazy.compactMap { $0.page?.releases.first { $0.item.id == id }?.item }.first
    }

    // MARK: What plays

    private func sendPlayer() {
        guard model.isOpen else { return }
        let p = model.player, w = Words(), t = p.track
        let status: Int32 = t == nil || p.status == .stopped && p.positionMs == 0 && t == nil ? 0 : p.status == .playing ? 1 : 2
        var s = StPlayer(id: w(t?.id), title: w(t?.title), by: w(t?.artist), art: w(t?.art), context: w(p.contextTitle ?? t?.album), status: status,
                         seconds: Float(model.core.positionMs()) / 1000, total: Float(t?.durationMs ?? 0) / 1000, at: CACurrentMediaTime(), shuffle: p.shuffle, repeat: p.repeat, waiting: p.waiting)
        withExtendedLifetime(w) { st_playing(&s) }
        // The bar's line moves twice a second; nothing else wakes the screen for it.
        ticking?.invalidate()
        ticking = nil
        guard p.status == .playing else { return }
        ticking = .scheduledTimer(withTimeInterval: 0.5, repeats: true) { _ in MainActor.assumeIsolated { Stage.shared.wake() } }
        ticking?.tolerance = 0.125
    }

    private func sendMe() {
        let a = Account.shared
        let art = a.picture == nil ? a.profile?.picture?.absoluteString : "me \(a.picture!.hashValue)"
        (art ?? "").withCString { st_me($0, a.profile != nil) }
    }

    private func queue() {
        let q = model.core.queue()
        queued = q.upNext + q.context + q.autoplay
        songs(queued.prefix(256).map { (String($0.key), $0.track) }) { st_queue($0, $1) }
    }
    private var queued: [QueueEntry] = []

    private func songs(_ rows: [(key: String, track: Track)?], _ give: (UnsafePointer<StSong>?, Int32) -> Void) {
        let w = Words()
        let v = rows.map { r in
            guard let t = r?.track else { return StSong(key: w(""), id: w(""), title: w(""), by: w(""), art: w(""), seconds: 0, here: false, coming: 0) }
            var coming: Float = 0, here = t.downloaded
            switch model.downloadState(t.id, downloaded: t.downloaded) { case let .downloading(p): coming = max(0.04, Float(p)); case .waiting: coming = 0.01; case .downloaded: here = true; default: break }
            return StSong(key: w(r!.key), id: w(t.id), title: w(t.title), by: w(t.artist), art: w(t.art), seconds: Int32(t.durationMs / 1000), here: here, coming: coming)
        }
        withExtendedLifetime(w) { v.withUnsafeBufferPointer { give($0.baseAddress, Int32($0.count)) } }
    }

    private func lyrics() {
        guard let track = model.player.track else { return }
        Task {
            let l = await model.lyrics(of: track), w = Words()
            let v = (l?.lines ?? []).map { StLine(at: Float($0.startMs ?? 0) / 1000, text: w($0.text)) }
            withExtendedLifetime(w) { track.id.withCString { id in v.withUnsafeBufferPointer { st_lyrics(id, $0.baseAddress, Int32($0.count), l.map { $0.sync != .unsynced } ?? false) } } }
            model.lyricsShown = track.id
            wake()
        }
    }

    // MARK: Pages

    /// A page that's open: its songs, followed, and what's known of it.
    private final class Open {
        let id: String, songs = Listed<SongRow>()
        var page: Page?, task: Task<Void, Never>?, uses = 1
        init(_ id: String) { self.id = id }
    }

    /// Lists that are nobody's album or playlist open as pages too.
    static let uploads = "list:uploads", downloaded = "list:downloaded"
    private func list(_ id: String) -> SongList { id == Self.uploads ? .uploads : id == Self.downloaded ? .downloaded : .of(id: id) }
    private func from(_ id: String) -> Item? { pages[id]?.page?.item ?? item(id) }

    private func open(_ id: String) {
        if let p = pages[id] { p.uses += 1; return send(p) }
        let p = Open(id), core = model.core!
        pages[id] = p
        let list = list(id)
        p.songs.follow(near: { Near(core.placedSongs(list: list, order: .own)) }) { await core.songs(list: list, order: .own) }
        guard case .of = list else { return follow(while: { [weak self] in self?.pages[id] === p }) { self.send(p) } }
        p.page = model.page(id)
        p.task = Task { [model] in
            let feed = await core.page(id: id)
            Task { do { try await feed.refresh() } catch { if p.page == nil { model.show(AppModel.message(error)) } } }
            while !Task.isCancelled, let new = try? await feed.next() {
                (model.pages[id], p.page) = (new, new)
                self.send(p)
            }
        }
        follow(while: { [weak self] in self?.pages[id] === p }) { self.send(p) }
    }

    private func close(_ id: String) {
        guard let p = pages[id] else { return }
        p.uses -= 1
        if p.uses == 0 { p.task?.cancel(); pages[id] = nil }
    }

    private func send(_ p: Open) {
        guard pages[p.id] === p else { return }
        _ = (p.songs.total, p.songs[0], model.downloads)
        guard let page = p.page else {
            guard p.id == Self.uploads || p.id == Self.downloaded, let n = p.songs.total else { return }
            let w = Words()
            var s = StPage(id: w(p.id), title: w(p.id == Self.uploads ? "Uploads" : "Downloaded"), detail: w(n == 1 ? "1 song" : "\(n.formatted()) songs"), art: w(p.songs[0]?.track.art), kind: Int32(ST_PLAYLIST.rawValue), songs: Int32(n), saved: false, can_save: false, pinned: false, can_download: false, here: false, coming: false, more: 0)
            withExtendedLifetime(w) { st_page(&s) }
            p.id.withCString { st_rows_changed($0) }
            return wake()
        }
        let w = Words(), item = page.item, own = item.isOwnPlaylist, n = item.kind == .show ? page.episodes.count : p.songs.total ?? Int(page.songs)
        let detail = [page.by?.name, page.detail].compactMap { $0 }.filter { !$0.isEmpty }.joined(separator: " · ")
        var s = StPage(id: w(p.id), title: w(item.title), detail: w(detail), art: w(item.art), kind: Int32(Self.kind(item.kind).rawValue), songs: Int32(n), saved: page.saved, can_save: !own && item.source != .local,
                       pinned: model.isPinned(item.id), can_download: page.canDownload > page.downloaded, here: page.downloaded > 0 && page.canDownload <= page.downloaded, coming: page.coming > 0, more: Int32(page.releases.count))
        withExtendedLifetime(w) { st_page(&s) }
        p.id.withCString { id in
            st_rows_changed(id)
            put(page.releases.map { r in var i = r.item; i.subtitle = String(r.date.prefix(4)); return i }) { st_more(id, $0, $1) }
        }
        wake()
    }

    private func row(_ p: Open, _ i: Int) -> (key: String, track: Track)? {
        if p.page?.item.kind == .show { let e = p.page!.episodes; return e.indices.contains(i) ? (e[i].track.id, e[i].track) : nil }
        return p.songs[i].map { ($0.key, $0.track) }
    }

    private func rows(_ id: String, _ from: Int, _ count: Int) {
        guard let p = pages[id] else { return }
        let n = p.page?.item.kind == .show ? p.page!.episodes.count : p.songs.total ?? 0
        guard from < n else { return }
        p.songs.appear(min(n - 1, from + count / 2))
        songs((from..<min(n, from + count)).map { row(p, $0) }) { v, k in id.withCString { st_rows($0, Int32(from), v, k) } }
    }

    // MARK: Search: what's here at once, then all of Spotify and SoundCloud

    private func search(_ query: String) {
        searching?.cancel()
        let q = query.trimmingCharacters(in: .whitespaces)
        let show = { (items: [Item], all: Bool) in self.found = items; self.put(items) { v, n in query.withCString { st_found($0, v, n, all) } }; self.wake() }
        guard !q.isEmpty else { return show([], true) }
        searching = Task {
            let here = await model.core.searchLibrary(query: q, filter: .all)
            guard !Task.isCancelled else { return }
            // What was found stays while it still fits: another letter takes rows away, it doesn't bring them all again.
            let words = q.lowercased().split(separator: " "), known = Set(here.map(\.id))
            let still = found.filter { i in let text = "\(i.title) \(i.subtitle)".lowercased(); return !known.contains(i.id) && words.allSatisfy { text.contains($0) } }
            show(here + still, false)
            try? await Task.sleep(for: .milliseconds(220))
            guard !Task.isCancelled else { return }
            let all = await model.core.search(query: q, filter: .all)
            guard !Task.isCancelled else { return }
            show(all.items, true)
            if all.items.isEmpty, let p = all.problems.first { model.show(p.message) }
        }
    }

    // MARK: What it asks for

    private func asked(_ what: StAsk, _ id: String, _ n: Int, _ v: Float) {
        switch what {
        case ST_OPEN: if model.isOpen { open(id) }
        case ST_CLOSED: close(id)
        case ST_ROWS: rows(id, n, Int(v))
        case ST_PLAY_ROW:
            guard let p = pages[id], let r = row(p, n) else { return }
            if model.player.track?.id == r.track.id, model.player.contextId == id { return model.toggle() }
            if p.page?.item.kind == .show { model.play(.these(ids: [r.track.id]), from: p.page?.item) } else { model.play(list(id), at: r.key, from: p.page?.item) }
        case ST_PLAY_PAGE:
            if n == 0, model.player.contextId == id, model.player.track != nil { return model.toggle() }
            if case .of = list(id) {} else { return model.play(list(id), shuffle: n == 1) }
            guard let i = from(id) else { return }
            if i.kind == .show { model.play(i) } else { model.play(.of(id: id), from: i, shuffle: n == 1) }
        case ST_PLAY_ITEM:
            guard let i = item(id) else { return }
            model.play(i)
            model.ask { await $0.pick(item: i) }
        case ST_TOGGLE: model.player.track == nil ? model.playLast() : model.toggle()
        case ST_NEXT: model.next()
        case ST_PREVIOUS: model.previous()
        case ST_SEEK: model.seek(to: UInt32(max(0, n)))
        case ST_SHUFFLE: model.setShuffle(n == 1)
        case ST_REPEAT: model.setRepeat(n == 1)
        case ST_SAVE: model.ask { try await $0.setSaved(id: id, saved: n == 1) }
        case ST_PIN: if let i = from(id) { model.togglePin(i) }
        case ST_DOWNLOAD: if let i = from(id) { model.setDownloaded(i, n == 1) }
        case ST_SEARCH: search(id)
        case ST_HOLD_ROW: if let p = pages[id], let r = row(p, n) { hold(r.track, key: r.key, on: p.page?.item) }
        case ST_HOLD_ITEM: if let i = item(id) { hold(i) }
        case ST_HOLD_PLAYING: if let t = model.player.track { hold(t, key: nil, on: nil) }
        case ST_ADD: if let t = model.player.track { choosePlaylist(.these(ids: [t.id])) }
        case ST_CHOSE: acts[id]?()
        case ST_LYRICS: lyrics()
        case ST_QUEUE: queue()
        case ST_JUMP: if queued.indices.contains(n) { model.core.queueJump(key: queued[n].key); Task { queue(); wake() } }
        case ST_TAKE_OUT: if queued.indices.contains(n) { model.core.queueRemove(keys: [queued[n].key]); queue() }
        case ST_TYPED:
            drafts[id] = String(cString: az_typed())
            if n == 1 { done(id) }
        case ST_SETTINGS: az_menu_open("", "Settings")
        case ST_FELT: Haptic.tick.play()
        default: break
        }
        wake()
    }

    // MARK: Choices for a song or an album

    private func choose(_ title: String, _ all: [(title: String, icon: AzIcon, red: Bool, act: () -> Void)]) {
        let w = Words()
        acts = [:]
        let v = all.enumerated().map { i, c in acts["\(i)"] = c.act; return StChoice(id: w("\(i)"), title: w(c.title), icon: c.icon, red: c.red) }
        withExtendedLifetime(w) { title.withCString { t in v.withUnsafeBufferPointer { st_choices(t, $0.baseAddress, Int32($0.count)) } } }
        wake()
    }

    private func hold(_ t: Track, key: String?, on page: Item?) {
        let one = SongList.these(ids: [t.id])
        var c: [(title: String, icon: AzIcon, red: Bool, act: () -> Void)] = [
            ("Play next", AZ_NEXT, false, { self.model.playNext(one) }), ("Add to queue", AZ_QUEUE, false, { self.model.playLater(one) }),
            ("Add to playlist", AZ_PLUS, false, { self.choosePlaylist(one) }),
        ]
        if let id = t.albumId, id != page?.id { c.append(("Go to album", AZ_DISC, false, { self.show(Item(id: id, kind: .album, source: t.source, title: t.album, subtitle: t.artist, art: t.art, downloaded: false)) })) }
        for a in t.artists.prefix(3) where a.id != page?.id { c.append((t.artists.count > 1 ? a.name : "Go to artist", AZ_ARTIST, false, { self.show(Item(id: a.id, kind: .artist, source: t.source, title: a.name, subtitle: "", art: nil, downloaded: false)) })) }
        if t.source != .local || t.remote || t.downloaded { c.append(t.downloaded ? ("Remove download", AZ_SAVED, false, { self.model.setDownloaded(t.item, false) }) : ("Download", AZ_SAVE, false, { self.model.setDownloaded(t.item, true) })) }
        #if os(macOS)
        if t.downloaded || t.source == .local { c.append(("Show in Finder", AZ_SEARCH, false, { self.model.showInFinder(t) })) }
        #endif
        if let page, page.isOwnPlaylist, let key { c.append(("Remove from playlist", AZ_CLEAR, true, { self.model.ask { await $0.removeSongs(playlist: page.id, keys: [key]) } })) }
        choose(t.title, c)
    }

    private func hold(_ i: Item) {
        var c: [(title: String, icon: AzIcon, red: Bool, act: () -> Void)] = [("Play", AZ_PLAY, false, { self.model.play(i) })]
        if i.kind == .track { return Task { if let t = await model.core.track(id: i.id) { hold(t, key: nil, on: nil) } else { choose(i.title, c) } }.discard() }
        if i.kind == .album || i.kind == .playlist {
            c += [("Shuffle", AZ_SHUFFLE, false, { self.model.play(i, shuffle: true) }), ("Play next", AZ_NEXT, false, { self.model.playNext(.of(id: i.id)) }), ("Add to queue", AZ_QUEUE, false, { self.model.playLater(.of(id: i.id)) }),
                  ("Add to playlist", AZ_PLUS, false, { self.choosePlaylist(.of(id: i.id)) }), ("Download", AZ_SAVE, false, { self.model.setDownloaded(i, true) })]
        }
        c.append((model.isPinned(i.id) ? "Unpin" : "Pin", AZ_PIN, false, { self.model.togglePin(i) }))
        #if os(macOS)
        c.insert(("Open", AZ_RIGHT, false, { self.show(i) }), at: 1)
        #endif
        if i.isOwnPlaylist {
            c.append(("Rename", AZ_MORE, false, { self.drafts["name"] = i.title; az_menu_open("rename \(i.id)", "Rename") }))
            c.append(("Delete playlist", AZ_CLEAR, true, { self.choose("Delete “\(i.title)”?", [("Delete", AZ_CLEAR, true, { self.model.ask { await $0.delete(playlist: i.id) } }), ("Keep", AZ_CHECK, false, {})]) }))
        }
        choose(i.title, c)
    }

    private func choosePlaylist(_ songs: SongList) {
        let mine = (0..<(lists.playlists.total ?? 0)).compactMap { lists.playlists[$0] }.filter(\.isOwnPlaylist)
        choose("Add to playlist", [("New playlist", AZ_PLUS, false, { self.adding = songs; self.drafts["name"] = ""; az_menu_open("new", "New playlist") })] + mine.map { p in
            (p.title, AZ_PLAYLIST, false, { self.behind[p.id] = nil; self.model.ask { try await $0.addSongs(playlist: p.id, songs: songs); } })
        })
    }
    var adding: SongList?

    func show(list id: String) { show(Item(id: id, kind: .playlist, source: .local, title: "", subtitle: "", art: nil, downloaded: false)) }

    func show(_ i: Item) {
        az_menu_close()
        put([i]) { v, _ in st_open(v) }
        wake()
    }

    // MARK: From outside: links, Siri, the Mac's menus

    private func linked() {
        let (open, reset) = (model.openRequested, model.resetRequested)
        if open != seen.open, let i = model.pendingNavigation { model.pendingNavigation = nil; st_show_player(-1); show(i) }
        if reset != seen.reset { az_menu_close(); st_show_player(-1); st_search("") }
        seen = (open, reset)
        if let q = model.searchRequest { model.searchRequest = nil; st_search(q) }
        if model.showSettings { model.showSettings = false; az_menu_open("", "Settings"); if let p = model.settingsPath.first { az_menu_open(p, p) } }
        if model.showNowPlaying { model.showNowPlaying = false; st_show_player(model.nowPlayingMode == .lyrics ? 1 : model.nowPlayingMode == .queue ? 2 : 0) }
        if let r = model.newPlaylist { model.newPlaylist = nil; adding = r.songs; az_menu_open(r.importing ? "import" : "new", r.importing ? "Import from link" : "New playlist") }
    }

    // MARK: For tests: a frame of it in a file, with no window

    func shot(to path: String, width: Int, height: Int, wide: Bool) {
        let k = wide ? 2 : 3, d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: width * k, height: height * k, mipmapped: false)
        d.usage = .renderTarget
        d.storageMode = .shared
        guard let gpu, let out = device.makeTexture(descriptor: d), let queue = device.makeCommandQueue(), let buffer = queue.makeCommandBuffer() else { return }
        let (w, h, now) = (Float(width), Float(height), CACurrentMediaTime())
        az_begin(w, h, Float(k), now)
        st_draw(w, h, Float(k), now, wide, wide ? AzRect(x: 0, y: 0, w: w, h: h) : AzRect(x: 0, y: 59, w: w, h: h - 93))
        az_gpu_draw(gpu, buffer, az_end(), out)
        buffer.commit()
        buffer.waitUntilCompleted()
        guard path != "/dev/null" else { return }
        var bytes = [UInt8](repeating: 0, count: width * height * k * k * 4)
        out.getBytes(&bytes, bytesPerRow: width * k * 4, from: MTLRegionMake2D(0, 0, width * k, height * k), mipmapLevel: 0)
        let image = CGImage(width: width * k, height: height * k, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * k * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue), provider: CGDataProvider(data: Data(bytes) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        let to = CGImageDestinationCreateWithURL(URL(filePath: path) as CFURL, "public.png" as CFString, 1, nil)!
        CGImageDestinationAddImage(to, image, nil)
        CGImageDestinationFinalize(to)
    }

    /// Runs its clock for so long, without a screen to do it.
    func run(_ seconds: Double) async {
        let end = CACurrentMediaTime() + seconds
        while CACurrentMediaTime() < end { _ = st_step(1 / 60, CACurrentMediaTime()); try? await Task.sleep(for: .milliseconds(16)) }
    }

    // MARK: Covers

    private func picture(_ art: String, _ layer: Int, _ pixels: Int) {
        Task {
            let image = art == "me" ? await Self.mine() : art.hasPrefix("me ") ? Account.shared.picture : await Cover.picture(art, pixels: pixels)?.image
            var color = Color_()
            if let image, let gpu { color = await Self.upload(image, layer, GPU(gpu)) }
            art.withCString { a in withUnsafePointer(to: color) { st_pictured(Int32(layer), a, image == nil ? nil : $0) } }
            wake()
        }
    }

    private static func mine() async -> CGImage? {
        if let p = Account.shared.picture { return p }
        return await Cover.picture(Account.shared.profile?.picture?.absoluteString, pixels: 256)?.image
    }

    private nonisolated struct GPU: @unchecked Sendable { let it: OpaquePointer; init(_ it: OpaquePointer) { self.it = it } }

    @concurrent nonisolated private static func upload(_ image: CGImage, _ layer: Int, _ gpu: GPU) async -> Color_ {
        var c = Color_()
        az_gpu_picture(gpu.it, Int32(layer), image, &c)
        return c
    }
}

/// The engine's colour, which has the name of SwiftUI's.
typealias Color_ = AzColor

/// Strings for C, there for as long as this is.
final class Words {
    private var all: [UnsafeMutablePointer<CChar>] = []
    func callAsFunction(_ s: String?) -> UnsafePointer<CChar> {
        let p = strdup(s ?? "")!
        all.append(p)
        return UnsafePointer(p)
    }
    isolated deinit { for p in all { free(p) } }
}

extension Task where Success == Void, Failure == Never { func discard() {} }

extension Item { var isOwnPlaylist: Bool { id.hasPrefix("stream:playlist:") } }
