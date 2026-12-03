import SwiftUI
#if os(macOS)
import AppKit
#endif

extension EnvironmentValues {
    /// Whether any of the window a view is in can be seen. On a Mac a window that's closed, hidden, covered or on a
    /// sleeping display can't, and SwiftUI goes on drawing what moves in it all the same: what moves only moves
    /// while this is true. (On iPhone and iPad an app in the background isn't drawn at all.)
    @Entry var onScreen = true
}

extension View {
    /// Tells the views inside whether their window can be seen (`onScreen`): put it at the top of each window.
    func tracksOnScreen() -> some View { modifier(OnScreenTracker()) }
}

private struct OnScreenTracker: ViewModifier {
    @State private var onScreen = true

    func body(content: Content) -> some View {
        #if os(macOS)
        content
            .environment(\.onScreen, onScreen)
            .background(WindowWatch { visible in if onScreen != visible { onScreen = visible } })
        #else
        content
        #endif
    }
}

#if os(macOS)
/// Watches the window it's in for being seen, as macOS reports it (occlusion).
private struct WindowWatch: NSViewRepresentable {
    let changed: (Bool) -> Void

    func makeNSView(context: Context) -> Probe { Probe(changed) }
    func updateNSView(_ view: Probe, context: Context) {}

    final class Probe: NSView {
        private let changed: (Bool) -> Void
        private var observer: NSObjectProtocol?

        init(_ changed: @escaping (Bool) -> Void) {
            self.changed = changed
            super.init(frame: .zero)
        }

        required init?(coder: NSCoder) { nil }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if let observer { NotificationCenter.default.removeObserver(observer) }
            observer = nil
            guard let window else { return changed(false) }
            observer = NotificationCenter.default.addObserver(forName: NSWindow.didChangeOcclusionStateNotification, object: window,
                                                              queue: .main) { [weak self] _ in
                MainActor.assumeIsolated { self?.report() }
            }
            report()
        }

        private func report() { changed(window?.occlusionState.contains(.visible) == true) }
    }
}
#endif
