import QuartzCore
import SwiftUI

/// How a line too long for its box goes round: it rests, then moves its own length and a gap to the
/// left, where the copy after it stands just as it did, and starts again.
nonisolated struct Lap: Equatable {
    static let gap: CGFloat = 32
    static let speed: CGFloat = 30
    static let rest: Double = 2.5

    /// Nil for a line that fits.
    init?(text: CGFloat, box: CGFloat) {
        guard text > box + 1, box > 0, text.isFinite else { return nil }
        distance = text + Self.gap
    }

    let distance: CGFloat
    var duration: Double { Self.rest + Double(distance / Self.speed) }

    /// The whole of it as one animation. The system's render server runs it: the app does nothing
    /// for it, however long it goes on.
    var animation: CAKeyframeAnimation {
        let a = CAKeyframeAnimation(keyPath: "transform.translation.x")
        a.values = [0, 0, -distance] as [CGFloat]
        a.keyTimes = [0, NSNumber(value: Self.rest / duration), 1]
        a.duration = duration
        a.repeatCount = .infinity
        // Text moves half a point a frame at 60: more frames would show nothing more.
        a.preferredFrameRateRange = CAFrameRateRange(minimum: 30, maximum: 60, preferred: 60)
        return a
    }
}

/// One line of text that, when it doesn't fit, scrolls through after a pause and
/// loops, fading at the edges (song titles in the playing bar and Now Playing).
struct MarqueeText: View {
    let text: String
    @Environment(\.onScreen) private var onScreen
    @State private var full: CGFloat = 0
    @State private var box: CGFloat = 0

    var body: some View {
        let lap = Lap(text: full, box: box)
        Text(text)
            .lineLimit(1)
            .opacity(0)
            .overlay(alignment: .leading) {
                if let lap {
                    Moving(text: text, lap: lap, on: onScreen)
                } else {
                    Text(text).lineLimit(1).fixedSize()
                }
            }
            .clipped()
            .mask {
                if lap != nil {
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
}

/// The line and its copy, drawn once onto a layer of their own, which the lap moves.
private struct Lane: View {
    let text: String
    let around: EnvironmentValues

    var body: some View {
        HStack(spacing: Lap.gap) {
            Text(text)
            Text(text)
        }
        .fixedSize()
        // The font and the colour it has where it's shown.
        .environment(\.self, around)
    }
}

private struct Moving {
    let text: String
    let lap: Lap
    let on: Bool

    @MainActor func update(_ layer: CALayer?) {
        guard let layer else { return }
        guard on else { return layer.removeAnimation(forKey: "lap") }
        let running = layer.animation(forKey: "lap") as? CAKeyframeAnimation
        if running?.duration != lap.duration { layer.add(lap.animation, forKey: "lap") }
    }
}

#if os(iOS)
extension Moving: UIViewRepresentable {
    final class Host: UIView {
        let hosting: UIHostingController<Lane>
        var again: (() -> Void)?

        init(_ lane: Lane) {
            hosting = UIHostingController(rootView: lane)
            super.init(frame: .zero)
            hosting.view.backgroundColor = .clear
            hosting.safeAreaRegions = []
            isUserInteractionEnabled = false
            addSubview(hosting.view)
            // iOS takes animations off every layer when the app is left.
            NotificationCenter.default.addObserver(self, selector: #selector(back), name: UIApplication.willEnterForegroundNotification, object: nil)
        }

        required init?(coder: NSCoder) { nil }
        @objc private func back() { again?() }
        override func didMoveToWindow() { super.didMoveToWindow(); if window != nil { again?() } }
        override func layoutSubviews() {
            super.layoutSubviews()
            let width = hosting.sizeThatFits(in: CGSize(width: CGFloat.greatestFiniteMagnitude, height: bounds.height)).width
            hosting.view.bounds.size = CGSize(width: width, height: bounds.height)
            hosting.view.center = CGPoint(x: width / 2, y: bounds.midY)
        }
    }

    func makeUIView(context: Context) -> Host { Host(Lane(text: text, around: context.environment)) }

    func updateUIView(_ v: Host, context: Context) {
        v.hosting.rootView = Lane(text: text, around: context.environment)
        v.setNeedsLayout()
        v.again = { [weak v] in update(v?.hosting.view.layer) }
        update(v.hosting.view.layer)
    }

    func sizeThatFits(_ p: ProposedViewSize, uiView: Host, context: Context) -> CGSize? { p.replacingUnspecifiedDimensions() }
}
#else
extension Moving: NSViewRepresentable {
    final class Host: NSView {
        let hosting: NSHostingView<Lane>
        var again: (() -> Void)?

        init(_ lane: Lane) {
            hosting = NSHostingView(rootView: lane)
            super.init(frame: .zero)
            wantsLayer = true
            hosting.wantsLayer = true
            hosting.safeAreaRegions = []
            addSubview(hosting)
        }

        required init?(coder: NSCoder) { nil }
        override var isFlipped: Bool { true }
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func viewDidMoveToWindow() { super.viewDidMoveToWindow(); if window != nil { again?() } }
        override func layout() {
            super.layout()
            hosting.frame = CGRect(x: 0, y: 0, width: hosting.fittingSize.width, height: bounds.height)
        }
    }

    func makeNSView(context: Context) -> Host { Host(Lane(text: text, around: context.environment)) }

    func updateNSView(_ v: Host, context: Context) {
        v.hosting.rootView = Lane(text: text, around: context.environment)
        v.needsLayout = true
        v.again = { [weak v] in update(v?.hosting.layer) }
        update(v.hosting.layer)
    }

    func sizeThatFits(_ p: ProposedViewSize, nsView: Host, context: Context) -> CGSize? { p.replacingUnspecifiedDimensions() }
}
#endif
