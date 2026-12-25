import StreamBindings
import AVKit
import AzaUI
import SwiftUI

/// Immersive Now Playing: the cover blurred edge to edge behind everything,
/// the big cover (which shrinks to a header for lyrics and queue), then the
/// scrubber and transport on the blurred art.
struct NowPlayingView: View {
    @Environment(AppModel.self) private var model
    @Environment(\.accessibilityReduceMotion) private var calm
    @Namespace private var art
    @AppStorage("visualizer") private var visualizer = true

    /// The screen's width: how far a cover travels to make room for the next.
    @State private var across: CGFloat = 402

    private var track: Track? { model.player.track }
    private var playing: Bool { model.player.status == .playing }
    private let smallArt: CGFloat = 60

    var body: some View {
        GeometryReader { geo in
            ZStack {
                Color.clear.onAppear { across = geo.size.width }.onChange(of: geo.size.width) { across = geo.size.width }
                ImmersiveBackground(url: track?.art, palette: model.accent)
                if visualizer { NowPlayingVisualizer(url: track?.art).transition(.opacity) }
                VStack(spacing: 0) {
                    #if os(iOS)
                    Capsule().fill(.white.opacity(0.35)).frame(width: 36, height: 5).padding(.top, 8)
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
        let cover = max(160, min(400, height - 400))
        return HStack(alignment: .center, spacing: 72) {
            VStack(spacing: 0) {
                Spacer(minLength: 0)
                artSlot(cover)
                titleRow.padding(.top, 28)
                controls.padding(.top, 24)
                Spacer(minLength: 0)
            }
            .frame(width: 420)
            .overlay { self.cover(size: cover, expanded: true) }
            panel.frame(maxWidth: 640)
        }
        .motion(.move, value: model.nowPlayingMode)
    }

    private func content(width: CGFloat, height: CGFloat) -> some View {
        let mode = model.nowPlayingMode
        // As wide as the text and the line, unless the screen is too short for that.
        let big = max(160, min(width, height - 392))
        return VStack(spacing: 0) {
            if mode == .artwork {
                Spacer(minLength: 0)
                artSlot(big)
                Spacer(minLength: 0)
                titleRow
                    .transition(.opacity)
            } else {
                compactHeader
                    .padding(.top, 16)
                    .transition(.opacity)
                panel.padding(.top, 12)
            }
            // The same block in the same place, whatever is above it.
            controls.padding(.top, mode == .artwork ? 24 : 0)
        }
        // One cover, flying between the big slot and the header's: it morphs
        // continuously rather than crossfading two copies.
        .overlay { cover(size: mode == .artwork ? big : smallArt, expanded: mode == .artwork) }
        .motion(.move, value: mode)
    }

    /// The lyrics or the queue, gone before they reach the line.
    private var panel: some View {
        Group {
            if model.nowPlayingMode == .lyrics { LyricsView(track: track) } else { QueueView() }
        }
        .frame(maxHeight: .infinity)
        .transition(.opacity)
        .mask {
            VStack(spacing: 0) {
                LinearGradient(colors: [.clear, .black], startPoint: .top, endPoint: .bottom).frame(height: 32)
                Color.black
                LinearGradient(colors: [.black, .clear], startPoint: .top, endPoint: .bottom).frame(height: 72)
                Color.clear.frame(height: 16)
            }
        }
    }

    /// Where the cover sits in the current layout.
    private func artSlot(_ size: CGFloat) -> some View {
        Color.clear
            .frame(width: size, height: size)
            .matchedGeometryEffect(id: "art", in: art, isSource: true)
    }

    private func cover(size: CGFloat, expanded: Bool) -> some View {
        let shape = RoundedRectangle(cornerRadius: Metrics.radius(for: size), style: .continuous)
        return Group {
            #if os(iOS)
            SongPager(width: across, pulls: expanded) { FillArtwork(url: $0?.art).clipShape(shape) }
            #else
            // Next comes in from the right, Previous from the left.
            ZStack {
                FillArtwork(url: track?.art)
                    .id(track?.id)
                    .transition(calm ? .opacity : .push(from: model.wentBack ? .leading : .trailing))
            }
            .motion(.move, value: track?.id)
            .clipShape(shape)
            #endif
        }
            .matchedGeometryEffect(id: "art", in: art, isSource: false)
            .shadow(color: .black.opacity(expanded && playing ? 0.4 : 0.25), radius: expanded ? (playing ? 28 : 14) : 8, y: expanded ? (playing ? 16 : 8) : 4)
            .scaleEffect(expanded && !playing ? 0.84 : 1)
            .motion(.lively, value: playing)
            // Tapping the cover opens its album; pulling it down closes Now Playing.
            .onTapGesture { if expanded, let t = track { model.openAlbum(of: t) } }
            #if os(iOS)
            // The system's own swipe moves the card; this only makes sure a clear
            // pull ends in closing rather than springing back.
            .simultaneousGesture(
                DragGesture(minimumDistance: 10).onEnded { v in
                    guard v.translation.height > 2 * abs(v.translation.width) else { return }
                    if v.translation.height > 90 || v.predictedEndTranslation.height > 260 {
                        model.showNowPlaying = false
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
        HStack(spacing: 14) {
            artSlot(smallArt)
            VStack(alignment: .leading, spacing: 1) {
                MarqueeText(text: track?.title ?? "Not Playing").type(.strong)
                artistLink.type(.detail)
            }
            .id(track?.id)
            .transition(.blurReplace)
            Spacer(minLength: 8)
            addButton
        }
        .motion(.move, value: track?.id)
    }

    private var titleRow: some View {
        HStack(alignment: .center, spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                MarqueeText(text: track?.title ?? "Not Playing")
                    .type(.heading)
                    .accessibilityIdentifier("nowPlaying.title")
                artistLink.type(.body)
                if let q = track?.quality, !q.isEmpty {
                    QualityChip(text: q).padding(.top, 4).accessibilityIdentifier("nowPlaying.quality")
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            .id(track?.id)
            .transition(.blurReplace)
            addButton
        }
        .motion(.move, value: track?.id)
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

    /// Adds what's playing to one of your playlists, or a new one.
    private var addButton: some View {
        AddToPlaylistMenu(songs: { .these(ids: track.map { [$0.id] } ?? []) }) {
            Image(systemName: "plus")
                .type(.heading)
                .foregroundStyle(.white)
                .frame(width: 44, height: 44)
                .glassEffect(.regular.interactive(), in: .circle)
                .contentShape(.circle)
        }
        .buttonStyle(.pressable)
        .disabled(track == nil)
        .opacity(track == nil ? 0 : 1)
        .accessibilityLabel("Add to Playlist")
        .accessibilityIdentifier("nowPlaying.addToPlaylist")
    }

    private var controls: some View {
        VStack(spacing: 0) {
            Scrubber()
            Transport().padding(.top, 14)
            // Five columns, as the transport's: the outer symbols start at the margin.
            HStack(spacing: 0) {
                modeButton(.lyrics, symbol: "quote.bubble", align: .leading).accessibilityLabel("Lyrics").accessibilityIdentifier("nowPlaying.lyrics")
                Spacer(minLength: 0)
                visualizerButton
                Spacer(minLength: 0)
                // The route picker draws its glyph about half the size of its frame.
                AirPlayButton().frame(width: 40, height: 40).frame(width: 64, height: 44)
                Spacer(minLength: 0)
                moreButton
                Spacer(minLength: 0)
                modeButton(.queue, symbol: "list.bullet", align: .trailing).accessibilityLabel("Queue").accessibilityIdentifier("nowPlaying.queue")
            }
            .padding(.top, 14)
            .padding(.bottom, 12)
        }
    }

    /// Everything a long press on the song offers, where it can be seen.
    private var moreButton: some View {
        Menu {
            if let track { SongMenu(item: track.item, track: track) }
        } label: {
            LitSymbol("ellipsis", on: false)
        }
        .menuIndicator(.hidden)
        .buttonStyle(.pressable)
        .disabled(track == nil)
        .accessibilityLabel("More")
        .accessibilityIdentifier("nowPlaying.more")
    }

    /// Aurora on and off, right where you see it.
    private var visualizerButton: some View {
        Button {
            Haptic.tick.play()
            move(.move) { visualizer.toggle() }
        } label: {
            LitSymbol("waveform", on: visualizer)
        }
        .buttonStyle(.pressable)
        .accessibilityLabel("Visualizer")
        .accessibilityValue(visualizer ? "on" : "off")
        .accessibilityIdentifier("nowPlaying.visualizer")
    }

    private func modeButton(_ mode: AppModel.NowPlayingMode, symbol: String, align: Alignment) -> some View {
        let on = model.nowPlayingMode == mode
        return Button {
            Haptic.tick.play()
            move(.move) { model.nowPlayingMode = on ? .artwork : mode }
        } label: {
            LitSymbol(on && symbol == "quote.bubble" ? "quote.bubble.fill" : symbol, on: on, align: align)
        }
        .buttonStyle(.pressable)
        .accessibilityAddTraits(on ? .isSelected : [])
    }
}

/// A control that's on or off. On is the symbol at full white with a small dot under it, off the same symbol
/// dimmed: it reads on any cover, and not by colour alone. A row's dots are all on one line.
struct LitSymbol: View {
    let name: String
    let on: Bool
    let align: Alignment

    init(_ name: String, on: Bool, align: Alignment = .center) { (self.name, self.on, self.align) = (name, on, align) }

    var body: some View {
        Image(systemName: name)
            .font(.system(size: 21, weight: on ? .semibold : .medium)) // aza: the player's controls, one row that never grows
            .foregroundStyle(.white.opacity(on ? 1 : 0.55))
            .fixedSize()
            // Centred under its own symbol, wherever that stands in its cell.
            .overlay { Circle().fill(.white).frame(width: 4, height: 4).opacity(on ? 1 : 0).offset(y: 20) }
            // The whole cell answers, not just the glyph.
            .frame(width: 64, height: 44, alignment: align)
            .contentShape(Rectangle())
            .motion(.quick, value: on)
    }
}

/// The current cover, blurred to fill the screen, crossfading between songs.
struct ImmersiveBackground: View {
    let url: String?
    let palette: Palette
    /// Made while it was looked at: a song's own is there before the player opens.
    @State private var made: CGImage?

    var body: some View {
        ZStack {
            LinearGradient(colors: [palette.top, palette.bottom], startPoint: .top, endPoint: .bottom)
            Color.clear
                .overlay {
                    if let blurred = Backdrop.ready(url) ?? made {
                        Image(decorative: blurred, scale: 1).resizable().interpolation(.high).aspectRatio(contentMode: .fill)
                            .id(url)
                            .transition(.opacity)
                    }
                }
                .clipped()
                .opacity(0.85)
            LinearGradient(colors: [.black.opacity(0.05), .black.opacity(0.45)], startPoint: .top, endPoint: .bottom)
        }
        .ignoresSafeArea()
        .motion(.move, value: url)
        .task(id: url) {
            guard Backdrop.ready(url) == nil else { return }
            let blurred = await Backdrop.make(url)
            if !Task.isCancelled { move(.move) { made = blurred } }
        }
    }
}

/// Apple Music-style scrubber: a thin bar that thickens while dragged.
struct Scrubber: View {
    @Environment(AppModel.self) private var model
    @Environment(\.onScreen) private var onScreen
    @State private var dragging: Double?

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
                    .contentShape(Rectangle())
                    .gesture(
                        DragGesture(minimumDistance: 0)
                            .onChanged { v in
                                move(.touch) {
                                    dragging = min(duration, max(0, v.location.x / w * duration))
                                }
                            }
                            .onEnded { _ in
                                if let d = dragging { model.seek(to: UInt32(d * 1000)) }
                                Haptic.tick.play()
                                move(.touch) { dragging = nil }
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
                    Text(model.player.track == nil ? Format.time(0) : "-" + Format.time(duration - pos))
                }
                .dynamicTypeSize(...DynamicTypeSize.xxxLarge)
                .type(.note).monospacedDigit()
                .foregroundStyle(.white.opacity(dragging == nil ? 0.8 : 1))
            }
            .scaleEffect(x: dragging == nil ? 1 : 1.03, y: 1)
        }
    }
}

/// Shuffle · previous · play · next · repeat.
struct Transport: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        let playing = model.player.status == .playing
        HStack(spacing: 0) {
            toggle("shuffle", on: model.player.shuffle, align: .leading, label: "Shuffle", id: "nowPlaying.shuffle") { model.setShuffle(!model.player.shuffle) }
            Spacer(minLength: 0)
            step("backward.fill", 30, "Previous", "nowPlaying.previous") { model.previous() }
            Spacer(minLength: 0)
            step(playing ? "pause.fill" : "play.fill", 46, playing ? "Pause" : "Play", "nowPlaying.playPause") { model.toggle() }
                .contentTransition(.symbolEffect(.replace.offUp))
                .keyboardShortcut(.space, modifiers: [])
            Spacer(minLength: 0)
            step("forward.fill", 30, "Next", "nowPlaying.next") { model.next() }
            Spacer(minLength: 0)
            // Repeat here means one thing: this song, forever.
            toggle("repeat", on: model.player.repeat, align: .trailing, label: "Repeat", id: "nowPlaying.repeat") { model.setRepeat(!model.player.repeat) }
        }
        .foregroundStyle(.white)
        .disabled(model.player.track == nil)
    }

    private func step(_ symbol: String, _ size: CGFloat, _ label: String, _ id: String, action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol).font(.system(size: size)).frame(width: 64, height: 64).contentShape(Rectangle()) // aza: the player's controls
        }
        .buttonStyle(PressableStyle(scale: 0.84))
        .accessibilityLabel(label)
        .accessibilityIdentifier(id)
    }

    private func toggle(_ symbol: String, on: Bool, align: Alignment, label: String, id: String, action: @escaping () -> Void) -> some View {
        Button(action: action) { LitSymbol(symbol, on: on, align: align) }
            .buttonStyle(PressableStyle(scale: 0.84))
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
        v.tintColor = .white.withAlphaComponent(0.55)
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
