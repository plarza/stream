import StreamBindings
import AzaUI
import SwiftUI

/// One song in a list.
struct TrackRow: View {
    let track: Track
    var showArt = true
    var number: Int?
    /// Album pages hide the artist when it's the album's own.
    var showArtist = true
    /// Wide song lists (the Mac's playlists) give the album its own column.
    var showAlbum = false
    @Environment(AppModel.self) private var model
    @ScaledMetric(relativeTo: .subheadline) private var numberWidth = 22.0
    @Environment(\.accent) private var accent

    var body: some View {
        HStack(spacing: Metrics.artGap) {
            if let number, !showArt {
                ZStack {
                    // The playing song's bars stand in for its number, so its name stays in line with the rest.
                    if model.player.track?.id == track.id {
                        NowPlayingBars(playing: model.player.status == .playing).foregroundStyle(accent)
                    } else {
                        Text("\(number)").font(.subheadline.monospacedDigit()).foregroundStyle(.primary.opacity(0.6)).lineLimit(1)
                    }
                }
                .frame(width: numberWidth)
            } else if showArt {
                PlayingArt(id: track.id, url: track.art)
            }
            VStack(alignment: .leading, spacing: 2) {
                SongTitle(id: track.id, title: track.title)
                if showArtist {
                    HStack(spacing: 4) {
                        if track.downloadable { DownloadMark(id: track.id, downloaded: track.downloaded) }
                        Text(track.artist).lineLimit(1)
                    }
                    .font(.subheadline)
                    .foregroundStyle(.primary.opacity(0.6)) // on the cover's colour
                }
            }
            .frame(maxWidth: showAlbum ? .infinity : nil, alignment: .leading)
            if showAlbum {
                Text(track.album).font(.subheadline).foregroundStyle(.primary.opacity(0.6)).lineLimit(1)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            Spacer(minLength: 8)
            if !showArtist && track.downloadable { DownloadMark(id: track.id, downloaded: track.downloaded) }
            SongTime(track: track)
        }
        .contentShape(Rectangle())
    }
}

/// How long a song is, or what's left of it while it plays.
struct SongTime: View {
    let track: Track
    @Environment(AppModel.self) private var model
    @Environment(\.onScreen) private var onScreen
    @Environment(\.accent) private var accent

    var body: some View {
        let whole = Double(track.durationMs) / 1000
        Group {
            if model.player.track?.id == track.id {
                TimelineView(.animation(minimumInterval: 1, paused: model.player.status != .playing || !onScreen)) { _ in
                    Text("-" + Format.time(whole - min(whole, model.position()))).foregroundStyle(accent)
                }
            } else {
                Text(Format.time(whole)).foregroundStyle(.primary.opacity(0.6))
            }
        }
        .font(.subheadline.monospacedDigit())
    }
}

/// A song's cover in a list, with the bars over it while it's the one playing.
struct PlayingArt: View {
    let id: String
    let url: String?
    @Environment(AppModel.self) private var model

    var body: some View {
        let current = model.player.track?.id == id
        ArtworkView(url: url, size: 48)
            .overlay {
                if current {
                    ZStack {
                        RoundedRectangle(cornerRadius: Metrics.radius(for: 48), style: .continuous).fill(.black.opacity(0.5))
                        NowPlayingBars(playing: model.player.status == .playing).foregroundStyle(.white)
                    }
                    .transition(.opacity)
                }
            }
            .animation(.snappy(duration: 0.25), value: current)
    }
}

/// A song's title in any list: pink while it's the one playing.
struct SongTitle: View {
    let id: String
    let title: String
    @Environment(\.dynamicTypeSize) private var textSize
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.colorScheme) private var scheme
    @Environment(\.accent) private var picked
    /// With Increase Contrast, a shade that reads as text.
    private var accent: Color { contrast == .increased ? picked.mix(with: scheme == .dark ? .white : .black, by: 0.375) : picked }
    @Environment(AppModel.self) private var model

