import StreamBindings
import AzaUI
import SwiftUI

/// Album, playlist and artist pages: compact header (art + details side by
/// side) on a page tinted from the artwork, an actions row, then the songs.
struct CollectionView: View {
    @Environment(\.accent) private var accent
    let item: Item
    @Environment(AppModel.self) private var model
    @Environment(\.colorScheme) private var scheme
    @Environment(\.dynamicTypeSize) private var textSize
    @State private var page: Page?
    /// Its songs, as they're sorted.
    @State private var songs = Listed<SongRow>()
    @State private var palette: Palette = .none
    @State private var error: String?
    /// The error is that Spotify isn't connected, which trying again wouldn't change.
    @State private var needsSpotify = false
    @State private var showCover = false
    #if os(iOS)
    @State private var titleGone = false
    #endif
    /// Artist pages: the release kind picked, or nil for all of them.
    @State private var releaseFilter: ReleaseKind?
    @State private var bioExpanded = false
    /// How the songs are sorted: the same for every playlist, every album and every artist.
    @AppStorage private var sort: TrackSort
    @AppStorage private var reversed: Bool
    @Namespace private var coverZoom
    @Environment(\.dismiss) private var dismiss
    #if os(macOS)
    @State private var selection = SongSelection()
    #endif

    init(item: Item) {
        self.item = item
        let kind = switch item.kind {
        case .album: "album"
        case .artist: "artist"
        default: "playlist"
        }
        _sort = AppStorage(wrappedValue: .playlist, "\(kind)Sort")
        _reversed = AppStorage(wrappedValue: false, "\(kind)SortReversed")
        // Open with what we had last time or what's on disk (page and colors), then refresh.
        let cached = AppModel.shared.page(item.id)
        _page = State(initialValue: cached)
        _palette = State(initialValue: Palette.now(cached?.item.art ?? item.art) ?? .none)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                // A page that couldn't be had offers nothing to play; what's known of it stays.
                if page != nil || error == nil || !shown.title.isEmpty {
                    header
                        .padding(.horizontal, Metrics.page)
                        .padding(.top, 12)
                }
                if page != nil || error == nil {
                    actions
                        .padding(.horizontal, Metrics.page)
                        .padding(.vertical, 16)
                }
                if let page, item.kind != .artist, item.kind != .show {
                    let dl = DownloadProgress(page, model: model)
                    if dl.active {
                        Text(dl.text)
                            .font(.subheadline)
                            .foregroundStyle(.primary.opacity(0.6))
                            .contentTransition(.numericText())
                            .padding(.horizontal, Metrics.page)
                            .padding(.top, -6)
                            .padding(.bottom, 10)
                            .accessibilityIdentifier("collection.downloading")
                    }
                }
                if let page {
                    if item.kind == .show { episodes(page) } else { songs(page) }
                    if !page.releases.isEmpty { releases(page) }
                    if let info = page.artist { about(info) }
                    if let d = page.description, item.kind != .artist {
                        Text(d).font(.footnote).foregroundStyle(.primary.opacity(0.6)).padding(Metrics.page)
                    }
                } else if error == nil {
                    ProgressView().frame(maxWidth: .infinity).padding(.top, 60)
                }
            }
            .padding(.bottom, 120)
            .frame(maxWidth: .infinity)
        }
        .overlay {
            if page == nil, let error {
                if item.id.hasPrefix("local:") {
                    ContentUnavailableView("Not found", systemImage: "music.note", description: Text("It isn’t in your music any more"))
                } else {
                    ContentUnavailableView {
                        Label("Couldn’t load", systemImage: "exclamationmark.triangle")
                    } description: {
                        Text(error)
                    } actions: {
                        Button(needsSpotify ? "Connect" : "Try Again") {
                            if needsSpotify { return model.connectSpotify() }
                            self.error = nil
                            Task { if let feed = await model.core?.page(id: item.id) { await refresh(feed) } }
                        }
                        .buttonStyle(.glass)
                    }
                }
            }
        }
        .background(alignment: .top) {
            ZStack(alignment: .top) {
                // The art's colors are dark; in light mode they only wash the top.
                LinearGradient(colors: [palette.top, palette.top.opacity(0.5), .clear], startPoint: .top, endPoint: .bottom)
                    .opacity(scheme == .dark ? 1 : 0.35)
                    .frame(height: 520)
                    .animation(.smooth(duration: 0.6), value: palette)
                // An artist's own header photo, as on their Spotify page, fading into the page.
                if let header = page?.artist?.header {
                    FillArtwork(url: header, pixels: 1400)
                        .frame(height: 340)
                        .frame(maxWidth: .infinity)
                        .clipped()
                        .mask(LinearGradient(colors: [.black, .black.opacity(0.6), .clear], startPoint: .top, endPoint: .bottom))
                        // Light mode's dark text sits on it: faint enough to read over.
                        .opacity(scheme == .dark ? 0.85 : 0.3)
                        .transition(.opacity)
                        .accessibilityHidden(true)
                }
            }
            .ignoresSafeArea()
        }
        .navigationTitle(page?.item.title ?? item.title)
        #if os(iOS)
        .navigationBarTitleDisplayMode(.inline)
        .toolbarBackground(.hidden, for: .navigationBar)
        // The bar says what the page is once its own title has gone by.
        .onScrollGeometryChange(for: Bool.self) { $0.contentOffset.y + $0.contentInsets.top > 140 } action: { _, gone in
            withAnimation(.smooth(duration: 0.2)) { titleGone = gone }
        }
        .toolbar {
            ToolbarItem(placement: .principal) {
                Text(shown.title).font(.headline).lineLimit(1).opacity(titleGone ? 1 : 0).accessibilityHidden(!titleGone)
            }
            ToolbarItem(placement: .topBarTrailing) {
                if item.isOwnPlaylist {
                    OwnPlaylistMenu(item: shown, copies: page?.copies ?? []) { dismiss() }.tint(.primary)
                } else {
                    Menu("More", systemImage: "ellipsis") { SongMenu(item: shown) }.tint(.primary).disabled(page == nil && error != nil).accessibilityIdentifier("collection.more")
                }
            }
        }
        #endif
        #if os(iOS)
        .fullScreenCover(isPresented: $showCover) {
            CoverViewer(url: shown.art, palette: palette, circle: item.kind == .artist) { showCover = false }
                .navigationTransition(.zoom(sourceID: "cover", in: coverZoom))
        }
        #else
        .overlay {
            if showCover {
                CoverViewer(url: shown.art, palette: palette, circle: item.kind == .artist) {
                    withAnimation(.player) { showCover = false }
                }
                .transition(.opacity.combined(with: .scale(scale: 0.92)))
            }
        }
        .animation(.player, value: showCover)
        #endif
        .onAppear { model.currentPage = item.id }
        .onDisappear { if model.currentPage == item.id { model.currentPage = nil } }
        .task(id: item.id) { await load() }
        .onChange(of: order, initial: true) { before, now in
            guard item.kind != .show else { return }
            let (core, list) = (model.core!, item.songs)
            songs.follow(animated: before != now, near: { Near(core.placedSongs(list: list, order: now)) }) { await core.songs(list: list, order: now) }
        }
        .task(id: page?.item.art ?? item.art) {
            let p = await Palette.extract(from: page?.item.art ?? item.art)
            withAnimation(.smooth(duration: 0.6)) { palette = p }
        }
    }

    #if os(macOS)
    private static let cover: CGFloat = 200
    #else
    private static let cover: CGFloat = 140
    #endif

    private var shown: Item { page?.item ?? item }

    private var header: some View {
        HStack(alignment: .bottom, spacing: 16) {
            Button { showCover = true } label: {
                ArtworkView(url: shown.art, size: Self.cover, circle: item.kind == .artist)
            }
            .buttonStyle(.pressable)
            #if os(iOS)
            .matchedTransitionSource(id: "cover", in: coverZoom)
            #endif
            .shadow(color: .black.opacity(0.35), radius: 16, y: 8)
            .accessibilityLabel("Show Cover")
            .accessibilityIdentifier("collection.cover")
            VStack(alignment: .leading, spacing: 4) {
                Text(shown.title).font(.title2.weight(.bold)).lineLimit(3)
                if item.kind != .artist {
                    if item.kind == .album, let by = page?.by {
                        Button { model.openArtist(by, source: item.source) } label: {
                            Text(shown.subtitle).font(.callout).foregroundStyle(.primary.opacity(0.75))
                                .lineLimit(textSize.isAccessibilitySize ? 3 : 1).multilineTextAlignment(.leading)
                        }
                        .buttonStyle(.textLink)
                        .accessibilityIdentifier("collection.artist")
                    } else if !item.isOwnPlaylist {
                        // Your own playlist's subtitle is its song count, which the detail has.
                        Text(shown.subtitle).font(.callout).foregroundStyle(.primary.opacity(0.7)).lineLimit(1)
                    }
                }
                if let page {
                    Text(page.detail).font(.caption).foregroundStyle(.primary.opacity(0.65))
                    if item.isOwnPlaylist {
                        PlaylistCopiesRow(copies: page.copies).padding(.top, 4)
                    }
                    if item.kind == .artist, let d = page.description {
                        Text(d).font(.caption).foregroundStyle(.primary.opacity(0.7)).lineLimit(1)
                    }
                    if item.kind != .artist, let q = page.quality {
                        HStack(spacing: 4) {
                            if page.songs > 0, page.downloaded == page.songs, page.canDownload == page.songs { DownloadedBadge() }
                            QualityChip(text: q)
                        }
                        .padding(.top, 4)
                    }
                }
            }
            Spacer(minLength: 0)
        }
    }

    private var actions: some View {
        HStack(spacing: Self.wide ? 18 : 0) {
            // This page is what's playing: the button pauses and resumes it, as Spotify's does.
            let isContext = model.player.contextId == item.id && model.player.track != nil
            let playing = isContext && model.player.status == .playing
            Button {
                if isContext { model.toggle() } else if item.kind == .show { model.play(shown) } else { model.play(item.songs, order, from: shown) }
            } label: {
                Image(systemName: playing ? "pause.fill" : "play.fill")
                    .font(.title3)
                    .contentTransition(.symbolEffect(.replace))
                    .frame(width: 52, height: 52)
                    .foregroundStyle(model.onTint)
                    .background(accent, in: .circle)
            }
            .buttonStyle(.pressable)
            .accessibilityLabel(playing ? "Pause" : "Play")
            .accessibilityIdentifier("collection.play")
            .padding(.trailing, Self.wide ? 0 : 10)
            if item.kind != .show {
                Button {
                    model.play(item.songs, order, from: shown, shuffle: true)
                } label: { Image(systemName: "shuffle").font(.title3).cell() }
                    .buttonStyle(.pressable)
                    .accessibilityLabel("Shuffle")
                    .accessibilityIdentifier("collection.shuffle")
            }
            if item.kind == .album, item.source == .spotify {
                let saved = page?.saved == true
                Button { setSaved(!saved) } label: {
                    Image(systemName: saved ? "checkmark.circle.fill" : "plus.circle").font(.title3)
                        .contentTransition(.symbolEffect(.replace)).cell()
                }
                .buttonStyle(.pressable)
                .accessibilityLabel(saved ? "Remove from Library" : "Add to Library")
                .accessibilityIdentifier("collection.save")
            }
            if item.kind != .artist, item.kind != .show, let page, page.canDownload > 0 {
                downloadButton(page)
            }
            let pinned = model.isPinned(item.id)
            Button { model.togglePin(shown) } label: {
                Image(systemName: pinned ? "pin.fill" : "pin").font(.title3)
                    .contentTransition(.symbolEffect(.replace)).cell()
            }
            .buttonStyle(.pressable)
            .accessibilityLabel(pinned ? "Unpin" : "Pin")
            .accessibilityIdentifier("collection.pin")
            Spacer()
            if item.kind != .show { sortMenu }
            #if os(macOS)
            // In the page: the Mac window has no toolbar to show it in.
            if item.isOwnPlaylist { OwnPlaylistMenu(item: shown, copies: page?.copies ?? []) { dismiss() } }
            #endif
        }
        .fixedRow()
        .foregroundStyle(.primary)
    }

    /// Spotify's download button: an arrow to download, a ring filling while the songs come
    /// down (tap it to stop), a filled arrow once they're all here (tap to remove them).
    private func downloadButton(_ page: Page) -> some View {
        let dl = DownloadProgress(page, model: model)
        let all = dl.done == dl.total
        return Button {
            if dl.active || all {
                model.ask { core in
                    await core.removeDownload(songs: item.songs)
                    if all { model.show("Removed download") }
                }
            } else {
                Haptics.tap()
                model.ask { try await $0.download(songs: item.songs) }
            }
        } label: {
            Group {
                if dl.active {
                    ZStack {
                        ProgressRing(value: dl.fraction, lineWidth: 2.2)
                        Image(systemName: "stop.fill").font(.system(size: 7))
                    }
                    .frame(width: 21, height: 21)
                } else {
                    Image(systemName: all ? "arrow.down.circle.fill" : "arrow.down.circle")
                        .font(.title3)
                        .foregroundStyle(all ? AnyShapeStyle(accent) : AnyShapeStyle(.primary))
                        .contentTransition(.symbolEffect(.replace))
                }
            }
            .frame(width: 24, height: 24)
            .cell()
        }
        .buttonStyle(.pressable)
        .accessibilityLabel(dl.active ? "Stop downloading" : all ? "Remove download" : "Download")
        .accessibilityIdentifier("collection.download")
    }

    private func episodes(_ page: Page) -> some View {
        LazyVStack(spacing: 0) {
            ForEach(page.episodes, id: \.track.id) { e in
                Button { model.play(.these(ids: [e.track.id]), from: page.item) } label: {
                    EpisodeRow(episode: e, playing: model.player.track?.id == e.track.id)
                        .padding(.horizontal, Metrics.page)
                        .padding(.vertical, 12)
                }
                .buttonStyle(.plain)
                .accessibilityIdentifier("episode.\(e.track.title)")
                Divider().padding(.leading, Metrics.page)
            }
        }
    }

    @ViewBuilder
    private func songs(_ page: Page) -> some View {
        if item.kind == .artist, page.songs > 0 {
            Text("Popular").font(.title3.weight(.bold)).padding(.horizontal, Metrics.page).padding(.bottom, 4)
        }
        // A Mac has the width for an artist's popular songs in two columns.
        let columns = Array(repeating: GridItem(.flexible(), spacing: 0), count: Self.wide && item.kind == .artist ? 2 : 1)
        LazyVGrid(columns: columns, spacing: 0) {
            ForEach(songs.places(upTo: item.kind == .artist ? 10 : .max)) { place in
                Group {
                    if let row = songs[place.at] { song(row, at: place.at, page) } else { Color.clear.frame(height: 64) }
                }
                .onAppear { songs.appear(place.at) }
            }
        }
        #if os(macOS)
        .songClipboard(selection, count: songs.total ?? 0, tracks: rows,
                       remove: item.isOwnPlaylist ? { rows in model.ask { await $0.removeSongs(playlist: item.id, keys: rows.map(\.key)) } } : nil,
                       paste: item.isOwnPlaylist ? { songs in model.ask { try await $0.addSongs(playlist: item.id, songs: .these(ids: songs.map(\.id))) } } : nil)
        #endif
    }

    @ViewBuilder
    private func song(_ row: SongRow, at i: Int, _ page: Page) -> some View {
        let t = row.track
        let label = TrackRow(track: t, showArt: item.kind != .album, number: item.kind == .album ? Int(t.trackNumber == 0 ? UInt32(i + 1) : t.trackNumber) : nil,
                             showArtist: item.kind != .album || t.artist != page.item.subtitle, showAlbum: Self.wide && item.kind == .playlist)
            #if os(macOS)
            .padding(.leading, Metrics.page)
            .padding(.trailing, Metrics.pageTrailing)
            #endif
            .padding(.vertical, item.kind == .album ? 4 : 6)
            .frame(minHeight: 44)
        #if os(macOS)
        label
            .pickable(i, in: selection) { play(row, page) }
            .accessibilityIdentifier("track.\(t.title)")
            .trackMenu(t, songs: { await picked(or: i) }, remove: removal(row, at: i))
        #else
        SwipeRow(next: { model.playNext(.these(ids: [t.id])) }, remove: removal(row, at: i)) {
            Button { play(row, page) } label: { label }
                .buttonStyle(.plain)
                .accessibilityIdentifier("track.\(t.title)")
                .trackMenu(t, remove: removal(row, at: i))
        }
        #endif
    }

    private func play(_ row: SongRow, _ page: Page) { model.play(item.songs, order, at: row.key, from: page.item) }

    #if os(macOS)
    private func rows(_ at: [Int]) async -> [SongRow] {
        await model.core.rows(list: item.songs, order: order, at: at.map(UInt32.init))
    }

    /// A long-press on a picked song acts on every picked song.
    private func picked(or i: Int) async -> SongList {
        .these(ids: await rows(selection.keys.contains(i) ? selection.keys.sorted() : [i]).map(\.track.id))
    }
    #endif

    /// In your own playlist: taking the song (or every picked song) out of it.
    private func removal(_ row: SongRow, at i: Int) -> (() -> Void)? {
        guard item.isOwnPlaylist else { return nil }
        return {
            #if os(macOS)
            if selection.keys.contains(i) {
                let picked = selection.keys.sorted()
                selection.clear()
                return model.ask { core in await core.removeSongs(playlist: item.id, keys: await rows(picked).map(\.key)) }
            }
            #endif
            model.ask { await $0.removeSongs(playlist: item.id, keys: [row.key]) }
        }
    }

    #if os(macOS)
    private static let wide = true
    #else
    private static let wide = false
    #endif

    /// How the songs are sorted, as the library is asked for them.
    private var order: SongOrder { SongOrder(sort: sort.core, reversed: reversed, find: "") }

    private var sortMenu: some View {
        SortMenu(sort: $sort, reversed: $reversed, kind: item.kind)
    }

    /// Every release, newest first, with pills for each kind there is. No pill picked shows them all.
    private func releases(_ page: Page) -> some View {
        let kinds = Self.pillOrder.filter { k in page.releases.contains { Self.pill(for: $0.kind) == k } }
        let shown = page.releases.filter { releaseFilter == nil || Self.pill(for: $0.kind) == releaseFilter }
        return VStack(alignment: .leading, spacing: 12) {
            Text(page.artist == nil ? "Albums" : "Discography").font(.title3.weight(.bold)).padding(.horizontal, Metrics.page)
            if kinds.count > 1 {
                ScrollView(.horizontal, showsIndicators: false) {
                    HStack(spacing: 8) {
                        ForEach(kinds, id: \.self) { k in
                            ReleasePill(title: Self.title(k), selected: releaseFilter == k) {
                                withAnimation(.snappy) { releaseFilter = releaseFilter == k ? nil : k }
                            }
                        }
                    }
                    .padding(.horizontal, Metrics.page)
                }
            }
            LazyVGrid(columns: [GridItem(.adaptive(minimum: 150, maximum: 220), spacing: 14, alignment: .top)], alignment: .leading, spacing: 18) {
                ForEach(shown, id: \.item.id) { r in
                    NavigationLink(value: r.item) { ReleaseTile(item: r.item) }
                        .buttonStyle(.pressable)
                        .itemMenu(r.item)
                        .accessibilityIdentifier("release.\(r.item.title)")
                }
            }
            .padding(.horizontal, Metrics.page)
        }
        .padding(.top, 24)
    }

    /// Compilations sit with albums: the pills are Albums, Singles and EPs.
    private static let pillOrder: [ReleaseKind] = [.album, .single, .ep]
    private static func pill(for kind: ReleaseKind) -> ReleaseKind { kind == .compilation ? .album : kind }
    private static func title(_ kind: ReleaseKind) -> String {
        switch kind {
        case .album, .compilation: "Albums"
        case .single: "Singles"
        case .ep: "EPs"
        }
    }

    /// The bio and Spotify's numbers for the artist.
    private func about(_ info: ArtistInfo) -> some View {
        VStack(alignment: .leading, spacing: 12) {
            Text("About").font(.title3.weight(.bold))
            if let bio = info.biography {
                Text(bio)
                    .font(.callout)
                    .foregroundStyle(.primary.opacity(0.6))
                    .lineLimit(bioExpanded ? nil : 4)
                    .onTapGesture { withAnimation(.smooth) { bioExpanded.toggle() } }
                    .accessibilityIdentifier("artist.bio")
                if !bioExpanded {
                    Button("More") { withAnimation(.smooth) { bioExpanded = true } }
                        .font(.callout.weight(.semibold))
                        .buttonStyle(.plain)
                }
            }
            HStack(alignment: .top, spacing: 28) {
                if info.monthlyListeners > 0 { stat(info.monthlyListeners.formatted(), "Monthly listeners") }
                if info.followers > 0 { stat(info.followers.formatted(), "Followers") }
                if let rank = info.worldRank { stat("#\(rank)", "In the world") }
            }
            .padding(.top, 4)
            if !info.topCities.isEmpty {
                VStack(alignment: .leading, spacing: 6) {
                    Text("Top cities").font(.subheadline.weight(.semibold))
                    ForEach(Array(info.topCities.prefix(5).enumerated()), id: \.offset) { _, c in
                        HStack {
                            Text(c.country.isEmpty ? c.city : "\(c.city), \(c.country)")
                            Spacer()
                            Text(c.listeners.formatted()).monospacedDigit().foregroundStyle(.primary.opacity(0.6))
                        }
                        .font(.callout)
                    }
                }
                .padding(.top, 4)
            }
        }
        .padding(.horizontal, Metrics.page)
        .padding(.top, 32)
    }

    private func stat(_ value: String, _ label: String) -> some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(value).font(.headline.monospacedDigit())
            Text(label).font(.caption).foregroundStyle(.primary.opacity(0.6))
        }
    }

    /// Follows the page as it's known here, and asks its service for it meanwhile.
    private func load() async {
        guard let feed = await model.core?.page(id: item.id) else { return }
        async let asked: Void = refresh(feed)
        while !Task.isCancelled, let new = try? await feed.next() {
            model.pages[item.id] = new
            withAnimation(.smooth) {
                page = new
                error = nil
            }
        }
        await asked
    }

    private func refresh(_ feed: PageFeed) async {
        do { try await feed.refresh() } catch {
            guard page == nil, !Task.isCancelled else { return }
            if case CoreError.NotSignedIn = error { needsSpotify = true } else { needsSpotify = false }
            self.error = AppModel.message(error)
        }
    }

    private func setSaved(_ on: Bool) {
        Haptics.success()
        // Shown at once; it goes back if it couldn't be.
        page?.saved = on
        Task {
            do { try await model.core.setSaved(id: item.id, saved: on) } catch {
                withAnimation(.snappy) { page?.saved = !on }
                model.show(AppModel.message(error))
            }
        }
    }
}

