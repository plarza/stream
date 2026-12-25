import StreamBindings
import AzaUI
import SwiftUI

/// Synced lyrics: big left-aligned lines, the active one lit with a sweep
/// across its words, the rest dimmer. Tap a line to jump
/// there.
struct LyricsView: View {
    let track: Track?
    @Environment(\.ink) private var ink
    @Environment(AppModel.self) private var model
    @Environment(\.onScreen) private var onScreen
    @State private var lyrics: Lyrics?
    @State private var loaded: Bool
    /// Looked for long enough to say so.
    @State private var slow = false
    @State private var place: ScrollPosition
    /// The line being sung.
    @State private var active: Int?
    @State private var userScrolling = false
    @State private var resumeFollow: Task<Void, Never>?

    init(track: Track?) {
        self.track = track
        let known = track.flatMap { AppModel.shared.lyrics[$0.id] } ?? nil
        _lyrics = State(initialValue: known)
        _loaded = State(initialValue: known != nil)
        // It opens on the line that's sung.
        let now = known.flatMap { Self.activeIndex($0, at: Int(AppModel.shared.core.positionMs()) + Self.lead) }
        _active = State(initialValue: now)
        _place = State(initialValue: ScrollPosition(id: now ?? 0, anchor: Self.sung))
    }

    var body: some View {
        Group {
            if let lyrics {
                if lyrics.sync == .unsynced {
                    ScrollView {
                        Text(lyrics.lines.map(\.text).joined(separator: "\n"))
                            .font(.title3.weight(.semibold))
                            .foregroundStyle(ink.opacity(0.85))
                            .lineSpacing(8)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(.vertical, 24)
                        source(lyrics)
                    }
                    .scrollIndicators(.never)
                } else {
                    synced(lyrics)
                }
            } else {
                // The same place and shape for both: looking, and none.
                ContentUnavailableView(loaded ? "No lyrics" : "Looking for lyrics", systemImage: "quote.bubble")
                    .foregroundStyle(ink.opacity(0.6))
                    .frame(maxHeight: .infinity)
                    .opacity(loaded || slow ? 1 : 0)
                    .animation(.smooth, value: slow)
            }
        }
        .transition(.opacity)
        .task(id: track?.id) {
            guard let track else { (lyrics, loaded) = (nil, true); return }
            if lyrics != nil, let known = model.lyrics[track.id], known == lyrics { return model.lyricsShown = track.id }
            (lyrics, active, loaded, slow) = (nil, nil, false, false)
            let waiting = Task {
                try? await Task.sleep(for: .milliseconds(512))
                if !Task.isCancelled { slow = true }
            }
            let found = await model.lyrics(of: track)
            waiting.cancel()
            guard !Task.isCancelled else { return }
            active = found.flatMap { Self.activeIndex($0, at: Int(model.core.positionMs()) + Self.lead) }
            place = ScrollPosition(id: active ?? 0, anchor: Self.sung)
            withAnimation(.smooth) { (lyrics, loaded) = (found, true) } completion: { model.lyricsShown = track.id }
        }
    }

    /// Where the sung line stands: near the top, with room to read ahead.
    private static let sung = UnitPoint(x: 0, y: 0.18)

    private func synced(_ lyrics: Lyrics) -> some View {
        let playing = model.player.status == .playing && onScreen
        let core = model.core!
        return ScrollView {
            LazyVStack(alignment: .leading, spacing: 24) {
                ForEach(Array(lyrics.lines.enumerated()), id: \.offset) { i, line in
                    LyricLineView(line: line, next: i + 1 < lyrics.lines.count ? lyrics.lines[i + 1].startMs : nil,
                                  ahead: i - (active ?? -1), playing: playing, position: { Int(core.positionMs()) + Self.lead })
                        .id(i)
                        .onTapGesture {
                            if let s = line.startMs { model.seek(to: s); Haptics.tap() }
                        }
                }
                source(lyrics)
            }
            .scrollTargetLayout()
            .padding(.top, 40)
            .padding(.bottom, 220)
            .padding(.trailing, 24)
        }
        .scrollPosition($place)
        .scrollIndicators(.never)
        .onScrollPhaseChange { _, phase in
            if phase == .interacting {
                userScrolling = true
                resumeFollow?.cancel()
            } else if phase == .idle {
                resumeFollow = Task {
                    try? await Task.sleep(for: .seconds(4))
                    if !Task.isCancelled { userScrolling = false }
                }
            }
        }
        .onChange(of: active) { _, new in
            guard let new, !userScrolling else { return }
            withAnimation(.spring(response: 0.6, dampingFraction: 0.9)) { place.scrollTo(id: new, anchor: Self.sung) }
        }
        // Which line is sung changes when the next one begins, not before: this sleeps until then. The sung line
        // sweeps through its words on frames of its own.
        .task(id: Moment(playing: playing, at: model.player.atMs, ms: model.player.positionMs)) {
            while !Task.isCancelled {
                let ms = Int(core.positionMs()) + Self.lead
                let now = Self.activeIndex(lyrics, at: ms)
                if now != active { active = now }
                guard playing, let next = lyrics.lines[((now ?? -1) + 1)...].lazy.compactMap(\.startMs).first(where: { Int($0) > ms }) else { return }
                try? await Task.sleep(for: .milliseconds(max(16, Int(next) - ms)))
            }
        }
    }

