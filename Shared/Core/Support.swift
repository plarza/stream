import AzaUI
import StreamBindings
import SwiftUI

enum Haptics {
    @MainActor static func tap() {
        #if os(iOS)
        UIImpactFeedbackGenerator(style: .light).impactOccurred()
        #endif
    }

    @MainActor static func success() {
        #if os(iOS)
        UIImpactFeedbackGenerator(style: .medium).impactOccurred()
        #endif
    }
}

enum Format {
    static func time(_ seconds: Double) -> String {
        let s = max(0, Int(seconds.rounded(.down)))
        return s >= 3600 ? String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : String(format: "%d:%02d", s / 60, s % 60)
    }

    static func bytes(_ n: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(n), countStyle: .file)
    }
}

extension Item: Identifiable {}
extension Track: Identifiable {}

extension Item {
    var isCollection: Bool { kind != .track }
    var symbol: String {
        switch kind {
        case .track: "music.note"
        case .album: "square.stack"
        case .artist: "music.mic"
        case .playlist: "music.note.list"
        case .show: Self.showSymbol
        }
    }

    static let showSymbol = "antenna.radiowaves.left.and.right"
}

extension Track {
    /// Spotify songs and Uploads from the Stream node can be downloaded; a device's own files are already here.
    var downloadable: Bool { source == .spotify || remote }

    var item: Item {
        Item(id: id, kind: .track, source: source, title: title, subtitle: artist, art: art, downloaded: downloaded)
    }
}

/// Spacing and corner radii shared by every screen, so edges line up.
enum Metrics {
    /// Side margin of pages, lists and headers.
    static let page: CGFloat = 20
    /// The right edge of rows that end in text (song lengths): on the Mac it also
    /// clears the overlay scroll bar.
    #if os(macOS)
    static let pageTrailing: CGFloat = 34
    #else
    static let pageTrailing: CGFloat = 20
    #endif
    /// Side margin of Now Playing's controls.
    static let nowPlaying: CGFloat = 30
    /// The Now Playing cover sits this much further in than the controls.
    static let coverInset: CGFloat = 10
    /// Gap between artwork and the text beside it.
    static let artGap: CGFloat = 12
    /// Corner radius for artwork at a given size: small thumbnails are tighter.
    static func radius(for size: CGFloat) -> CGFloat {
        switch size {
        case ..<36: 4
        case ..<64: 6
        case ..<160: 10
        default: 14
        }
    }
}

/// A large page title. iPhone shows it in the navigation bar; the Mac window
/// has no title bar, so it sits at the top of the page.
struct PageTitle: View {
    let text: String
    var body: some View {
        #if os(macOS)
        Text(text)
            .font(.largeTitle.weight(.bold))
            .frame(maxWidth: .infinity, alignment: .leading)
            .padding(.top, 8)
            .padding(.bottom, 4)
        #endif
    }
}

/// Motion used across the app, so everything moves with the same physics.
extension Animation {
    static let player = Animation.spring(response: 0.42, dampingFraction: 0.86)
    static let press = Animation.spring(response: 0.25, dampingFraction: 0.7)
}

/// Buttons that dip slightly when pressed, like system controls.
struct PressableStyle: ButtonStyle {
    var scale: CGFloat = 0.94
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .scaleEffect(configuration.isPressed ? scale : 1)
            .opacity(configuration.isPressed ? 0.85 : 1)
            .animation(.press, value: configuration.isPressed)
    }
}

extension ButtonStyle where Self == PressableStyle {
    static var pressable: PressableStyle { PressableStyle() }
}

/// The ⬇ marker shared by synced local files and Spotify downloads.
struct DownloadedBadge: View {
    @Environment(\.accent) private var accent

    var body: some View {
        Image(systemName: "arrow.down.circle.fill")
            .font(.caption2)
            .foregroundStyle(accent)
            .accessibilityLabel("Downloaded")
    }
}

extension View {
    /// All 44 points round a symbol answer a tap on a phone, without moving what's next to it.
    func target() -> some View {
        #if os(iOS)
        contentShape(Rectangle().inset(by: -11))
        #else
        contentShape(.rect)
        #endif
    }
    /// Symbols in a fixed row grow with the text up to the largest standard size, so the row never runs off the screen.
    func fixedRow() -> some View { dynamicTypeSize(...DynamicTypeSize.xxxLarge) }
}