    var body: some View {
        let current = model.player.track?.id == id
        Text(title)
            .foregroundStyle(current ? accent : .primary)
            .lineLimit(textSize.isAccessibilitySize ? 2 : 1)
        .animation(.snappy(duration: 0.25), value: current)
    }
}

/// Any item (song/album/artist/playlist) as a list row; songs show their length.
struct ItemRow: View {
    let item: Item
    /// Lists of one kind (e.g. Artists) don't need the kind repeated on every row.
    var showSubtitle = true
    /// Wide song lists (the Mac's) give the album its own column.
    var showAlbum = false
    /// The song itself, where the list has it; elsewhere it's looked up.
    var track: Track?
    @State private var found: Track?
    @Environment(AppModel.self) private var model

    var body: some View {
        let song = track ?? found
        HStack(spacing: Metrics.artGap) {
            if item.kind == .track {
                PlayingArt(id: item.id, url: item.art)
            } else {
                ArtworkView(url: item.art, size: 48, circle: item.kind == .artist)
            }
            VStack(alignment: .leading, spacing: 2) {
                if item.kind == .track {
                    SongTitle(id: item.id, title: item.title)
                } else {
                    Text(item.title).lineLimit(1)
                }
                if showSubtitle && !item.subtitle.isEmpty {
                    HStack(spacing: 4) {
                        // A device's own file is "downloaded" in the core, but it's no download.
                        if let song {
                            if song.downloadable { DownloadMark(id: song.id, downloaded: song.downloaded) }
                        } else if item.downloaded {
                            DownloadedBadge()
                        }
                        Text(item.subtitle).lineLimit(1)
                    }
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                }
            }
            .frame(maxWidth: showAlbum ? .infinity : nil, alignment: .leading)
            if showAlbum, let song {
                Text(song.album)
                    .font(.subheadline)
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
            Spacer(minLength: 0)
            if let t = song, t.durationMs > 0 { SongTime(track: t) }
        }
        .contentShape(Rectangle())
        .looksUp(item, track == nil, into: $found)
    }
}

/// Looks up the song an item is, again after downloads finished.
private struct SongLookup: ViewModifier {
    let item: Item
    let on: Bool
    @Binding var found: Track?
    @Environment(AppModel.self) private var model

    private struct Key: Equatable { var id: String?, done: UInt32 }

    func body(content: Content) -> some View {
        content.task(id: Key(id: on && item.kind == .track ? item.id : nil, done: model.downloads.done)) {
            found = on && item.kind == .track ? await model.core.track(id: item.id) : nil
        }
    }
}

private extension View {
    func looksUp(_ item: Item, _ on: Bool, into found: Binding<Track?>) -> some View { modifier(SongLookup(item: item, on: on, found: found)) }
}

/// A square tile for grids (Home pins, recents, artist albums).
struct ItemTile: View {
    let item: Item
    var size: CGFloat
    var showCaption = true

    var body: some View {
        VStack(alignment: .leading, spacing: 6) {
            ArtworkView(url: item.art, size: size, circle: item.kind == .artist)
            if showCaption {
                VStack(alignment: .leading, spacing: 1) {
                    Text(item.title).font(.footnote.weight(.medium)).lineLimit(1)
                    Text(item.subtitle).font(.caption).foregroundStyle(.secondary).lineLimit(1)
                }
                .frame(width: size, alignment: .leading)
            }
        }
    }
}

/// Three bars marking the playing song. They dance on their own gentle waves,
/// with the music setting how big and how quick (loudness) and kicking them up
/// on each beat, redrawn 30 times a second: smooth for bars 14 points high, at a quarter of a ProMotion
/// screen's frames. Paused, or where no one sees them, they rest in a little staircase.
struct NowPlayingBars: View {
    var playing: Bool
    @Environment(\.onScreen) private var onScreen
    private static let rest: [CGFloat] = [0.45, 0.8, 0.6]

