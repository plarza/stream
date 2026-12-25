import StreamBindings
import SwiftUI

/// The Library's sections, and the two that Uploads has inside.
enum LibrarySection: Hashable, Identifiable {
    case playlists, artists, albums, uploads, uploadedAlbums, uploadedArtists, downloaded, podcasts

    var id: Self { self }

    /// Sections of covers.
    var shelf: Shelf? {
        switch self {
        case .playlists: .playlists
        case .artists: .artists
        case .albums: .albums
        case .uploadedAlbums: .uploadedAlbums
        case .uploadedArtists: .uploadedArtists
        case .podcasts: .podcasts
        case .uploads, .downloaded: nil
        }
    }

    /// Sections of songs.
    var songs: SongList? { self == .uploads ? .uploads : self == .downloaded ? .downloaded : nil }

    var title: String {
        switch self {
        case .playlists: "Playlists"
        case .artists: "Artists"
        case .albums: "Albums"
        case .uploads: "Uploads"
        case .uploadedAlbums: "Uploaded Albums"
        case .uploadedArtists: "Uploaded Artists"
        case .downloaded: "Downloaded"
        case .podcasts: "Podcasts"
        }
    }

    var symbol: String {
        switch self {
        case .playlists: "music.note.list"
        case .artists: "music.mic"
        case .albums: "square.stack"
        case .uploads: "arrow.up.circle"
        case .uploadedAlbums: "square.stack"
        case .uploadedArtists: "music.mic"
        case .downloaded: "arrow.down.circle"
        case .podcasts: Item.showSymbol
        }
    }

    var isSongs: Bool { songs != nil }

    /// Uploads' own pills: its songs, the albums they make up and their artists.
    var parts: [(String, LibrarySection)] {
        self == .uploads ? [("Songs", .uploads), ("Albums", .uploadedAlbums), ("Artists", .uploadedArtists)] : []
    }

    static let ordered: [LibrarySection] = [.playlists, .podcasts, .artists, .albums, .uploads, .downloaded]
}

/// A Library page that isn't one of the core's sections.
enum LibraryPage: Hashable { case history }

/// The Library tab, laid out like Apple Music's: a glyph column, the name in
/// title type, hairlines that start at the text, nothing above the first row.
struct LibraryView: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        List {
            Group {
                ForEach(LibrarySection.ordered) { s in
                    NavigationLink(value: s) { Self.row(s.title, s.symbol, progress: s == .downloaded ? downloading : nil) }
                        .accessibilityIdentifier("library.\(s.title)")
                }
                NavigationLink(value: LibraryPage.history) { Self.row("History", "clock") }
                    .accessibilityIdentifier("library.History")
            }
            .listRowInsets(EdgeInsets(top: 0, leading: Metrics.page, bottom: 0, trailing: Metrics.page))
            .listSectionSeparator(.hidden, edges: .top)
        }
        .listStyle(.plain)
    }

    /// How far the download queue is, while there is one.
    private var downloading: Double? {
        let d = model.downloads
        return d.total > 0 ? (Double(d.done) + Double(d.progress)) / Double(d.total) : nil
    }

    private static func row(_ title: String, _ symbol: String, progress: Double? = nil) -> some View {
        HStack(spacing: 0) {
            Image(systemName: symbol)
                .font(.system(size: 22))
                .foregroundStyle(.primary)
                .frame(width: 30)
            Text(title)
                .font(.title3)
                .padding(.leading, 11)
                .alignmentGuide(.listRowSeparatorLeading) { $0[.leading] }
            if let progress {
                Spacer(minLength: 8)
                ProgressRing(value: progress, lineWidth: 2.2)
                    .frame(width: 18, height: 18)
                    .accessibilityLabel("Downloading")
            }
        }
        .frame(minHeight: 52)
    }
}

/// One library section, filtered by the search field (the Mac window's, or the page's own on
/// iPhone). The library finds and sorts; what's here is only the part near the screen.
struct SectionView: View {
    let section: LibrarySection
    /// The Mac window's search field, when it is searching this section.
    var filter = ""
    @Environment(AppModel.self) private var model
    /// Uploads' pill picked (its songs, albums or artists); the section itself elsewhere.
    @State private var part: LibrarySection
    @State private var covers = Listed<Item>()
    @State private var songs = Listed<SongRow>()
    /// What the lists show now, so coming back to the page doesn't ask again.
    @State private var showing: Asked?
    @State private var typed = ""
    @AppStorage private var sort: TrackSort
    @AppStorage private var reversed: Bool
    #if os(macOS)
    @State private var selection = SongSelection()
    #endif