/// One episode on a show's page: when it came out, its title and what it's about, and
/// how far you got.
struct EpisodeRow: View {
    let episode: Episode
    let playing: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            Text(Self.date(episode.released))
                .font(.caption.weight(.semibold))
                .foregroundStyle(.primary.opacity(0.6))
            Text(episode.track.title)
                .font(.headline)
                .foregroundStyle(playing ? AnyShapeStyle(.tint) : AnyShapeStyle(.primary))
                .lineLimit(2)
                .multilineTextAlignment(.leading)
            if !episode.description.isEmpty {
                Text(episode.description)
                    .font(.subheadline)
                    .foregroundStyle(.primary.opacity(0.6))
                    .lineLimit(2)
                    .multilineTextAlignment(.leading)
            }
            HStack(spacing: 8) {
                Image(systemName: playing ? "speaker.wave.2.fill" : "play.fill")
                    .font(.caption)
                    .frame(width: 26, height: 26)
                    .background(.quaternary, in: .circle)
                if episode.played {
                    Label("Played", systemImage: "checkmark").font(.caption.weight(.medium))
                } else if episode.resumeMs > 0, episode.track.durationMs > 0 {
                    ProgressView(value: Double(episode.resumeMs), total: Double(episode.track.durationMs))
                        .frame(width: 44)
                    Text("\(Self.minutes(episode.track.durationMs - min(episode.resumeMs, episode.track.durationMs))) left")
                        .font(.caption.weight(.medium))
                } else {
                    Text(Self.minutes(episode.track.durationMs)).font(.caption.weight(.medium))
                }
            }
            .foregroundStyle(.primary.opacity(0.6))
            .padding(.top, 4)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .contentShape(Rectangle())
    }

    /// "1 hr 5 min", "42 min".
    static func minutes(_ ms: UInt32) -> String {
        let m = max(1, Int((Double(ms) / 60_000).rounded()))
        return m >= 60 ? "\(m / 60) hr \(m % 60) min" : "\(m) min"
    }

    /// "Today", "3 Nov", "3 Nov 2024"; Spotify sometimes gives only a year or a month.
    static func date(_ released: String) -> String {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd"
        guard let d = f.date(from: released) else { return released }
        if Calendar.current.isDateInToday(d) { return "Today" }
        if Calendar.current.isDateInYesterday(d) { return "Yesterday" }
        let sameYear = Calendar.current.isDate(d, equalTo: .now, toGranularity: .year)
        return d.formatted(sameYear ? .dateTime.day().month(.abbreviated) : .dateTime.day().month(.abbreviated).year())
    }
}

