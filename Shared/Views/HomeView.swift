import StreamBindings
import SwiftUI

/// Pinned grid (albums, songs, artists, playlists) and recents.
struct HomeView: View {
    @Environment(AppModel.self) private var model
    var columns = 4
    @Environment(\.dynamicTypeSize) private var textSize
    @Environment(\.accent) private var accent
    @Namespace private var pins

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 8) {
                PageTitle(text: "Home")
                let home = model.home ?? Home(pins: [], recents: [], artists: [], albums: [], songs: [])
                if model.home != nil, home.pins.isEmpty && home.recents.isEmpty && home.songs.isEmpty {
                    empty
                }
                if !home.pins.isEmpty {
                    LazyVGrid(columns: Array(repeating: GridItem(.flexible(), spacing: 12), count: textSize.isAccessibilitySize ? 2 : columns), spacing: 14) {
                        ForEach(home.pins) { item in
                            pinTile(item)
                                .accessibilityIdentifier("pin.\(item.title)")
                                .transition(.scale(scale: 0.85).combined(with: .opacity))
                        }
                    }
                    .animation(.player, value: home.pins.map(\.id))
                    .padding(.top, 4)
                }
                #if os(macOS)
                recentShelves(home)
                #else
                if !home.recents.isEmpty {
                    Text("Recents")
                        .font(.title3.weight(.bold))
                        .padding(.top, 20)
                    LazyVStack(spacing: 0) {
                        ForEach(home.recents) { item in
                            HStack(spacing: 0) {
                                link(item) { ItemRow(item: item).padding(.vertical, 6) }
                                    .accessibilityIdentifier("recent.\(item.title)")
                                if item.kind != .track { PlayButton(item: item) }
                            }
                            .scrollPolish()
                        }
                    }
                }
                #endif
            }
            .padding(.horizontal, Metrics.page)
            .padding(.bottom, 120)
        }
        #if os(iOS)
        .refreshable { await model.refreshSpotify() }
        #endif
    }

    /// The Mac's room: what you played lately, a shelf per kind.
    @ViewBuilder
    private func recentShelves(_ home: Home) -> some View {
        if !home.artists.isEmpty {
            heading("Recent artists")
            shelf(home.artists) { item in
                VStack(spacing: 8) {
                    ArtworkView(url: item.art, size: 150, circle: true).playsOnHover(item)
                    Text(item.title).font(.footnote.weight(.medium)).lineLimit(1)
                }
                .foregroundStyle(.primary)
            }
        }
        if !home.albums.isEmpty {
            heading("Recent albums")
            shelf(home.albums) { ReleaseTile(item: $0) }
        }
        if !home.songs.isEmpty {
            heading("Recent songs")
            LazyVGrid(columns: [GridItem(.flexible(), spacing: 24), GridItem(.flexible(), spacing: 24)], alignment: .leading, spacing: 0) {
                ForEach(home.songs.prefix(8)) { item in
                    link(item) { ItemRow(item: item).padding(.vertical, 6) }
                        .accessibilityIdentifier("recent.\(item.title)")
                }
            }
        }
        let playlists = home.recents.filter { $0.kind == .playlist || $0.kind == .show }
        if !playlists.isEmpty {
            heading("Recent playlists")
            shelf(playlists) { ReleaseTile(item: $0) }
        }
    }

    private func heading(_ text: String) -> some View {
        Text(text).font(.title3.weight(.bold)).padding(.top, 24).padding(.bottom, 4)
    }

    /// One row of tiles that scrolls sideways, flush with the page's margin.
    private func shelf(_ items: [Item], @ViewBuilder tile: @escaping (Item) -> some View) -> some View {
        ScrollView(.horizontal, showsIndicators: false) {
            LazyHStack(alignment: .top, spacing: 16) {
                ForEach(items) { item in
                    link(item) { tile(item).frame(width: 150) }
                        .accessibilityIdentifier("recent.\(item.title)")
                }
            }
            .padding(.horizontal, Metrics.page)
        }
        .padding(.horizontal, -Metrics.page)
        .scrollClipDisabled()
    }

    /// It, or something from it, is what's on.
    private func plays(_ item: Item) -> Bool { model.player.track != nil && (model.player.contextId == item.id || model.player.track?.id == item.id) }

    private func pinTile(_ item: Item) -> some View {
        link(item) {
            VStack(spacing: 6) {
                GeometryReader { geo in
                    ArtworkView(url: item.art, size: geo.size.width, circle: item.kind == .artist)
                }
                .aspectRatio(1, contentMode: .fit)
                .overlay(alignment: .bottomTrailing) {
                    if item.kind == .track, !plays(item) {
                        Image(systemName: "play.fill")
                            .font(.caption2)
                            .padding(6)
                            .glassEffect(.regular, in: .circle)
                            .padding(4)
                    }
                }
                .playsOnHover(item)
                .overlay(alignment: .bottomTrailing) {
                    if plays(item) {
                        NowPlayingBars(playing: model.player.status == .playing)
                            .foregroundStyle(.white)
                            .padding(7)
                            .background(accent, in: .circle)
                            .padding(4)
                    }
                }
                Text(item.title).font(.caption.weight(.medium)).lineLimit(1)
                    .foregroundStyle(plays(item) ? AnyShapeStyle(accent) : AnyShapeStyle(.primary))
            }
            .accessibilityElement(children: .ignore)
            .accessibilityLabel(item.title)
        }
    }

    @ViewBuilder
    private func link(_ item: Item, @ViewBuilder label: () -> some View) -> some View {
        if item.kind == .track {
            Button { model.play(item) } label: { label() }
                .buttonStyle(.pressable)
                .itemMenu(item)
        } else {
            NavigationLink(value: item) { label() }
                .buttonStyle(.pressable)
                .itemMenu(item)
        }
    }

    private var empty: some View {
        ContentUnavailableView {
            Label("Nothing pinned yet", systemImage: "pin")
        } actions: {
            #if os(iOS)
            if !model.account.spotifyWeb {
                Button("Connect Spotify") { model.showSettings = true }
                    .buttonStyle(.glassProminent)
                    .accessibilityIdentifier("home.connectSpotify")
            }
            #endif
        }
        .padding(.top, 80)
    }
}