/// "FLAC 24/96" in a small glass capsule.
struct QualityChip: View {
    let text: String
    var body: some View {
        if !text.isEmpty {
            Text(text)
                .font(.caption2.weight(.semibold).monospacedDigit())
                .padding(.horizontal, 8)
                .padding(.vertical, 3)
                .glassEffect(.regular, in: .capsule)
        }
    }
}

struct Toast: View {
    let text: String
    var body: some View {
        Text(text)
            .font(.subheadline.weight(.medium))
            .padding(.horizontal, 16)
            .padding(.vertical, 10)
            .glassEffect(.regular, in: .capsule)
            .transition(.move(edge: .top).combined(with: .opacity))
    }
}

/// Scroll-in effect for grid tiles and rows: a touch of scale and fade at the edges.
extension View {
    func scrollPolish() -> some View {
        scrollTransition(.interactive, axis: .vertical) { content, phase in
            // Only a fade: scaling a full-width row pulls its leading edge in, out of line.
            content.opacity(phase.isIdentity ? 1 : 0.6)
        }
    }
}

/// Text that opens a page (an artist's name): plain, underlined under the pointer.
struct TextLinkStyle: ButtonStyle {
    func makeBody(configuration: Configuration) -> some View {
        Link(configuration: configuration)
    }

    private struct Link: View {
        let configuration: ButtonStyleConfiguration
        @State private var hover = false

        var body: some View {
            configuration.label
                .underline(hover)
                .opacity(configuration.isPressed ? 0.55 : 1)
                .contentShape(Rectangle())
                .onHover { hover = $0 }
        }
    }
}

extension ButtonStyle where Self == TextLinkStyle {
    static var textLink: TextLinkStyle { TextLinkStyle() }
}

/// One line of text that, when it doesn't fit, scrolls through after a pause and
/// loops, fading at the edges (song titles in the playing bar and Now Playing).
struct MarqueeText: View {
    let text: String
    @Environment(\.onScreen) private var onScreen
    @State private var full: CGFloat = 0
    @State private var box: CGFloat = 0
    private let gap: CGFloat = 32
    private let speed: CGFloat = 30
    private let pause: Double = 2.5

    var body: some View {
        let overflow = full > box + 1
        Text(text)
            .lineLimit(1)
            .opacity(0)
            .overlay(alignment: .leading) {
                // Drawn only while it moves: not while it rests at the start of each lap, nor where no one sees it.
                if overflow, onScreen {
                    TimelineView(MarqueeSchedule(rest: pause, travel: Double((full + gap) / speed))) { ctx in
                        lane(overflow: true).offset(x: -offset(at: ctx.date))
                    }
                } else {
                    lane(overflow: overflow)
                }
            }
            .clipped()
            .mask {
                if overflow {
                    LinearGradient(stops: [.init(color: .clear, location: 0), .init(color: .black, location: 0.04),
                                           .init(color: .black, location: 0.9), .init(color: .clear, location: 1)],
                                   startPoint: .leading, endPoint: .trailing)
                } else {
                    Rectangle()
                }
            }
            .background {
                Text(text).lineLimit(1).fixedSize().hidden()
                    .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { full = $0 }
            }
            .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { box = $0 }
            .accessibilityElement()
            .accessibilityLabel(text)
    }

    private func lane(overflow: Bool) -> some View {
        HStack(spacing: gap) {
            Text(text)
            if overflow { Text(text) }
        }
        .fixedSize()
    }

    private func offset(at date: Date) -> CGFloat {
        let distance = full + gap
        let travel = Double(distance / speed)
        let t = date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: pause + travel)
        return t < pause ? 0 : CGFloat(t - pause) * speed
    }
}

/// A marquee's frames: 60 a second while the text moves, and none while it rests at the start of each lap.
struct MarqueeSchedule: TimelineSchedule {
    let rest: Double
    let travel: Double

    func entries(from start: Date, mode: TimelineScheduleMode) -> AnyIterator<Date> {
        let lap = rest + travel
        let frame = mode == .lowFrequency ? 1.0 : 1.0 / 60
        var next = start
        return AnyIterator {
            let date = next
            let t = date.timeIntervalSinceReferenceDate.truncatingRemainder(dividingBy: lap)
            next = t < rest ? date.addingTimeInterval(rest - t) : date.addingTimeInterval(frame)
            return date
        }
    }
}
