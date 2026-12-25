import AzaUI
import StreamBindings
import SwiftUI

extension EnvironmentValues {
    /// What's written over the cover's colours is white; in the Mac's side panel it's the window's own ink.
    @Entry var ink = Color.white
}

#if os(iOS)
extension View {
    /// A song's row, margins and all: to the right it plays next; to the left, in your own playlists, it's taken out.
    func songSwipes(next songs: SongList, remove: (() -> Void)? = nil) -> some View {
        padding(.horizontal, Metrics.page).frame(minHeight: 44)
            .swipes(right: SwipeAction("Next", "text.line.first.and.arrowtriangle.forward") { AppModel.shared.playNext(songs) },
                    left: remove.map { SwipeAction("Remove", "minus.circle", red: true, $0) })
    }
}
#endif

/// The last value something was drawn at, for catching it on its way.
final class Seen { var at: CGFloat = 0 }

#if os(iOS)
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