    var body: some View {
        TimelineView(.animation(minimumInterval: 1.0 / 30, paused: !playing || !onScreen)) { ctx in
            let levels = playing ? BarMotion.shared.heights(at: ctx.date).map { CGFloat($0) } : Self.rest
            HStack(alignment: .bottom, spacing: 2) {
                ForEach(0..<3, id: \.self) { i in
                    RoundedRectangle(cornerRadius: 1.5, style: .continuous)
                        .frame(width: 3, height: max(3, 14 * levels[i]))
                }
            }
            .frame(width: 13, height: 14, alignment: .bottom)
        }
        .animation(.spring(duration: 0.4, bounce: 0.3), value: playing)
        .hearsMusic(playing && onScreen)
        .accessibilityHidden(true)
    }
}

/// Has the core keep what's being heard while this is on screen and moves with it.
private struct Hearing: ViewModifier {
    let on: Bool
    @State private var watching = false

    func body(content: Content) -> some View {
        content
            .onAppear { set(on) }
            .onChange(of: on) { set(on) }
            .onDisappear { set(false) }
    }

    private func set(_ on: Bool) {
        guard on != watching else { return }
        watching = on
        AppModel.shared.audio.meter.watch(on)
    }
}

extension View {
    func hearsMusic(_ on: Bool) -> some View { modifier(Hearing(on: on)) }
}

/// Turns the meter into bar heights. The levels only steer the bars: a smooth
/// loudness envelope sets their reach and speed, bass onsets give a kick, and
/// each bar rides its own pair of slow waves so they never move in lockstep.
/// Shared, so every set of bars on screen moves together.
@MainActor
final class BarMotion {
    static let shared = BarMotion()
    private var energy: Float = 0
    private var ceiling: Float = 0.5
    private var bassSlow: Float = 0
    private var kick: Float = 0
    private var phase: Float = 0
    private var shown: [Float] = [0.45, 0.8, 0.6]
    private var last = Date.distantPast
    private let speeds: [Float] = [1.0, 1.43, 0.79]
    private let offsets: [Float] = [0, 2.1, 4.3]
    private let kicks: [Float] = [0.8, 1, 0.65]

    func heights(at date: Date) -> [Float] {
        let dt = Float(min(max(date.timeIntervalSince(last), 0), 0.05))
        guard dt > 0 else { return shown }
        last = date
        let raw = AppModel.shared.audio.meter.levels
        let loud = (raw.0 + raw.1 + raw.2) / 3
        // Loudness against the song's own recent peak, eased in and out.
        ceiling = max(loud, ceiling - 0.08 * dt, 0.25)
        let target = min(loud / ceiling, 1)
        energy += (target - energy) * (1 - exp(-(target > energy ? 10 : 3) * dt))
        // A beat: bass jumping above where it's been lately.
        bassSlow += (raw.0 - bassSlow) * (1 - exp(-4 * dt))
        kick = max(kick * exp(-7 * dt), min(max(raw.0 - bassSlow, 0) * 6, 1))
        phase += dt * (2.2 + 3.5 * energy)
        for i in 0..<3 {
            let p = phase * speeds[i] + offsets[i]
            let wave = 0.5 + 0.3 * sin(p) + 0.2 * sin(p * 2.37 + offsets[i] * 1.7)
            let goal = 0.22 + 0.78 * min(energy * (0.35 + 0.65 * wave) + 0.4 * kick * kicks[i], 1)
            shown[i] += (goal - shown[i]) * (1 - exp(-18 * dt))
        }
        return shown
    }
}

/// Long-press actions shared by every list and grid.
struct ItemMenu: ViewModifier {
    let item: Item
    /// The song itself, where the list has it; elsewhere it's looked up.
    var track: Track?
    /// What it acts on, when that's more than the item: all the songs picked.
    var songs: (() async -> SongList)?
    /// In one of your playlists: takes it out.
    var remove: (() -> Void)?
    @State private var found: Track?