/// How a list of songs is sorted. The first is the list's own order (`playlist` stays its
/// name so the playlists' saved choice carries over).
enum TrackSort: String, CaseIterable {
    case playlist, title, artist, album, length

    /// The list's own order is the playlist's, the album's, the artist's popular songs', or
    /// when a song was added for the library's lists.
    func title(_ kind: ItemKind?) -> String {
        switch self {
        case .playlist:
            switch kind {
            case .album: "Album Order"
            case .artist: "Popularity"
            case .playlist: "Playlist Order"
            default: "Default"
            }
        case .title: "Title"
        case .artist: "Artist"
        case .album: "Album"
        case .length: "Length"
        }
    }

    var core: SongSort {
        switch self {
        case .playlist: .own
        case .title: .title
        case .artist: .artist
        case .album: .album
        case .length: .length
        }
    }
}

/// The ⇅ menu every song list has: the list's own order, title, artist, album or length,
/// and Reverse.
struct SortMenu: View {
    @Binding var sort: TrackSort
    @Binding var reversed: Bool
    var kind: ItemKind?
    /// In the page it ends at the margin; in the bar the system gives it its glass and its place.
    var inBar = false

    var body: some View {
        Menu {
            // Inline, as on iPhone: the Mac would otherwise tuck the choices into a submenu.
            Picker("Sort By", selection: $sort.animation(.smooth)) {
                ForEach(TrackSort.allCases, id: \.self) { Text($0.title(kind)).tag($0) }
            }
            .pickerStyle(.inline)
            Divider()
            Toggle("Reverse", isOn: $reversed.animation(.smooth))
        } label: {
            if inBar {
                Image(systemName: "arrow.up.arrow.down")
            } else {
                Image(systemName: "arrow.up.arrow.down").font(.title3).cell(.trailing)
            }
        }
        .menuIndicator(.hidden)
        .buttonStyle(.plain)
        .accessibilityLabel("Sort")
        .accessibilityIdentifier("sort")
    }
}

