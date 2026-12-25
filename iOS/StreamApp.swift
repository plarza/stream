import StreamBindings
import AzaUI
import SwiftUI

@main
struct StreamApp: App {
    @State private var model = AppModel.shared
    @Environment(\.scenePhase) private var phase

    init() {
        // Tests and screenshots: pushes, sheets and transitions land at once, so UI tests
        // don't wait out every animation and shots never catch one halfway.
        if AppModel.isTesting { UIView.setAnimationsEnabled(false) }
    }

    var body: some Scene {
        WindowGroup {
            WhenOpen { RootView() }
                .environment(model)
                .azaUI(Life.app, accent: Life.accent, asksAtLaunch: !AppModel.isTesting)
                .onContinueUserActivity("network.aza.stream.playing") { model.continueActivity($0) }
                .onOpenURL { model.handle(url: $0) }
                .onChange(of: phase) { _, p in
                    if p == .active { model.life?.awake() }
                    if p == .background { model.life?.left() }
                }
        }
    }
}

struct RootView: View {
    @Environment(AppModel.self) private var model
    @State private var tab: TabID = .home
    @State private var search = SearchModel()
    @State private var homePath = NavigationPath()
    @State private var libraryPath = NavigationPath()
    @State private var searchPath = NavigationPath()
    @Namespace private var zoom
    @FocusState private var searching: Bool

    enum TabID: Hashable { case home, library, search }

    var body: some View {
        @Bindable var model = model
        TabView(selection: Binding(get: { tab }, set: { new in
            // Search again while it's up: straight to typing.
            if new == .search, tab == .search { searching = true }
            tab = new
        })) {
            Tab("Home", systemImage: "house.fill", value: .home) {
                NavigationStack(path: $homePath) {
                    HomeView()
                        .navigationTitle("Home")
                        .profileButton { model.showSettings = true }
                        .destinations()
                }
            }
            Tab("Library", systemImage: "square.stack.fill", value: .library) {
                NavigationStack(path: $libraryPath) {
                    LibraryView()
                        .navigationTitle("Library")
                        .profileButton { model.showSettings = true }
                        .destinations()
                }
            }
            Tab(value: .search, role: .search) {
                NavigationStack(path: $searchPath) {
                    SearchResultsView(search: search)
                        .navigationTitle("Search")
                        .profileButton { model.showSettings = true }
                        .destinations()
                }
                // Always showing: by default it's a drawer under the title that scrolls
                // away and comes back collapsed. (On the TabView it shows on every tab.)
                .searchable(text: $search.query, placement: .navigationBarDrawer(displayMode: .always), prompt: "Search")
                .searchFocused($searching)
            }
        }
        // The playing bar stays full size while lists scroll.
        .tabBarMinimizeBehavior(.never)
        .tabViewBottomAccessory {
            MiniPlayer()
                .matchedTransitionSource(id: "nowplaying", in: zoom)
                // Nothing on, there's nothing to open.
                .onTapGesture { if model.player.track != nil { model.showNowPlaying = true } }
                // Swiped aside for the next song or the one before, as the cover is.
                .simultaneousGesture(DragGesture(minimumDistance: 24).onEnded { model.skip($0) })
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("miniPlayer")
        }
        .fullScreenCover(isPresented: $model.showNowPlaying, onDismiss: openPending) {
            NowPlayingView()
                .navigationTransition(.zoom(sourceID: "nowplaying", in: zoom))
        }
        .sheet(isPresented: $model.showSettings) { ProfileView() }
        .sheet(item: $model.newPlaylist) { NewPlaylistSheet(request: $0) }
        .overlay(alignment: .top) {
            if let t = model.toast { Toast(text: t).padding(.top, 8) }
        }
        .onChange(of: model.openRequested) {
            // Deep links and search results open in the tab you're on, at once, while
            // Now Playing (if it's up) closes over the page.
            openPending()
            model.showNowPlaying = false
        }
        .onChange(of: model.libraryRequest) {
            guard let s = model.libraryRequest else { return }
            model.libraryRequest = nil
            tab = .library
            libraryPath = NavigationPath([s])
        }
        .onChange(of: model.searchRequest) {
            guard let q = model.searchRequest else { return }
            model.searchRequest = nil
            tab = .search
            search.query = q
        }
        .onChange(of: model.resetRequested) {
            model.showSettings = false
            search.query = ""
            homePath = NavigationPath()
            libraryPath = NavigationPath()
            searchPath = NavigationPath()
            tab = .home
        }
    }

    private func openPending() {
        guard let item = model.pendingNavigation else { return }
        model.pendingNavigation = nil
        // Already there: going to the same page again adds nothing to Back.
        guard item.id != model.currentPage else { return }
        switch tab {
        case .home: homePath.append(item)
        case .library: libraryPath.append(item)
        case .search: searchPath.append(item)
        }
    }
}