/// Plays an album, playlist or artist from its row, without opening it. Pauses it while it's what plays.
struct PlayButton: View {
    let item: Item
    @Environment(AppModel.self) private var model
    @Environment(\.accent) private var accent

    var body: some View {
        let current = model.player.contextId == item.id && model.player.track != nil
        let playing = current && model.player.status == .playing
        Button { if current { model.toggle() } else { model.play(item) } } label: {
            Image(systemName: playing ? "pause.fill" : "play.fill")
                .font(.body)
                .foregroundStyle(current ? AnyShapeStyle(accent) : AnyShapeStyle(.primary.opacity(0.7)))
                .contentTransition(.symbolEffect(.replace))
                .frame(width: 44, height: 44)
                .contentShape(Rectangle())
        }
        .buttonStyle(.pressable)
        .accessibilityLabel("\(playing ? "Pause" : "Play") \(item.title)")
        .accessibilityIdentifier("play.\(item.title)")
    }
}

extension View {
    /// On a Mac, a play button on the cover while the pointer is over it.
    @ViewBuilder func playsOnHover(_ item: Item) -> some View {
        #if os(macOS)
        if item.kind == .track { self } else { modifier(HoverPlay(item: item)) }
        #else
        self
        #endif
    }
}

#if os(macOS)
private struct HoverPlay: ViewModifier {
    let item: Item
    @State private var over = false
    @Environment(AppModel.self) private var model

    func body(content: Content) -> some View {
        let current = model.player.contextId == item.id && model.player.track != nil
        let playing = current && model.player.status == .playing
        content
            .overlay(alignment: item.kind == .artist ? .center : .bottomTrailing) {
                if over || playing {
                    Button { if current { model.toggle() } else { model.play(item) } } label: {
                        Image(systemName: playing ? "pause.fill" : "play.fill").font(.body).frame(width: 20, height: 20)
                    }
                    .buttonStyle(.glass)
                    .buttonBorderShape(.circle)
                    .padding(8)
                    .transition(.opacity.combined(with: .scale(scale: 0.8)))
                    .accessibilityLabel("\(playing ? "Pause" : "Play") \(item.title)")
                }
            }
            .onHover { h in withAnimation(.press) { over = h } }
    }
}
#endif