/// One release in an artist's discography grid: its cover filling the column.
struct ReleaseTile: View {
    let item: Item

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            FillArtwork(url: item.art, pixels: 640)
                .aspectRatio(1, contentMode: .fit)
                .clipShape(RoundedRectangle(cornerRadius: 8, style: .continuous))
            VStack(alignment: .leading, spacing: 1) {
                Text(item.title).font(.footnote.weight(.medium)).lineLimit(1)
                Text(item.subtitle).font(.caption).foregroundStyle(.primary.opacity(0.6)).lineLimit(1)
            }
        }
        .foregroundStyle(.primary)
    }
}

/// A filter pill: filled when picked.
struct ReleasePill: View {
    let title: String
    let selected: Bool
    let action: () -> Void

    var body: some View {
        Button(action: action) {
            Text(title)
                .font(.subheadline.weight(selected ? .semibold : .regular))
                .padding(.horizontal, 14)
                .padding(.vertical, 7)
                .foregroundStyle(selected ? AnyShapeStyle(.background) : AnyShapeStyle(.primary))
                .background {
                    if selected { Capsule().fill(.primary) } else { Capsule().fill(.primary.opacity(0.07)) }
                }
        }
        .buttonStyle(.pressable)
        .accessibilityIdentifier("pill.\(title)")
        .accessibilityAddTraits(selected ? .isSelected : [])
    }
}