extension View {
    /// The profile button level with each tab's large title.
    func profileButton(_ open: @escaping () -> Void) -> some View {
        toolbarTitleDisplayMode(.inlineLarge)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    ProfileButton(size: 36, action: open)
                }
                .sharedBackgroundVisibility(.hidden)
            }
    }

    /// Album/playlist/artist pages and library sections, wherever we navigate from.
    func destinations() -> some View {
        navigationDestination(for: Item.self) { CollectionView(item: $0) }
            .navigationDestination(for: LibrarySection.self) { SectionView(section: $0) }
            .navigationDestination(for: LibraryPage.self) { _ in HistoryView() }
    }
}

/// How far the song is, along the small player's edge. One animation the system runs from here to the
/// song's end: the app does nothing for it until something changes.
private struct ProgressLine: UIViewRepresentable {
    @Environment(AppModel.self) private var model
    @Environment(\.accent) private var accent

    final class Line: UIView {
        let bar = CALayer()
        var again: (() -> Void)?

        override init(frame: CGRect) {
            super.init(frame: frame)
            isUserInteractionEnabled = false
            clipsToBounds = true
            layer.cornerRadius = 1
            backgroundColor = .label.withAlphaComponent(0.1)
            bar.anchorPoint = CGPoint(x: 0, y: 0.5)
            layer.addSublayer(bar)
            NotificationCenter.default.addObserver(self, selector: #selector(back), name: UIApplication.willEnterForegroundNotification, object: nil)
        }

        required init?(coder: NSCoder) { nil }
        @objc private func back() { again?() }
        override func layoutSubviews() { super.layoutSubviews(); again?() }
    }

    func makeUIView(context: Context) -> Line { Line() }

    func updateUIView(_ v: Line, context: Context) {
        let state = model.player, whole = Double(state.track?.durationMs ?? 0) / 1000
        v.bar.backgroundColor = UIColor(accent).cgColor
        v.again = { [weak v, model] in
            guard let v, whole > 0 else { return }
            let at = min(1, model.position() / whole)
            CATransaction.begin()
            CATransaction.setDisableActions(true)
            v.bar.bounds = v.bounds
            v.bar.position = CGPoint(x: 0, y: v.bounds.midY)
            v.bar.transform = CATransform3DMakeScale(max(at, 0.0001), 1, 1)
            v.bar.removeAllAnimations()
            if state.status == .playing {
                let a = CABasicAnimation(keyPath: "transform.scale.x")
                (a.fromValue, a.toValue) = (at, 1)
                a.duration = whole * (1 - at)
                a.fillMode = .forwards
                a.isRemovedOnCompletion = false
                // A pixel every quarter of a second or so.
                a.preferredFrameRateRange = CAFrameRateRange(minimum: 4, maximum: 15, preferred: 8)
                v.bar.add(a, forKey: "on")
            }
            CATransaction.commit()
        }
        v.again?()
    }
}

/// The glass pill above the tab bar, laid out like Apple Music's: art 16pt in,
/// title and artist beside it, then play and next in 44pt cells.
struct MiniPlayer: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        let t = model.player.track
        let playing = model.player.status == .playing
        HStack(spacing: 0) {
            art(t)
            VStack(alignment: .leading, spacing: 0) {
                MarqueeText(text: t?.title ?? "Not Playing")
                    .font(.system(size: 15, weight: .semibold))
                    .accessibilityIdentifier("mini.title")
                if let a = t?.artist {
                    Text(a).font(.system(size: 13)).foregroundStyle(.secondary).lineLimit(1)
                }
            }
            .padding(.leading, 10)
            .id(t?.id)
            .transition(.blurReplace)
            Spacer(minLength: 4)
            Button { if t == nil { model.playLast() } else { model.toggle() } } label: {
                Image(systemName: playing ? "pause.fill" : "play.fill")
                    .font(.system(size: 19))
                    .contentTransition(.symbolEffect(.replace))
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.8))
            .foregroundStyle(.primary)
            .disabled(t == nil && model.home?.recents.isEmpty != false && model.home?.songs.isEmpty != false)
            .accessibilityLabel(playing ? "Pause" : "Play")
            .accessibilityIdentifier("mini.playPause")
            Button { model.next() } label: {
                Image(systemName: "forward.fill")
                    .font(.system(size: 19))
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.8))
            .foregroundStyle(t == nil ? .tertiary : .primary)
            .disabled(t == nil)
            .accessibilityLabel("Next")
            .accessibilityIdentifier("mini.next")
        }
        .padding(.leading, 12)
        .padding(.trailing, 6)
        .frame(minHeight: 56)
        .overlay(alignment: .bottom) { if t != nil { ProgressLine().frame(height: 2).padding(.horizontal, 24) } }
        .contentShape(Rectangle())
        .animation(.smooth, value: t?.id)
    }

    @ViewBuilder
    private func art(_ t: Track?) -> some View {
        if let t {
            ArtworkView(url: t.art, size: 38, cornerRadius: 7)
        } else {
            RoundedRectangle(cornerRadius: 7, style: .continuous)
                .fill(.quaternary)
                .frame(width: 38, height: 38)
                .overlay {
                    Image(systemName: "music.note")
                        .font(.system(size: 16, weight: .medium))
                        .foregroundStyle(.secondary)
                }
        }
    }
}
