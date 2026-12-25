import StreamBindings
import AzaUI
import AVKit
import SwiftUI

/// Immersive Now Playing: the cover blurred edge to edge behind everything,
/// the big cover (which shrinks to a header for lyrics and queue), then the
/// scrubber and transport on the blurred art.
struct NowPlayingView: View {
    @Environment(AppModel.self) private var model
    @Namespace private var art
    @AppStorage("visualizer") private var visualizer = true
    /// Reading along, the buttons are away until he touches the words.
    @State private var away = false
    @State private var touches = 0
    var compact = false

    private var track: Track? { model.player.track }
    private var playing: Bool { model.player.status == .playing }
    private let smallArt: CGFloat = 60

    var body: some View {
        GeometryReader { geo in
            ZStack {
                ImmersiveBackground(url: track?.art, palette: model.accent)
                if visualizer { NowPlayingVisualizer(url: track?.art).transition(.opacity) }
                VStack(spacing: 0) {
                    #if os(iOS)
                    Capsule().fill(.white.opacity(0.35)).frame(width: 38, height: 5).padding(.top, 8)
                    #else
                    // Room for the window's close chevron above.
                    Color.clear.frame(height: 40)
                    #endif
                    if isWide(geo.size) {
                        sideBySide(height: geo.size.height)
                    } else {
                        content(width: min(geo.size.width - Metrics.nowPlaying * 2, 520), height: geo.size.height)
                            .frame(maxWidth: 520)
                    }
                }
                .frame(maxWidth: .infinity)
                .padding(.horizontal, Metrics.nowPlaying)
                .padding(.bottom, 12)
            }
        }
        .environment(\.colorScheme, .dark)
        .foregroundStyle(.white)
    }

    /// A Mac's window has room for the player and the lyrics or queue next to each other.
    private func isWide(_ size: CGSize) -> Bool {
        #if os(macOS)
        model.nowPlayingMode != .artwork && size.width >= 900
        #else
        false
        #endif
    }

    private func sideBySide(height: CGFloat) -> some View {
        let cover = max(160, min(400, height - 380))
        return HStack(alignment: .center, spacing: 72) {
            VStack(spacing: 0) {
                Spacer(minLength: 0)
                artSlot(cover)
                titleRow.padding(.top, 28)
                Scrubber().padding(.top, 22)
                Transport().padding(.top, 14).padding(.bottom, 18)
                bottomBar
                Spacer(minLength: 0)
            }
            .frame(width: 420)
            .overlay { self.cover(size: cover, expanded: true) }
            panel
                .frame(maxWidth: 640)
        }
        .animation(.player, value: model.nowPlayingMode)
    }

    /// The lyrics or the queue, fading at its edges.
    private var panel: some View {
        Group {
            if model.nowPlayingMode == .lyrics { LyricsView(track: track) { touches += 1 } } else { QueueView() }
        }
        .transition(.asymmetric(insertion: .opacity.combined(with: .move(edge: .bottom)), removal: .opacity))
        .mask(LinearGradient(stops: [.init(color: .clear, location: 0), .init(color: .black, location: 0.06), .init(color: .black, location: 0.9), .init(color: .clear, location: 1)], startPoint: .top, endPoint: .bottom))
    }

    /// What's playing from, and the way back there.
    @ViewBuilder
    private var source: some View {
        if let title = model.player.contextTitle, model.player.contextId != nil, title != track?.album || track?.albumId != model.player.contextId {
            Button { model.openContext() } label: {
                Text("From \(title)").font(.footnote.weight(.semibold)).lineLimit(1)
                    .foregroundStyle(.white.opacity(0.8))
                    .padding(.horizontal, 16).frame(minHeight: 44).contentShape(Rectangle())
            }
            .buttonStyle(.pressable)
            .accessibilityIdentifier("nowPlaying.source")
        }
    }