/// A cover filling the screen over its own blurred colors. Tap or swipe down to close.
struct CoverViewer: View {
    let url: String?
    let palette: Palette
    var circle = false
    let close: () -> Void

    var body: some View {
        ZStack {
            ImmersiveBackground(url: url, palette: palette)
            FillArtwork(url: url)
                .aspectRatio(1, contentMode: .fit)
                .clipShape(circle ? AnyShape(Circle()) : AnyShape(RoundedRectangle(cornerRadius: 14, style: .continuous)))
                .shadow(color: .black.opacity(0.45), radius: 30, y: 16)
                .padding(Metrics.page)
                .frame(maxWidth: 900, maxHeight: 900)
                .accessibilityHidden(true)
        }
        .overlay(alignment: .topTrailing) {
            Button(action: close) {
                Image(systemName: "xmark")
                    .font(.system(size: 16, weight: .semibold))
                    .frame(width: 44, height: 44)
                    .glassEffect(.regular.interactive(), in: .circle)
            }
            .buttonStyle(.pressable)
            .padding(.trailing, Metrics.page)
            .padding(.top, 8)
            .accessibilityLabel("Close")
            .accessibilityIdentifier("cover.close")
        }
        .contentShape(Rectangle())
        .onTapGesture(perform: close)
        .environment(\.colorScheme, .dark)
        .foregroundStyle(.white)
    }
}
