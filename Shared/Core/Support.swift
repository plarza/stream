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

    /// It, or the songs in it.
    var songs: SongList { kind == .track ? .these(ids: [id]) : .of(id: id) }
}

extension Track {
    /// Spotify songs and Uploads from the Stream node can be downloaded; a device's own files are already here.
    var downloadable: Bool { source == .spotify || remote }

    var item: Item {
        Item(id: id, kind: .track, source: source, title: title, subtitle: artist, art: art, downloaded: downloaded)
    }
}

extension SongOrder {
    /// The list's own order, all of it.
    static let own = SongOrder(sort: .own, reversed: false, find: "")
}

/// Spacing and corner radii shared by every screen, so edges line up.
enum Metrics {
    /// Side margin of pages, lists and headers. On iPhone the system's own, where its titles, back button and search field stand.
    #if os(iOS)
    static let page: CGFloat = 16
    #else
    static let page: CGFloat = 20
    #endif
    /// The right edge of rows that end in text (song lengths): on the Mac it also
    /// clears the overlay scroll bar.
    #if os(macOS)
    static let pageTrailing: CGFloat = 34
    #else
    static let pageTrailing: CGFloat = page
    #endif
    /// Side margin of Now Playing's controls.
    static let nowPlaying: CGFloat = 28
    /// Gap between artwork and the text beside it.
    static let artGap: CGFloat = 14
    /// Corner radius for artwork at a given size: small thumbnails are tighter.
    static func radius(for size: CGFloat) -> CGFloat {
        switch size {
        case ..<36: 4
        case ..<40: 7
        case ..<64: 9
        case ..<120: 10
        case ..<240: 12
        default: 14
        }
    }
}

/// The app's screens, from when the library is open: a few milliseconds, or as long as the first
/// launch takes to bring in what the app kept before.
struct WhenOpen<Content: View>: View {
    @ViewBuilder let content: Content
    @Environment(AppModel.self) private var model
    @State private var slow = false

    var body: some View {
        if model.isOpen {
            // The colour as it was picked, as Stream always had it: AzaUI's own is darkened to be read as text.
            content.tint(Appearance.shared.fill)
        } else if let why = model.cannotOpen {
            ContentUnavailableView("Couldn’t open your library", systemImage: "exclamationmark.triangle", description: Text(why))
        } else {
            ZStack { if slow { ProgressView() } }
                .frame(maxWidth: .infinity, maxHeight: .infinity)
                .task {
                    try? await Task.sleep(for: .milliseconds(512))
                    slow = true
                }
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
    /// A symbol in a row: on a phone 44 points answer. At the row's end it's drawn at its own edge, which is the margin's.
    func cell(_ align: Alignment = .center) -> some View {
        #if os(iOS)
        frame(width: 44, height: 44, alignment: align).contentShape(Rectangle())
        #else
        frame(minWidth: 24, minHeight: 32, alignment: align).contentShape(Rectangle())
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