    @ViewBuilder
    private func content(width: CGFloat, height: CGFloat) -> some View {
        let mode = model.nowPlayingMode
        // Leave room for the title, scrubber and controls below.
        let big = max(160, min(width - Metrics.coverInset * 2, height - 400))
        VStack(spacing: 0) {
            if mode == .artwork {
                source.padding(.top, 4)
                Spacer(minLength: 12)
                artSlot(big)
                Spacer(minLength: 20)
                titleRow
                    .transition(.opacity)
            } else {
                compactHeader
                    .padding(.top, 18)
                    .transition(.opacity)
                panel
            }
            // Reading, the words get the room; every control stays where the thumb knows it.
            let reading = mode != .artwork
            Scrubber()
                .padding(.top, reading ? 8 : 22)
            if !(away && mode == .lyrics) {
                VStack(spacing: 0) {
                    Transport(size: reading ? 0.8 : 1)
                        .padding(.top, reading ? 2 : 14)
                        .padding(.bottom, reading ? 6 : 18)
                    bottomBar
                    if !reading { UpNext() }
                }
                .transition(.opacity)
            }
        }
        // One cover, flying between the big slot and the header's: it morphs
        // continuously rather than crossfading two copies.
        .overlay { cover(size: mode == .artwork ? big : smallArt, expanded: mode == .artwork) }
        .animation(.player, value: mode)
        #if os(iOS)
        .task(id: Reading(on: mode == .lyrics && playing && model.lyricsShown == track?.id, touches: touches)) {
            withAnimation(.smooth) { away = false }
            // Never for someone who finds the buttons by ear or with a switch.
            guard mode == .lyrics, playing, !UIAccessibility.isVoiceOverRunning, !UIAccessibility.isSwitchControlRunning else { return }
            try? await Task.sleep(for: .seconds(4))
            if !Task.isCancelled { withAnimation(.smooth(duration: 0.6)) { away = true } }
        }
        #endif
    }

    private struct Reading: Equatable { var on: Bool, touches: Int }

    /// Where the cover sits in the current layout.
    private func artSlot(_ size: CGFloat) -> some View {
        Color.clear
            .frame(width: size, height: size)
            .matchedGeometryEffect(id: "art", in: art, isSource: true)
    }

    private func cover(size: CGFloat, expanded: Bool) -> some View {
        ZStack {
            // Next comes in from the right, Previous from the left, as a swipe across it does.
            FillArtwork(url: track?.art)
                .id(track?.id)
                .transition(.push(from: model.wentBack ? .leading : .trailing))
        }
            .animation(.smooth(duration: 0.4), value: track?.id)
            .clipShape(RoundedRectangle(cornerRadius: Metrics.radius(for: size), style: .continuous))
            .matchedGeometryEffect(id: "art", in: art, isSource: false)
            .shadow(color: .black.opacity(expanded && playing ? 0.4 : 0.25), radius: expanded ? (playing ? 28 : 14) : 8, y: expanded ? (playing ? 16 : 8) : 4)
            .scaleEffect(expanded && !playing ? 0.84 : 1)
            .animation(.spring(response: 0.5, dampingFraction: 0.72), value: playing)
            // Tapping the cover opens its album; pulling it down closes Now Playing.
            .onTapGesture { if expanded, let t = track { model.openAlbum(of: t) } }
            #if os(iOS)
            // The system's own swipe moves the card; this only makes sure a clear
            // pull ends in closing rather than springing back.
            .simultaneousGesture(
                DragGesture(minimumDistance: 10).onEnded { v in
                    if v.translation.height > 90 || v.predictedEndTranslation.height > 260 {
                        model.showNowPlaying = false
                    } else if expanded {
                        model.skip(v)
                    }
                }
            )
            #endif
            .accessibilityElement()
            .accessibilityLabel("Go to Album")
            .accessibilityAddTraits(.isButton)
            .accessibilityIdentifier("nowPlaying.cover")
    }

    private var compactHeader: some View {
        HStack(spacing: Metrics.artGap) {
            artSlot(smallArt)
            VStack(alignment: .leading, spacing: 2) {
                MarqueeText(text: track?.title ?? "Not Playing").font(.headline)
                artistLink.font(.subheadline)
            }
            .id(track?.id)
            .transition(.blurReplace)
            Spacer()
            addButton
            moreButton
        }
        .padding(.bottom, 8)
        .animation(.smooth, value: track?.id)
    }