    func body(content: Content) -> some View {
        content
            .contextMenu { SongMenu(item: item, track: track ?? found, songs: songs, remove: remove) }
            .looksUp(item, track == nil, into: $found)
    }
}

/// What can be done with an item, for a long press or a "…".
struct SongMenu: View {
    let item: Item
    var track: Track?
    var songs: (() async -> SongList)?
    var remove: (() -> Void)?
    @Environment(AppModel.self) private var model

    var body: some View {
        Button { model.play(item) } label: { Label("Play", systemImage: "play") }
            .accessibilityIdentifier("menu.play")
        if item.isCollection {
            Button { model.play(item, shuffle: true) } label: { Label("Shuffle", systemImage: "shuffle") }
        }
        Divider()
        Button { Task { model.playNext(await chosen()) } } label: { Label("Play Next", systemImage: "text.line.first.and.arrowtriangle.forward") }
            .accessibilityIdentifier("menu.playNext")
        Button { Task { model.playLater(await chosen()) } } label: { Label("Play Later", systemImage: "text.line.last.and.arrowtriangle.forward") }
            .accessibilityIdentifier("menu.playLater")
        if item.kind != .artist, item.kind != .show {
            AddToPlaylistMenu(songs: chosen).accessibilityIdentifier("menu.addToPlaylist")
        }
        if let remove {
            Button(role: .destructive, action: remove) { Label("Remove from Playlist", systemImage: "minus.circle") }
                .accessibilityIdentifier("menu.removeFromPlaylist")
        }
        if let t = track {
            Divider()
            if t.artists.count > 1 {
                Menu {
                    ForEach(t.artists, id: \.id) { a in
                        Button(a.name) { model.openArtist(a, source: t.source) }
                    }
                } label: { Label("Go to Artist", systemImage: "music.mic") }
            } else if t.artistId != nil {
                Button { model.openArtist(of: t) } label: { Label("Go to Artist", systemImage: "music.mic") }
            }
            if t.albumId != nil {
                Button { model.openAlbum(of: t) } label: { Label("Go to Album", systemImage: "square.stack") }
            }
            #if os(macOS)
            // Local files and downloaded songs can be revealed in Finder.
            if (t.source == .local && !t.remote) || t.downloaded {
                Button { model.showInFinder(t) } label: { Label("Show in Finder", systemImage: "folder") }
                    .accessibilityIdentifier("menu.showInFinder")
            }
            #endif
        }
        if let downloaded = downloadState {
            Button { model.setDownloaded(item, !downloaded) } label: {
                Label(downloaded ? "Remove Download" : "Download", systemImage: downloaded ? "arrow.down.circle.fill" : "arrow.down.circle")
            }
            .accessibilityIdentifier(downloaded ? "menu.removeDownload" : "menu.download")
        }
        Divider()
        let pinned = model.isPinned(item.id)
        Button { model.togglePin(item) } label: { Label(pinned ? "Unpin" : "Pin", systemImage: pinned ? "pin.slash" : "pin") }
            .accessibilityIdentifier(pinned ? "menu.unpin" : "menu.pin")
    }

    /// Whether it's downloaded, for songs and collections that can be; nil for the rest
    /// (artists, and a device's own files).
    private var downloadState: Bool? {
        switch item.kind {
        case .track: track.flatMap { $0.downloadable ? $0.downloaded : nil }
        case .album, .playlist: item.downloaded
        default: nil
        }
    }

    private func chosen() async -> SongList { await songs?() ?? item.songs }
}

extension View {
    func itemMenu(_ item: Item) -> some View { modifier(ItemMenu(item: item)) }