    private struct Asked: Equatable { var part: LibrarySection, order: SongOrder, off: [Service] }

    init(section: LibrarySection, filter: String = "") {
        self.section = section
        self.filter = filter
        _part = State(initialValue: section)
        _sort = AppStorage(wrappedValue: .playlist, "\(section.title)Sort")
        _reversed = AppStorage(wrappedValue: false, "\(section.title)SortReversed")
    }

    private var query: String {
        (filter.isEmpty ? typed : filter).trimmingCharacters(in: .whitespaces)
    }

    private var order: SongOrder {
        SongOrder(sort: part.isSongs ? sort.core : .own, reversed: part.isSongs && reversed, find: query)
    }

    private var isEmpty: Bool { part.isSongs ? songs.isEmpty : covers.isEmpty }

    var body: some View {
        Group {
            if part.isSongs { list } else { grid }
        }
        .navigationTitle(section.title)
        #if os(iOS)
        .toolbar {
            if section == .playlists {
                ToolbarItem(placement: .primaryAction) { NewPlaylistMenu().tint(.primary) }
            }
            if part.isSongs {
                ToolbarItem(placement: .primaryAction) { SortMenu(sort: $sort, reversed: $reversed, inBar: true).tint(.primary) }
            }
        }
        // Always showing, not tucked away until you pull the list down.
        .searchable(text: $typed, placement: .navigationBarDrawer(displayMode: .always), prompt: "Search \(section.title)")
        #endif
        .overlay {
            if isEmpty && !(section == .downloaded && model.downloads.total > 0) {
                if query.isEmpty {
                    ContentUnavailableView {
                        Label(emptyText, systemImage: section.symbol)
                    } actions: {
                        // What isn't saved may well be among his own files.
                        if section == .albums || section == .artists {
                            Button("See Uploads") { model.libraryRequest = .uploads }.buttonStyle(.glass)
                        }
                    }
                } else {
                    ContentUnavailableView.search(text: query)
                }
            }
        }
        .onChange(of: Asked(part: part, order: order, off: model.preferences.servicesOff), initial: true) { _, now in ask(now) }
        #if os(iOS)
        .refreshable { await model.refreshSpotify() }
        #endif
    }

    /// Uploads' pills: Songs, Albums, Artists.
    @ViewBuilder
    private var pills: some View {
        if !section.parts.isEmpty {
            HStack(spacing: 8) {
                ForEach(section.parts, id: \.1) { title, p in
                    ReleasePill(title: title, selected: part == p) {
                        withAnimation(.snappy) { part = p }
                    }
                }
            }
        }
    }

    #if os(macOS)
    /// The Mac draws song lists itself: AppKit's table ignores the window's insets,
    /// and these rows bring their own hover highlight.
    private var list: some View {
        ScrollView {
            LazyVStack(alignment: .leading, spacing: 2) {
                HStack(alignment: .firstTextBaseline) {
                    PageTitle(text: section.title)
                    Spacer()
                    SortMenu(sort: $sort, reversed: $reversed)
                }
                .padding(.horizontal, 18)
                pills.padding(.horizontal, 18).padding(.bottom, 8)
                if section == .downloaded { DownloadQueueView().padding(.horizontal, 18).padding(.bottom, 8) }
                ForEach(songs.places) { place in
                    let i = place.at
                    Group {
                        if let row = songs[i] {
                            ItemRow(item: row.track.item, showAlbum: true, track: row.track)
                                .padding(.horizontal, 18)
                                .padding(.vertical, 7)
                                .pickable(i, in: selection) { play(row) }
                                .accessibilityIdentifier("row.\(row.track.title)")
                                .trackMenu(row.track, songs: { await picked(or: i) })
                        } else {
                            Color.clear.frame(height: 62)
                        }
                    }
                    .onAppear { songs.appear(i) }
                }
            }
            .songClipboard(selection, count: songs.total ?? 0, tracks: tracks)
            .padding(.leading, Metrics.page - 18)
            .padding(.trailing, Metrics.pageTrailing - 18)
            .padding(.bottom, 120)
        }
    }
    #else
    private var list: some View {
        List {
            if !section.parts.isEmpty {
                pills.listRowSeparator(.hidden).listRowInsets(EdgeInsets(top: 8, leading: Metrics.page, bottom: 8, trailing: Metrics.page))
            }
            if section == .downloaded {
                DownloadQueueView().listRowSeparator(.hidden).listRowInsets(EdgeInsets(top: 8, leading: Metrics.page, bottom: 8, trailing: Metrics.page))
            }
            ForEach(songs.places) { place in
                Group {
                    if let row = songs[place.at] {
                        SwipeRow { model.playNext(.these(ids: [row.track.id])) } row: {
                            Button { play(row) } label: { ItemRow(item: row.track.item, track: row.track) }
                                .buttonStyle(.plain)
                                .accessibilityIdentifier("row.\(row.track.title)")
                                .trackMenu(row.track)
                        }
                    } else {
                        Color.clear.frame(height: 48)
                    }
                }
                .onAppear { songs.appear(place.at) }
                .listRowSeparator(.hidden)
                .listRowInsets(EdgeInsets(top: 6, leading: 0, bottom: 6, trailing: 0))
                .listRowBackground(Color.clear)
            }
        }
        .listStyle(.plain)
    }
    #endif