    private var titleRow: some View {
        HStack(alignment: .center, spacing: 12) {
            VStack(alignment: .leading, spacing: 3) {
                MarqueeText(text: track?.title ?? "Not Playing")
                    .font(.title2.weight(.bold))
                    .accessibilityIdentifier("nowPlaying.title")
                artistLink.font(.title3)
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .id(track?.id)
            .transition(.blurReplace)
            addButton
            moreButton
        }
        .animation(.smooth, value: track?.id)
    }

    /// The artists' names, each opening its own page.
    @ViewBuilder
    private var artistLink: some View {
        if let track {
            ArtistLinks(track: track)
                .tint(.white.opacity(0.8))
                .foregroundStyle(.white.opacity(0.8))
                .lineLimit(1)
                .accessibilityIdentifier("nowPlaying.artist")
        }
    }

    /// Everything a long press on the song offers, where it can be seen.
    private var moreButton: some View {
        Menu {
            if let track { SongMenu(item: track.item, track: track) }
        } label: {
            Image(systemName: "ellipsis")
                .font(.title3.weight(.semibold))
                .foregroundStyle(.white)
                .frame(width: 38, height: 38)
                .glassEffect(.regular.interactive(), in: .circle)
                .padding(3)
                .contentShape(.circle)
        }
        .menuIndicator(.hidden)
        .buttonStyle(.pressable)
        .disabled(track == nil)
        .accessibilityLabel("More")
        .accessibilityIdentifier("nowPlaying.more")
    }

    /// Adds what's playing to one of your playlists, or a new one.
    private var addButton: some View {
        AddToPlaylistMenu(songs: { .these(ids: track.map { [$0.id] } ?? []) }) {
            Image(systemName: "plus")
                .font(.title3.weight(.semibold))
                .foregroundStyle(.white)
                .frame(width: 38, height: 38)
                .glassEffect(.regular.interactive(), in: .circle)
                .padding(3)
                .contentShape(.circle)
        }
        .buttonStyle(.pressable)
        .disabled(track == nil)
        .accessibilityLabel("Add to Playlist")
        .accessibilityIdentifier("nowPlaying.addToPlaylist")
    }

    private var bottomBar: some View {
        HStack(spacing: 0) {
            modeButton(.lyrics, symbol: "quote.bubble").accessibilityLabel("Lyrics").accessibilityIdentifier("nowPlaying.lyrics")
            Spacer()
            // The route picker draws its glyph about half the size of its frame.
            AirPlayButton()
                .frame(width: NowPlayingMetrics.glyph * 2, height: NowPlayingMetrics.glyph * 2)
                .frame(width: 64, height: 48)
            Spacer()
            visualizerButton
            Spacer()
            modeButton(.queue, symbol: "list.bullet").accessibilityLabel("Queue").accessibilityIdentifier("nowPlaying.queue")
        }
        .font(.system(size: NowPlayingMetrics.glyph, weight: .medium))
        .foregroundStyle(.white.opacity(0.7))
        .padding(.horizontal, 28)
    }

    /// Aurora on and off, right where you see it.
    private var visualizerButton: some View {
        Button {
            Haptics.tap()
            withAnimation(.smooth(duration: 0.5)) { visualizer.toggle() }
        } label: {
            Image(systemName: visualizer ? "waveform" : "waveform.slash")
                .font(.system(size: NowPlayingMetrics.glyph))
                .contentTransition(.symbolEffect(.replace))
                .lit(visualizer)
                // The whole cell answers, not just the glyph.
                .frame(width: 64, height: 48)
                .contentShape(Rectangle())
        }
        .buttonStyle(.pressable)
        .accessibilityLabel("Visualizer")
        .accessibilityValue(visualizer ? "on" : "off")
        .accessibilityIdentifier("nowPlaying.visualizer")
    }

    private func modeButton(_ mode: AppModel.NowPlayingMode, symbol: String) -> some View {
        let on = model.nowPlayingMode == mode
        return Button {
            Haptics.tap()
            withAnimation(.player) { model.nowPlayingMode = on ? .artwork : mode }
        } label: {
            Image(systemName: on && symbol == "quote.bubble" ? "quote.bubble.fill" : symbol)
                .contentTransition(.symbolEffect(.replace))
                .lit(on)
                // The whole cell answers, not just the glyph.
                .frame(width: 64, height: 48)
                .contentShape(Rectangle())
        }
        .buttonStyle(.pressable)
    }
}

private struct Lit: ViewModifier {
    let on: Bool
    @Environment(\.accent) private var accent

    /// On, the symbol itself lights up: the app's colour, and heavier, so colour isn't all there is to see.
    func body(content: Content) -> some View {
        content
            .fontWeight(on ? .bold : .medium)
            .foregroundStyle(on ? AnyShapeStyle(accent) : AnyShapeStyle(.white.opacity(0.7)))
            .animation(.press, value: on)
    }
}

private extension View {
    func lit(_ on: Bool) -> some View { modifier(Lit(on: on)) }
}

enum NowPlayingMetrics {
    /// Every secondary control (shuffle, repeat, lyrics, AirPlay, visualizer, queue) draws at this size.
    static let glyph: CGFloat = 18
}

/// The current cover, blurred to fill the screen, crossfading between songs.
struct ImmersiveBackground: View {
    let url: String?
    let palette: Palette