    func trackMenu(_ track: Track, songs: (() async -> SongList)? = nil, remove: (() -> Void)? = nil) -> some View {
        modifier(ItemMenu(item: track.item, track: track, songs: songs, remove: remove))
    }
}

extension View {
    /// Swiped right, a song plays next; left, after what's queued.
    func queueSwipe(_ songs: SongList) -> some View {
        swipeActions(edge: .leading) {
            Button { AppModel.shared.playNext(songs) } label: { Label("Play Next", systemImage: "text.line.first.and.arrowtriangle.forward") }.tint(.indigo)
        }
        .swipeActions(edge: .trailing) {
            Button { AppModel.shared.playLater(songs) } label: { Label("Play Later", systemImage: "text.line.last.and.arrowtriangle.forward") }.tint(.orange)
        }
    }
}

#if os(iOS)
/// A song in a page pulled to the right plays next, as a swipe does in the lists; pulled to the left in your
/// own playlist, it's taken out.
private struct PullToQueue: ViewModifier {
    let songs: SongList
    let remove: (() -> Void)?
    @State private var pulled: CGFloat = 0
    private let enough: CGFloat = 72

    func body(content: Content) -> some View {
        content
            .offset(x: pulled)
            .background(alignment: .leading) {
                if pulled > 0 {
                    Label("Next", systemImage: "text.line.first.and.arrowtriangle.forward")
                        .font(.subheadline.weight(.semibold)).foregroundStyle(.white).lineLimit(1).fixedSize()
                        .opacity(pulled >= enough ? 1 : 0.6)
                        .frame(width: pulled).frame(maxHeight: .infinity)
                        .background(.tint)
                        .clipped()
                }
            }
            .background(alignment: .trailing) {
                if pulled < 0 {
                    Label("Remove", systemImage: "minus.circle")
                        .font(.subheadline.weight(.semibold)).foregroundStyle(.white).lineLimit(1).fixedSize()
                        .opacity(-pulled >= enough ? 1 : 0.6)
                        .frame(width: -pulled).frame(maxHeight: .infinity)
                        .background(.red)
                        .clipped()
                }
            }
            .simultaneousGesture(DragGesture(minimumDistance: 24).onChanged { v in
                // Up and down is the page's, and the screen's edge is Back's.
                let across = v.translation.width
                guard v.startLocation.x > 32, pulled != 0 || abs(across) > 2 * abs(v.translation.height) else { return }
                let before = abs(pulled)
                pulled = across > 0 ? min(112, max(0, across - 24)) : remove == nil ? 0 : max(-128, min(0, across + 24))
                if before < enough, abs(pulled) >= enough { Haptics.tap() }
            }.onEnded { _ in
                if pulled >= enough { AppModel.shared.playNext(songs) }
                if pulled <= -enough { remove?() }
                withAnimation(.press) { pulled = 0 }
            })
            .accessibilityAction(named: "Play Next") { AppModel.shared.playNext(songs) }
    }
}

extension View {
    func pullToQueue(_ songs: SongList, remove: (() -> Void)? = nil) -> some View { modifier(PullToQueue(songs: songs, remove: remove)) }
}
#endif

/// A song's artists, each name opening its own page ("A, B & C" stays one line of text).
struct ArtistLinks: View {
    let track: Track
    @Environment(AppModel.self) private var model

    var body: some View {
        Text(text)
            .environment(\.openURL, OpenURLAction { url in
                guard let a = track.artists.first(where: { Self.url($0) == url }) else { return .discarded }
                model.openArtist(a, source: track.source)
                return .handled
            })
    }

    private var text: AttributedString {
        // No artist pages (a local file with no match): the plain credit.
        guard !track.artists.isEmpty else { return AttributedString(track.artist) }
        var out = AttributedString()
        for (i, a) in track.artists.enumerated() {
            if i > 0 { out += AttributedString(i == track.artists.count - 1 ? " & " : ", ") }
            var name = AttributedString(a.name)
            name.link = Self.url(a)
            out += name
        }
        return out
    }

    private static func url(_ a: ArtistCredit) -> URL? {
        URL(string: "network-aza-stream://open?id=\(a.id.addingPercentEncoding(withAllowedCharacters: .alphanumerics) ?? a.id)")
    }
}