    /// Albums, artists and playlists: covers (artists in circles) with their names below.
    private var grid: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 8) {
                HStack(alignment: .firstTextBaseline) {
                    PageTitle(text: section.title)
                    #if os(macOS)
                    if section == .playlists {
                        NewPlaylistMenu()
                            .labelStyle(.iconOnly)
                            .menuIndicator(.hidden)
                            .font(.title3.weight(.semibold))
                            .fixedSize()
                    }
                    #endif
                }
                pills.padding(.bottom, 4)
                LazyVGrid(columns: [GridItem(.adaptive(minimum: Self.tileMinimum, maximum: 240), spacing: 16, alignment: .top)], spacing: 22) {
                    ForEach(covers.places) { place in
                        Group {
                            if let item = covers[place.at] {
                                NavigationLink(value: item) { GridTile(item: item) }
                                    .buttonStyle(.pressable)
                                    .itemMenu(item)
                                    .accessibilityIdentifier("row.\(item.title)")
                            } else {
                                Color.clear.aspectRatio(0.8, contentMode: .fit)
                            }
                        }
                        .onAppear { covers.appear(place.at) }
                    }
                }
                .padding(.top, 4)
            }
            .padding(.horizontal, Metrics.page)
            .padding(.bottom, 120)
        }
    }

    #if os(macOS)
    private static let tileMinimum: CGFloat = 160
    #else
    private static let tileMinimum: CGFloat = 150
    #endif

    private var emptyText: String {
        switch section {
        case .downloaded: "Nothing downloaded"
        case .uploads: "No uploads yet"
        case .albums: "No saved albums"
        case .artists: "No followed artists"
        default: "No \(section.title.lowercased())"
        }
    }

    private func ask(_ now: Asked) {
        guard now != showing else { return }
        // Sorted another way, the songs move to where they go.
        let sorted = showing.map { $0.part == now.part && $0.order.find == now.order.find } ?? false
        showing = now
        let core = model.core!
        if let list = now.part.songs {
            songs.follow(animated: sorted, near: { Near(core.placedSongs(list: list, order: now.order)) }) { await core.songs(list: list, order: now.order) }
        } else if let shelf = now.part.shelf {
            covers.follow(near: { Near(core.placedItems(shelf: shelf, find: now.order.find)) }) { await core.shelf(shelf: shelf, find: now.order.find) }
        }
    }

    /// Plays the songs as listed (searched and sorted) from this one on.
    private func play(_ row: SongRow) {
        guard let list = part.songs else { return }
        model.play(list, order, at: row.key)
    }

    #if os(macOS)
    private func tracks(_ at: [Int]) async -> [SongRow] {
        guard let list = part.songs else { return [] }
        return await model.core.rows(list: list, order: order, at: at.map(UInt32.init))
    }

    /// A long-press on a picked song acts on every picked song.
    private func picked(or i: Int) async -> SongList {
        .these(ids: await tracks(selection.keys.contains(i) ? selection.keys.sorted() : [i]).map(\.track.id))
    }
    #endif
}

/// A cover filling its grid cell, with the name below (artists: a centered
/// name under a circle; albums: title and artist).
struct GridTile: View {
    let item: Item

    var body: some View {
        let artist = item.kind == .artist
        VStack(alignment: artist ? .center : .leading, spacing: 8) {
            GeometryReader { geo in
                ArtworkView(url: item.art, size: geo.size.width, circle: artist)
            }
            .aspectRatio(1, contentMode: .fit)
            VStack(alignment: artist ? .center : .leading, spacing: 1) {
                Text(item.title)
                    .font(.subheadline.weight(.medium))
                    .foregroundStyle(.primary)
                if !artist {
                    Text(item.subtitle).font(.footnote).foregroundStyle(.primary.opacity(0.6))
                }
            }
            .lineLimit(1)
            .multilineTextAlignment(artist ? .center : .leading)
            .frame(maxWidth: .infinity, alignment: artist ? .center : .leading)
        }
        .contentShape(Rectangle())
    }
}