    var body: some View {
        ZStack {
            LinearGradient(colors: [palette.top, palette.bottom], startPoint: .top, endPoint: .bottom)
            // A tiny cover blurred is cheap and looks the same as a big one.
            FillArtwork(url: url, pixels: 128)
                .blur(radius: 70, opaque: true)
                .saturation(1.5)
                .opacity(0.85)
                .scaleEffect(1.3)
            LinearGradient(colors: [.black.opacity(0.05), .black.opacity(0.45)], startPoint: .top, endPoint: .bottom)
        }
        .ignoresSafeArea()
        .animation(.smooth(duration: 0.8), value: url)
    }
}

/// Apple Music-style scrubber: a thin bar that thickens while dragged.
struct Scrubber: View {
    @Environment(AppModel.self) private var model
    @Environment(\.onScreen) private var onScreen
    @State private var dragging: Double?
    @State private var lyrics: Lyrics?

    /// Under the finger: the time there, large, and what's sung then.
    private func bubble(_ at: Double) -> some View {
        let ms = UInt32(max(0, at) * 1000)
        let line = lyrics?.lines.last { ($0.startMs ?? .max) <= ms }?.text
        return VStack(spacing: 2) {
            Text(Format.time(at)).font(.title.weight(.bold).monospacedDigit())
            if let line, !line.isEmpty { Text(line).font(.subheadline.weight(.medium)).lineLimit(1) }
        }
        .padding(.horizontal, 16).padding(.vertical, 10)
        .glassEffect(.regular, in: .rect(cornerRadius: 20))
        .fixedSize(horizontal: false, vertical: true)
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    var body: some View {
        let duration = max(1, Double(model.player.track?.durationMs ?? 0) / 1000)
        // Again when the line has a pixel more to show: a few times a second for a song.
        TimelineView(.animation(minimumInterval: min(0.25, max(1 / 15, duration / 1024)), paused: model.player.status != .playing || dragging != nil || !onScreen)) { _ in
            let pos = dragging ?? min(duration, model.position())
            VStack(spacing: 6) {
                GeometryReader { geo in
                    let w = geo.size.width
                    ZStack(alignment: .leading) {
                        Capsule().fill(.white.opacity(0.22))
                        Capsule().fill(.white.opacity(dragging == nil ? 0.85 : 1))
                            .frame(width: max(0, w * pos / duration))
                    }
                    .frame(height: dragging == nil ? 7 : 12)
                    .frame(maxHeight: .infinity)
                    .overlay(alignment: .bottom) {
                        if let dragging { bubble(dragging).offset(x: (w * dragging / duration - w / 2) * 0.5, y: -44).transition(.opacity) }
                    }
                    .contentShape(Rectangle())
                    .gesture(
                        DragGesture(minimumDistance: 0)
                            .onChanged { v in
                                withAnimation(.press) {
                                    dragging = min(duration, max(0, v.location.x / w * duration))
                                }
                            }
                            .onEnded { _ in
                                if let d = dragging { model.seek(to: UInt32(d * 1000)) }
                                Haptics.tap()
                                withAnimation(.press) { dragging = nil }
                            }
                    )
                }
                // 44 points answer, above and below the line, and nothing moves.
                .frame(height: 44).padding(.vertical, -12)
                .accessibilityRepresentation {
                    Slider(value: Binding { pos } set: { model.seek(to: UInt32($0 * 1000)) }, in: 0...duration, step: min(15, duration / 2)) { Text("Position") }
                        .accessibilityValue("\(Int(pos)) seconds").accessibilityIdentifier("nowPlaying.scrubber")
                }
                HStack {
                    Text(Format.time(pos))
                    Spacer()
                    Text("-" + Format.time(duration - pos))
                }
                .overlay {
                    if let q = model.player.track?.quality, !q.isEmpty {
                        Text(q).fontWeight(.semibold).lineLimit(1).accessibilityIdentifier("nowPlaying.quality")
                    }
                }
                .dynamicTypeSize(...DynamicTypeSize.accessibility1)
                .font(.caption.monospacedDigit())
                .foregroundStyle(.white.opacity(dragging == nil ? 0.8 : 1))
            }
            .scaleEffect(x: dragging == nil ? 1 : 1.03, y: 1)
        }
        // Kept from when the song was first read: it's on the disk already.
        .task(id: dragging != nil) {
            guard dragging != nil, let track = model.player.track else { return }
            lyrics = await model.core.lyrics(track: track)
        }
    }
}

/// The song after this one. A tap shows the queue.
private struct UpNext: View {
    @Environment(AppModel.self) private var model
    @State private var next: Track?

