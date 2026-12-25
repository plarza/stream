import StreamBindings
import AzaUI
import SwiftUI

/// Synced lyrics: big left-aligned lines, the active one lit with a sweep
/// across its words, the rest dimmer the further away. Tap a line to jump
/// there.
struct LyricsView: View {
    @Environment(\.accent) private var accent
    let track: Track?
    /// He touched the words: scrolled them, or tapped.
    var touched: () -> Void = {}
    @Environment(AppModel.self) private var model
    @Environment(\.onScreen) private var onScreen
    @State private var lyrics: Lyrics?
    @State private var loaded = false
    /// The line being sung.
    @State private var active: Int?
    @State private var userScrolling = false
    @State private var resumeFollow: Task<Void, Never>?

    var body: some View {
        Group {
            if let lyrics {
                if lyrics.sync == .unsynced {
                    ScrollView {
                        Text(lyrics.lines.map(\.text).joined(separator: "\n"))
                            .font(.title3.weight(.semibold))
                            .foregroundStyle(.white.opacity(0.85))
                            .lineSpacing(8)
                            .frame(maxWidth: .infinity, alignment: .leading)
                            .padding(.vertical, 24)
                        source(lyrics)
                    }
                    .scrollIndicators(.never)
                } else {
                    synced(lyrics)
                }
            } else if loaded {
                ContentUnavailableView("No lyrics", systemImage: "quote.bubble")
                    .foregroundStyle(.white.opacity(0.6))
                    .frame(maxHeight: .infinity)
            } else {
                ProgressView().tint(.white).frame(maxHeight: .infinity)
            }
        }
        .task(id: track?.id) {
            (lyrics, active, loaded) = (nil, nil, false)
            guard let track else { loaded = true; return }
            let found = await model.core.lyrics(track: track)
            guard !Task.isCancelled else { return }
            active = found.flatMap { activeIndex($0, at: Int(model.core.positionMs()) + Self.lead) }
            withAnimation(.smooth) {
                lyrics = found
                loaded = true
            } completion: {
                model.lyricsShown = track.id
            }
        }
    }

    private func synced(_ lyrics: Lyrics) -> some View {
        let playing = model.player.status == .playing && onScreen
        let core = model.core!
        return Group {
            ScrollViewReader { proxy in
                ScrollView {
                    LazyVStack(alignment: .leading, spacing: 22) {
                        Color.clear.frame(height: 40)
                        ForEach(Array(lyrics.lines.enumerated()), id: \.offset) { i, line in
                            LyricLineView(line: line, next: i + 1 < lyrics.lines.count ? lyrics.lines[i + 1].startMs : nil,
                                          state: i == active ? .active : .inactive(ahead: i - (active ?? -1)),
                                          accent: accent, playing: playing, position: { Int(core.positionMs()) + Self.lead })
                                .id(i)
                                .onTapGesture {
                                    touched()
                                    if let s = line.startMs { model.seek(to: s); Haptics.tap() }
                                }
                        }
                        source(lyrics)
                        Color.clear.frame(height: 220)
                    }
                    .padding(.trailing, 24)
                }
                .scrollIndicators(.never)
                .onTapGesture(perform: touched)
                .onScrollPhaseChange { _, phase in
                    if phase == .interacting {
                        userScrolling = true
                        touched()
                        resumeFollow?.cancel()
                    } else if phase == .idle {
                        resumeFollow = Task {
                            try? await Task.sleep(for: .seconds(3))
                            if !Task.isCancelled { userScrolling = false }
                        }
                    }
                }
                .onChange(of: active) { _, new in
                    guard let new, !userScrolling else { return }
                    withAnimation(.spring(response: 0.6, dampingFraction: 0.9)) {
                        proxy.scrollTo(new, anchor: UnitPoint(x: 0, y: 0.18))
                    }
                }
                .onAppear {
                    if let active { proxy.scrollTo(active, anchor: UnitPoint(x: 0, y: 0.18)) }
                }
            }
        }
        // Which line is sung changes when the next one begins, not before: this sleeps until then. The sung line
        // sweeps through its words on frames of its own.
        .task(id: Moment(playing: playing, at: model.player.atMs, ms: model.player.positionMs)) {
            while !Task.isCancelled {
                let ms = Int(core.positionMs()) + Self.lead
                let now = activeIndex(lyrics, at: ms)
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
        Text("Lyrics from \(l.source)").font(.caption).foregroundStyle(.white.opacity(0.7)).padding(.top, 12)
    }

    private func activeIndex(_ l: Lyrics, at ms: Int) -> Int? {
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
    enum LineState: Equatable { case active, inactive(ahead: Int) }
    let line: LyricLine
    let next: UInt32?
    let state: LineState
    let accent: Color
    let playing: Bool
    /// Where the song is, in ms, with the lead.
    let position: () -> Int

    var body: some View {
        let isActive = state == .active
        Group {
            if isActive, !line.words.isEmpty {
                // Sung word by word: the sweep moves 30 times a second while it plays.
                TimelineView(.animation(minimumInterval: 1.0 / 30, paused: !playing)) { _ in
                    text.foregroundStyle(fill(position()))
                }
            } else {
                text.foregroundStyle(isActive ? AnyShapeStyle(Color.white) : AnyShapeStyle(.white.opacity(dim)))
            }
        }
            .scaleEffect(isActive ? 1 : 0.97, anchor: .leading)
            .animation(.spring(response: 0.45, dampingFraction: 0.85), value: isActive)
            .frame(maxWidth: .infinity, alignment: .leading)
            .contentShape(Rectangle())
    }

    /// The next line reads best, those after it a little less each; what's been sung is over.
    private var dim: Double {
        guard case let .inactive(ahead) = state else { return 1 }
        return ahead < 0 ? 0.45 : max(0.5, 0.75 - Double(ahead - 1) * 0.06)
    }

    private var text: some View {
        Text(line.text.isEmpty ? "♪" : line.text)
            .font(.system(size: size, weight: .bold, design: .default))
            .tracking(-0.4)
    }

    /// Fill that sweeps left to right through the line as words are sung.
    private func fill(_ ms: Int) -> some ShapeStyle {
        let p = progress(ms)
        return AnyShapeStyle(LinearGradient(stops: [
            .init(color: .white, location: 0),
            .init(color: .white, location: max(0, p - 0.02)),
            .init(color: .white.opacity(0.6), location: min(1, p + 0.04)),
            .init(color: .white.opacity(0.6), location: 1),
        ], startPoint: .leading, endPoint: .trailing))
    }

    /// Share of the line's characters sung so far, interpolated within the current word.
    private func progress(_ ms: Int) -> Double {
        let words = line.words
        let total = Double(words.reduce(0) { $0 + $1.text.count })
        guard total > 0 else { return 1 }
        var done = 0.0
        for (i, w) in words.enumerated() {
            let start = Int(w.startMs)
            let end = i + 1 < words.count ? Int(words[i + 1].startMs) : Int(next ?? UInt32(start + 600))
            if ms >= end { done += Double(w.text.count); continue }
            if ms >= start {
                let f = Double(ms - start) / Double(max(1, end - start))
                done += Double(w.text.count) * min(1, f)
            }
            break
        }
        return done / total
    }
}
