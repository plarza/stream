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
    @State private var page: CollectionPage?
    @State private var palette: Palette = .fallback
    @State private var error: String?
    @State private var pinned = false
    @State private var saved = false
    @State private var showCover = false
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
        let cached = AppModel.shared.cachedPage(item.id)
        _page = State(initialValue: cached)
        _saved = State(initialValue: cached?.saved ?? false)
        _pinned = State(initialValue: cached?.pinned ?? false)
        _palette = State(initialValue: Palette.cached(cached?.item.art ?? item.art) ?? .fallback)
    }

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 0) {
                header
                    .padding(.horizontal, Metrics.page)
                    .padding(.top, 12)
                actions
                    .padding(.horizontal, Metrics.page)
                    .padding(.vertical, 16)
                if let page, item.kind != .artist, item.kind != .show {
                    let dl = DownloadProgress(page.tracks, model: model)
                    if dl.active {
                        Text(dl.text)
                            .font(.subheadline)
                            .foregroundStyle(.secondary)
                            .contentTransition(.numericText())
                            .padding(.horizontal, Metrics.page)
                            .padding(.top, -6)
                            .padding(.bottom, 10)
                            .accessibilityIdentifier("collection.downloading")
                    }
                }
                if let page {
                    tracks(page)
                    if !page.releases.isEmpty { releases(page) }
                    if let info = page.artist { about(info) }
                    if let d = page.description, item.kind != .artist {
                        Text(d).font(.footnote).foregroundStyle(.secondary).padding(Metrics.page)
                    }
                } else if let error {
                    ContentUnavailableView("Couldn’t load", systemImage: "exclamationmark.triangle", description: Text(error))
                        .padding(.top, 40)
                } else {
                    ProgressView().frame(maxWidth: .infinity).padding(.top, 60)
                }
            }
            .padding(.bottom, 120)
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
        // Your own playlists change from here, other devices and the services they're kept on.
        .onChange(of: model.libraryVersion) { if item.isOwnPlaylist { Task { await load() } } }
        .task(id: page?.item.art ?? item.art) {
            let p = await Palette.extract(from: page?.item.art ?? item.art)
            withAnimation(.smooth(duration: 0.6)) { palette = p }
        }
    }

    private var shown: Item { page?.item ?? item }

    private var header: some View {
        HStack(alignment: .bottom, spacing: 16) {
            Button { showCover = true } label: {
                ArtworkView(url: shown.art, size: 132, circle: item.kind == .artist)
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
                    if item.kind == .album, let lead = page?.tracks.first, lead.artistId != nil {
                        Button { model.openArtist(of: lead) } label: {
                            Text(shown.subtitle).font(.callout).foregroundStyle(.primary.opacity(0.7)).lineLimit(1)
                        }
                        .buttonStyle(.textLink)
                        .accessibilityIdentifier("collection.artist")
                    } else if !item.isOwnPlaylist {
                        // Your own playlist's subtitle is its song count, which the detail has.
                        Text(shown.subtitle).font(.callout).foregroundStyle(.primary.opacity(0.7)).lineLimit(1)
                    }
                }
                if let page {
                    Text(page.detail).font(.caption).foregroundStyle(.primary.opacity(0.7))
                    if item.isOwnPlaylist {
                        PlaylistCopiesRow(id: item.id).padding(.top, 4)
                    }
                    if item.kind == .artist, let d = page.description {
                        Text(d).font(.caption).foregroundStyle(.primary.opacity(0.7)).lineLimit(1)
                    }
                    if item.kind != .artist, let q = commonQuality(page.tracks) {
                        HStack(spacing: 4) {
                            if page.tracks.allSatisfy({ $0.downloaded && $0.downloadable }) { DownloadedBadge() }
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
        HStack(spacing: 18) {
            // This page is what's playing: the button pauses and resumes it, as Spotify's does.
            let isContext = model.player.contextId == item.id && model.player.track != nil
            let playing = isContext && model.player.status == .playing
            Button {
                if isContext { model.toggle() } else if let page { model.play(playable(page), from: page.item) }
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
            if item.kind != .show {
                Button {
                    if let page { model.play(ordered(page), from: page.item, shuffle: true) }
                } label: { Image(systemName: "shuffle").font(.title3).target() }
                    .buttonStyle(.pressable)
                    .accessibilityLabel("Shuffle")
                    .accessibilityIdentifier("collection.shuffle")
            }
            if item.kind == .album, item.source == .spotify {
                Button { toggleSaved() } label: {
                    Image(systemName: saved ? "checkmark.circle.fill" : "plus.circle").font(.title3)
                        .contentTransition(.symbolEffect(.replace)).target()
                }
                .buttonStyle(.pressable)
                .accessibilityLabel(saved ? "Remove from Library" : "Add to Library")
                .accessibilityIdentifier("collection.save")
            }
            Button {
                model.togglePin(shown)
                withAnimation(.snappy) { pinned.toggle() }
            } label: {
                Image(systemName: pinned ? "pin.fill" : "pin").font(.title3)
                    .contentTransition(.symbolEffect(.replace)).target()
            }
            .buttonStyle(.pressable)
            .accessibilityLabel(pinned ? "Unpin" : "Pin")
            .accessibilityIdentifier("collection.pin")
            if item.kind != .artist, item.kind != .show, let page, page.tracks.contains(where: \.downloadable) {
                downloadButton(page)
            }
            Spacer()
            // In the page, not the toolbar: the Mac window has none to show it in.
            if item.kind != .show { sortMenu }
            if item.isOwnPlaylist { OwnPlaylistMenu(item: shown) { dismiss() } }
        }
        .fixedRow()
        .foregroundStyle(.primary)
    }

    /// Spotify's download button: an arrow to download, a ring filling while the songs come
    /// down (tap it to stop), a filled arrow once they're all here (tap to remove them).
    private func downloadButton(_ page: CollectionPage) -> some View {
        let dl = DownloadProgress(page.tracks, model: model)
        let all = dl.done == dl.total
        return Button {
            if dl.active || all {
                Task {
                    do {
                        try await model.core.removeDownload(collectionId: item.id)
                        if all { model.show("Removed download") }
                    } catch { model.show(AppModel.message(error)) }
                }
            } else {
                Haptics.tap()
                Task {
                    do { try await model.core.download(collectionId: item.id) } catch { model.show(AppModel.message(error)) }
                }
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
            .target()
        }
        .buttonStyle(.pressable)
        .accessibilityLabel(dl.active ? "Stop downloading" : all ? "Remove download" : "Download")
        .accessibilityIdentifier("collection.download")
    }

    /// What Play plays: a show's newest episode you haven't finished, everything else in order.
    private func playable(_ page: CollectionPage) -> [Track] {
        guard item.kind == .show else { return ordered(page) }
        return (page.episodes.first { !$0.played } ?? page.episodes.first).map { [$0.track] } ?? []
    }

    @ViewBuilder
    private func tracks(_ page: CollectionPage) -> some View {
        if item.kind == .show {
            LazyVStack(spacing: 0) {
                ForEach(page.episodes, id: \.track.id) { e in
                    Button { model.play([e.track], from: page.item) } label: {
                        EpisodeRow(episode: e, playing: model.player.track?.id == e.track.id)
                            .padding(.horizontal, Metrics.page)
                            .padding(.vertical, 12)
                    }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("episode.\(e.track.title)")
                    Divider().padding(.leading, Metrics.page)
                }
            }
        } else {
            songs(page)
        }
    }

    @ViewBuilder
    private func songs(_ page: CollectionPage) -> some View {
        if item.kind == .artist, !page.tracks.isEmpty {
            Text("Popular").font(.title3.weight(.bold)).padding(.horizontal, Metrics.page).padding(.bottom, 4)
        }
        let rows = orderedRows(page)
        let order = rows.map(\.0)
        LazyVStack(spacing: 0) {
            let tracks = rows.map(\.1)
            ForEach(Array(rows.prefix(item.kind == .artist ? 10 : .max).enumerated()), id: \.element.0) { i, row in
                let t = row.1
                let label = TrackRow(track: t, showArt: item.kind != .album, number: item.kind == .album ? Int(t.trackNumber == 0 ? UInt32(i + 1) : t.trackNumber) : nil, showArtist: item.kind != .album || t.artist != page.item.subtitle)
                    .padding(.leading, Metrics.page)
                    .padding(.trailing, Metrics.pageTrailing)
                    .padding(.vertical, 8)
                #if os(macOS)
                label
                    .pickable(row.0, in: selection, order: order) { model.play(tracks, at: i, from: page.item) }
                    .accessibilityIdentifier("track.\(t.title)")
                    .modifier(ItemMenu(item: t.item, tracks: { menuTracks(row.0, page) }, remove: removal(row.0)))
                #else
                Button { model.play(tracks, at: i, from: page.item) } label: { label }
                    .buttonStyle(.plain)
                    .accessibilityIdentifier("track.\(t.title)")
                    .trackMenu(t, remove: removal(row.0))
                #endif
            }
        }
        #if os(macOS)
        .songClipboard(selection, order: order, tracks: { keys in keys.map { page.tracks[$0] } },
                       remove: item.isOwnPlaylist ? { keys in model.core.removeFromPlaylist(id: item.id, positions: keys.map(UInt32.init)) } : nil,
                       paste: item.isOwnPlaylist ? { model.core.addToPlaylist(id: item.id, tracks: $0) } : nil)
        #endif
    }

    /// A long-press on a picked song acts on every picked song.
    private func menuTracks(_ key: Int, _ page: CollectionPage) -> [Track] {
        #if os(macOS)
        if selection.keys.contains(key), selection.keys.count > 1 {
            return orderedRows(page).filter { selection.keys.contains($0.0) }.map(\.1)
        }
        #endif
        return [page.tracks[key]]
    }

    /// In your own playlist: taking the song (or every picked song) out of it.
    private func removal(_ key: Int) -> (() -> Void)? {
        guard item.isOwnPlaylist else { return nil }
        return {
            var keys = [key]
            #if os(macOS)
            if selection.keys.contains(key) { keys = Array(selection.keys); selection.clear() }
            #endif
            model.core.removeFromPlaylist(id: item.id, positions: keys.map(UInt32.init))
        }
    }

    private var sortMenu: some View {
        SortMenu(sort: $sort, reversed: $reversed, kind: item.kind)
    }

    /// The page's songs, sorted as picked.
    private func ordered(_ page: CollectionPage) -> [Track] { orderedRows(page).map(\.1) }

    /// The songs as shown, each with its place in the page as the core gave it.
    private func orderedRows(_ page: CollectionPage) -> [(Int, Track)] {
        let rows = Array(page.tracks.enumerated()).map { ($0.offset, $0.element) }
        guard item.kind != .show else { return rows }
        return sort.apply(rows, reversed: reversed, track: \.1)
    }

    /// Every release, newest first, with pills for each kind there is. No pill picked shows them all.
    private func releases(_ page: CollectionPage) -> some View {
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
                    .foregroundStyle(.secondary)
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
                            Text(c.listeners.formatted()).monospacedDigit().foregroundStyle(.secondary)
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
            Text(label).font(.caption).foregroundStyle(.secondary)
        }
    }

    private func load() async {
        pinned = model.isPinned(item.id)
        do {
            let p = try await model.core.collection(id: item.id)
            model.pages[item.id] = p
            withAnimation(.smooth) {
                page = p
                saved = p.saved
                pinned = p.pinned
            }
        } catch {
            if page == nil { self.error = AppModel.message(error) }
        }
    }

    private func toggleSaved() {
        saved.toggle()
        Haptics.success()
        let id = item.id, on = saved
        Task {
            do { try await model.core.setSaved(id: id, saved: on) } catch {
                withAnimation(.snappy) { saved = !on }
                model.show(AppModel.message(error))
            }
        }
    }

    private func commonQuality(_ tracks: [Track]) -> String? {
        guard let first = tracks.first?.quality, !first.isEmpty else { return nil }
        return tracks.allSatisfy { $0.quality == first } ? first : nil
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
                .foregroundStyle(.secondary)
            Text(episode.track.title)
                .font(.headline)
                .foregroundStyle(playing ? AnyShapeStyle(.tint) : AnyShapeStyle(.primary))
                .lineLimit(2)
                .multilineTextAlignment(.leading)
            if !episode.description.isEmpty {
                Text(episode.description)
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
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
            .foregroundStyle(.secondary)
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

    /// `rows` in this order (the list's own when it's `playlist`), reversed if asked.
    func apply<Row>(_ rows: [Row], reversed: Bool, track: (Row) -> Track) -> [Row] {
        func text(_ a: String, _ b: String) -> ComparisonResult { a.localizedStandardCompare(b) }
        let less: ((Track, Track) -> Bool)? = switch self {
        case .playlist: nil
        case .title: { text($0.title, $1.title) == .orderedAscending }
        case .artist: {
            let a = text($0.artist, $1.artist), b = text($0.album, $1.album)
            return a != .orderedSame ? a == .orderedAscending
                : b != .orderedSame ? b == .orderedAscending
                : ($0.discNumber, $0.trackNumber) < ($1.discNumber, $1.trackNumber)
        }
        case .album: {
            let a = text($0.album, $1.album)
            return a != .orderedSame ? a == .orderedAscending : ($0.discNumber, $0.trackNumber) < ($1.discNumber, $1.trackNumber)
        }
        case .length: { $0.durationMs < $1.durationMs }
        }
        let sorted = less.map { less in rows.sorted { less(track($0), track($1)) } } ?? rows
        return reversed ? sorted.reversed() : sorted
    }
}

/// The ⇅ menu every song list has: the list's own order, title, artist, album or length,
/// and Reverse.
struct SortMenu: View {
    @Binding var sort: TrackSort
    @Binding var reversed: Bool
    var kind: ItemKind?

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
            Image(systemName: "arrow.up.arrow.down").font(.title3)
                .frame(width: 44, height: 44)
                .contentShape(Rectangle())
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
                Text(item.subtitle).font(.caption).foregroundStyle(.secondary).lineLimit(1)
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
                    if selected { Capsule().fill(.primary) } else { Capsule().fill(.quaternary) }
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