    /// Slightly early, like singing along.
    private static let lead = 250

    private struct Moment: Equatable { var playing: Bool, at: Int64, ms: UInt32 }

    private func source(_ l: Lyrics) -> some View {
        Text("Lyrics from \(l.source)").font(.caption).foregroundStyle(ink.opacity(0.7)).padding(.top, 12)
    }

    private static func activeIndex(_ l: Lyrics, at ms: Int) -> Int? {
        var lo = 0, hi = l.lines.count - 1, found: Int?
        while lo <= hi {
            let mid = (lo + hi) / 2
            if let s = l.lines[mid].startMs, Int(s) <= ms { found = mid; lo = mid + 1 } else { hi = mid - 1 }
        }
        return found
    }
}

private struct LyricLineView: View {
    @ScaledMetric(relativeTo: .title) private var size = 30.0
    @Environment(\.ink) private var ink
    let line: LyricLine
    let next: UInt32?
    /// How many lines away from the one that's sung: less than none is over, none is this one.
    let ahead: Int
    let playing: Bool
    /// Where the song is, in ms, with the lead.
    let position: () -> Int

    var body: some View {
        let sung = ahead == 0
        // Sung word by word, the light moves with every frame while it plays; the other lines stand still.
        TimelineView(.animation(paused: !sung || !playing || line.words.isEmpty)) { _ in
            Text(line.text.isEmpty ? "♪" : line.text)
                .font(.system(size: size, weight: .bold, design: .default))
                .tracking(-0.4)
                .foregroundStyle(ink)
                // Lines to come are easy to read ahead; what's been sung is over.
                .textRenderer(Light(lit: sung ? 1 : 0, dim: ahead < 0 ? 0.35 : 0.5, done: sung && !line.words.isEmpty ? progress(position()) : 1))
        }
        .scaleEffect(sung ? 1 : 0.97, anchor: .leading)
        .animation(.spring(response: 0.45, dampingFraction: 0.85), value: ahead == 0)
        .animation(.spring(response: 0.45, dampingFraction: 0.85), value: ahead < 0)
        .frame(maxWidth: .infinity, alignment: .leading)
        .contentShape(Rectangle())
    }

    /// The line's characters sung so far, as a share, with the word being sung in between.
    private func progress(_ ms: Int) -> Double {
        let words = line.words
        let total = Double(words.reduce(0) { $0 + $1.text.count })
        guard total > 0 else { return 1 }
        var done = 0.0
        for (i, w) in words.enumerated() {
            let start = Int(w.startMs)
            let end = i + 1 < words.count ? Int(words[i + 1].startMs) : Int(next ?? UInt32(start + 600))
            if ms >= end { done += Double(w.text.count); continue }
            if ms >= start { done += Double(w.text.count) * min(1, Double(ms - start) / Double(max(1, end - start))) }
            break
        }
        return done / total
    }
}

/// Lights a line letter by letter in the order it's read, however many rows it takes.
private struct Light: TextRenderer, Animatable {
    /// 0 for a line that isn't sung, 1 for the one that is; in between as it changes.
    var lit: Double
    var dim: Double
    /// How much of it is sung.
    var done: Double

    // What's sung goes by the song's clock and isn't smoothed.
    var animatableData: AnimatablePair<Double, Double> {
        get { AnimatablePair(lit, dim) }
        set { (lit, dim) = (newValue.first, newValue.second) }
    }

    func draw(layout: Text.Layout, in context: inout GraphicsContext) {
        let letters = layout.flatMap { $0 }.flatMap { $0 }
        // The edge of the light is three letters soft.
        let at = done * Double(letters.count + 3)
        for (i, letter) in letters.enumerated() {
            var c = context
            let on = min(1, max(0, (at - Double(i)) / 3))
            c.opacity = dim + (1 - dim) * lit * on
            c.draw(letter)
        }
    }
}