    var body: some View {
        Button { withAnimation(.player) { model.nowPlayingMode = .queue } } label: {
            HStack(spacing: 6) {
                if let next {
                    Text("Next").foregroundStyle(.white.opacity(0.7))
                    Text(next.title).fontWeight(.semibold).lineLimit(1)
                    Text(Format.time(Double(next.durationMs) / 1000)).monospacedDigit().foregroundStyle(.white.opacity(0.7))
                }
            }
            .font(.footnote)
            .frame(maxWidth: .infinity, minHeight: 32)
            .contentShape(Rectangle())
        }
        .buttonStyle(.pressable)
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("nowPlaying.next.song")
        .task(id: model.player.queueVersion) {
            let q = model.core.queue()
            next = (q.upNext.first ?? q.context.first ?? q.autoplay.first)?.track
        }
    }
}

/// Shuffle · previous · play · next · repeat.
struct Transport: View {
    @Environment(AppModel.self) private var model
    var size: CGFloat = 1

    var body: some View {
        let shuffle = model.player.shuffle
        let loop = model.player.repeat
        HStack(spacing: 0) {
            toggle("shuffle", on: shuffle, label: "Shuffle", id: "nowPlaying.shuffle") {
                model.setShuffle(!shuffle)
            }
            Spacer(minLength: 0)
            Button { model.previous() } label: {
                Image(systemName: "backward.fill").font(.system(size: 30 * size))
                    .frame(width: 64 * size, height: 64 * size)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.82))
            .accessibilityLabel("Previous")
            .accessibilityIdentifier("nowPlaying.previous")
            Spacer(minLength: 0)
            Button { model.toggle() } label: {
                Image(systemName: model.player.status == .playing ? "pause.fill" : "play.fill")
                    .font(.system(size: 46 * size))
                    .contentTransition(.symbolEffect(.replace.offUp))
                    .frame(width: 76 * size, height: 76 * size)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.86))
            .accessibilityLabel(model.player.status == .playing ? "Pause" : "Play")
            .accessibilityIdentifier("nowPlaying.playPause")
            .keyboardShortcut(.space, modifiers: [])
            Spacer(minLength: 0)
            Button { model.next() } label: {
                Image(systemName: "forward.fill").font(.system(size: 30 * size))
                    .frame(width: 64 * size, height: 64 * size)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.82))
            .accessibilityLabel("Next")
            .accessibilityIdentifier("nowPlaying.next")
            Spacer(minLength: 0)
            // Repeat here means one thing: this song, forever.
            toggle("repeat", on: loop, label: "Repeat", id: "nowPlaying.repeat") {
                model.setRepeat(!loop)
            }
        }
        .foregroundStyle(.white)
        .disabled(model.player.track == nil)
    }

    private func toggle(_ symbol: String, on: Bool, label: String, id: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol)
                .font(.system(size: NowPlayingMetrics.glyph * size))
                .lit(on)
                .frame(width: 48 * size, height: 64 * size)
                .contentShape(Rectangle())
        }
        .buttonStyle(PressableStyle(scale: 0.82))
        .animation(.snappy, value: on)
        .accessibilityLabel(label)
        .accessibilityValue(on ? "on" : "off")
        .accessibilityIdentifier(id)
    }
}

struct AirPlayButton: View {
    var body: some View {
        #if os(iOS)
        AirPlayRepresentable()
        #else
        AirPlayRepresentableMac()
        #endif
    }
}

#if os(iOS)
private struct AirPlayRepresentable: UIViewRepresentable {
    func makeUIView(context: Context) -> AVRoutePickerView {
        let v = AVRoutePickerView()
        v.tintColor = .white.withAlphaComponent(0.8)
        v.activeTintColor = .white
        v.prioritizesVideoDevices = false
        return v
    }
    func updateUIView(_ uiView: AVRoutePickerView, context: Context) {}
}
#else
private struct AirPlayRepresentableMac: NSViewRepresentable {
    func makeNSView(context: Context) -> AVRoutePickerView {
        let v = AVRoutePickerView()
        v.isRoutePickerButtonBordered = false
        return v
    }
    func updateNSView(_ nsView: AVRoutePickerView, context: Context) {}
}
#endif
