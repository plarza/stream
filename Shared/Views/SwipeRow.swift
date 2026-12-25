import AzaUI
import StreamBindings
import SwiftUI

extension EnvironmentValues {
    /// What's written over the cover's colours is white; in the Mac's side panel it's the window's own ink.
    @Entry var ink = Color.white
}

/// The last value something was drawn at, for catching it on its way.
final class Seen { var at: CGFloat = 0 }

#if os(iOS)
/// A song's row that can be pulled: to the right it plays next; to the left, in your own playlists, it's taken out.
/// The row lifts onto a card of its own and stays under the finger. A capsule grows from the margin behind it; past
/// the mark it fills and says what letting go will do. Pulled back before that, nothing happens.
struct SwipeRow<Row: View>: View {
    let next: () -> Void
    let remove: (() -> Void)?
    let row: Row

    init(next: @escaping () -> Void, remove: (() -> Void)? = nil, @ViewBuilder row: () -> Row) {
        (self.next, self.remove, self.row) = (next, remove, row())
    }

    @State private var at: CGFloat = 0
    @State private var done = false
    /// Where the row is drawn at this moment, on its way somewhere too: caught there, it goes on from there.
    @State private var seen = Seen()
    @State private var from: CGFloat = 0

    var body: some View {
        Stage(at: at, done: done, seen: seen, row: row)
            .gesture(Pull(leftToo: remove != nil, began: { from = seen.at }, moved: { moved(from + $0) }, ended: { ended(from + $0, $1) }))
            .onChange(of: abs(at) >= Swipe.mark && !done) { _, past in if past { Haptic.grab.play() } }
            .accessibilityAction(named: "Play Next", next)
            .accessibilityActions { if let remove { Button("Remove from Playlist", action: remove) } }
    }

    private func moved(_ x: CGFloat) {
        done = false
        at = remove == nil ? max(0, x) : x
    }

    /// Let go at `x`, moving at `speed` points a second.
    private func ended(_ x: CGFloat, _ speed: CGFloat) {
        // Past the mark, or flicked so that it would be. Never against the way it was last moving to get there.
        let reach = abs(x) >= Swipe.mark || (x * speed > 0 && abs(x) > 24 && abs(x + speed * 0.125) >= Swipe.mark && abs(speed) > 512)
        let home = Motion.move.released(at: speed, over: -x)
        guard reach, x > 0 || remove != nil else { return withAnimation(home) { at = 0 } } // aza: AzaUI's spring, let go
        done = true
        x > 0 ? next() : remove?()
        withAnimation(home) { at = 0 } completion: { done = false } // aza: AzaUI's spring, let go
    }
}

private enum Swipe {
    /// Let go past this, and it's done.
    static let mark: CGFloat = 112
}

/// One moment of the swipe, drawn from how far the row is: so it can be pulled, let go and caught at any of them.
private struct Stage<Row: View>: View, Animatable {
    var at: CGFloat
    let done: Bool
    let seen: Seen
    let row: Row
    @Environment(\.accent) private var accent

    var animatableData: CGFloat {
        get { at }
        set { at = newValue }
    }

    var body: some View {
        seen.at = at
        return row
            .padding(.horizontal, 8)
            .frame(minHeight: 44)
            .background {
                if at != 0 {
                    RoundedRectangle(cornerRadius: Corner.medium, style: .continuous)
                        // On black a white card's shadow is nothing: the card is lighter instead.
                        .fill(Color.raised)
                        .shadow(color: .black.opacity(0.14), radius: 10, y: 3)
                        .opacity(min(1, abs(at) / 12))
                }
            }
            .padding(.horizontal, Metrics.page - 8)
            .offset(x: at)
            .background(alignment: at < 0 ? .trailing : .leading) { if abs(at) > 24 { capsule } }
            .contentShape(Rectangle())
    }

    private var capsule: some View {
        let on = abs(at) >= Swipe.mark || done, right = at > 0
        let ground: AnyShapeStyle = right ? AnyShapeStyle(accent) : AnyShapeStyle(Color.bad)
        return HStack(spacing: 6) {
            if !right, on, !done { Text("Remove").type(.label).fixedSize() }
            Image(systemName: done ? "checkmark" : right ? "text.line.first.and.arrowtriangle.forward" : "minus.circle").type(.label)
            if right, on, !done { Text("Next").type(.label).fixedSize() }
        }
        .foregroundStyle(on ? AnyShapeStyle(.white) : ground)
        // From the margin to 12 short of the card.
        .frame(width: max(24, abs(at) - 20), height: 36)
        .background { Capsule().fill(ground).opacity(on ? 1 : 0.15) }
        .clipShape(.capsule)
        .opacity(min(1, (abs(at) - 24) / 24))
        .padding(.horizontal, Metrics.page)
        .motion(.quick, value: on)
        .accessibilityHidden(true)
    }
}

/// A pull to the side, and only that: up and down stays the page's, and the screen's left edge stays Back's.
struct Pull: UIGestureRecognizerRepresentable {
    let leftToo: Bool
    var on = true
    var began: () -> Void = {}
    let moved: (CGFloat) -> Void
    let ended: (CGFloat, CGFloat) -> Void

    final class Coordinator: NSObject, UIGestureRecognizerDelegate {
        var leftToo = false, on = true

        func gestureRecognizerShouldBegin(_ g: UIGestureRecognizer) -> Bool {
            guard on, let g = g as? UIPanGestureRecognizer else { return false }
            let v = g.velocity(in: g.view)
            return abs(v.x) > 1.5 * abs(v.y) && (v.x > 0 || leftToo)
        }

        /// Going back has two swipes: from the screen's edge, and since iOS 26 from anywhere on the page.
        private func back(_ g: UIGestureRecognizer) -> UINavigationController? {
            sequence(first: g.view as UIResponder?, next: { $0?.next }).lazy.compactMap { $0 as? UINavigationController }.first
        }

        /// The one from the edge goes first.
        func gestureRecognizer(_ g: UIGestureRecognizer, shouldRequireFailureOf other: UIGestureRecognizer) -> Bool {
            other === back(g)?.interactivePopGestureRecognizer
        }

        /// The one from anywhere, and what else pans here, waits to hear that this isn't a pull: up and down, that's at once.
        func gestureRecognizer(_ g: UIGestureRecognizer, shouldBeRequiredToFailBy other: UIGestureRecognizer) -> Bool {
            let back = back(g)
            return other === back?.interactiveContentPopGestureRecognizer || (other is UIPanGestureRecognizer && other !== back?.interactivePopGestureRecognizer)
        }
    }

    func makeCoordinator(converter: CoordinateSpaceConverter) -> Coordinator { Coordinator() }

    func makeUIGestureRecognizer(context: Context) -> UIPanGestureRecognizer {
        let g = UIPanGestureRecognizer()
        g.maximumNumberOfTouches = 1
        g.delegate = context.coordinator
        return g
    }

    func updateUIGestureRecognizer(_ g: UIPanGestureRecognizer, context: Context) { (context.coordinator.leftToo, context.coordinator.on) = (leftToo, on) }

    func handleUIGestureRecognizerAction(_ g: UIPanGestureRecognizer, context: Context) {
        // Not the row's own view, which moves along.
        let x = g.translation(in: g.view?.window).x
        switch g.state {
        case .began:
            began()
            g.setTranslation(.zero, in: g.view?.window)
        case .changed: moved(x)
        case .ended: ended(x, g.velocity(in: g.view?.window).x)
        case .cancelled, .failed: ended(0, 0)
        default: break
        }
    }
}
#endif
