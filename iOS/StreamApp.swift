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
                .azaUI(Life.app, accent: Life.accent)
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
                .modifier(Floor())
            }
            Tab("Library", systemImage: "square.stack.fill", value: .library) {
                NavigationStack(path: $libraryPath) {
                    LibraryView()
                        .navigationTitle("Library")
                        .profileButton { model.showSettings = true }
                        .destinations()
                }
                .modifier(Floor())
            }
            Tab(value: .search, role: .search) {
                NavigationStack(path: $searchPath) {
                    SearchResultsView(search: search)
                        .navigationTitle("Search")
                        .profileButton { model.showSettings = true }
                        .destinations()
                }
                .modifier(Floor())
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
                .accessibilityElement(children: .contain)
                .accessibilityIdentifier("miniPlayer")
        }
        .fullScreenCover(isPresented: $model.showNowPlaying, onDismiss: openPending) {
            NowPlayingView()
                .navigationTransition(.zoom(sourceID: "nowplaying", in: zoom))
        }
        .settings($model.showSettings) { StreamSettings().environment(model) }
        .sheet(item: $model.newPlaylist) { NewPlaylistSheet(request: $0) }
        // Over the small player and the tabs.
        .onAppear { Passing.shared.above = Space.x64 * 2 }
        // From the start: what a link asked for before there was a screen is waiting.
        .onChange(of: model.openRequested, initial: true) {
            guard model.openRequested > 0 else { return }
            // Deep links and search results open in the tab you're on, at once, while
            // Now Playing (if it's up) closes over the page.
            openPending()
            model.showNowPlaying = false
        }
        .onChange(of: model.libraryRequest, initial: true) {
            guard let s = model.libraryRequest else { return }
            model.libraryRequest = nil
            tab = .library
            libraryPath = s.map { NavigationPath([$0]) } ?? NavigationPath()
        }
        .onChange(of: model.searchRequest, initial: true) {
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
                    ProfileButton(action: open)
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

/// The page goes over into its own ground before the small player, so nothing is read through the glass or shows
/// past its ends.
private struct Floor: ViewModifier {
    func body(content: Content) -> some View {
        content.overlay(alignment: .bottom) {
            VStack(spacing: 0) {
                LinearGradient(colors: [Color.ground.opacity(0), Color.ground], startPoint: .top, endPoint: .bottom).frame(height: 32)
                Color.ground.frame(height: 1).background(Color.ground, ignoresSafeAreaEdges: .bottom)
            }
            .allowsHitTesting(false)
            .accessibilityHidden(true)
        }
    }
}

/// The glass pill above the tab bar, laid out like Apple Music's: art 16pt in,
/// title and artist beside it, then play and next in 44pt cells.
struct MiniPlayer: View {
    @Environment(AppModel.self) private var model
    @State private var across: CGFloat = 240

    var body: some View {
        let t = model.player.track
        let playing = model.player.status == .playing
        HStack(spacing: 0) {
            // Pulled aside, the next song or the one before comes along, as the cover does in Now Playing.
            SongPager(width: across) { song($0) }
                // One element that names the song playing: the pages beside it aren't there for VoiceOver.
                .accessibilityElement(children: .ignore)
                .accessibilityLabel(t?.title ?? "Not Playing")
                .accessibilityValue(t?.artist ?? "")
                .accessibilityIdentifier("mini.title")
                .frame(maxWidth: .infinity)
                .onGeometryChange(for: CGFloat.self) { $0.size.width } action: { across = $0 }
                .mask {
                    HStack(spacing: 0) {
                        LinearGradient(colors: [.clear, .black], startPoint: .leading, endPoint: .trailing).frame(width: 12)
                        Color.black
                        LinearGradient(colors: [.black, .clear], startPoint: .leading, endPoint: .trailing).frame(width: 12)
                    }
                }
            Button { if t == nil { model.playLast() } else { model.toggle() } } label: {
                Image(systemName: playing ? "pause.fill" : "play.fill")
                    .type(.body).imageScale(.large)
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
                    .type(.body).imageScale(.large)
                    .frame(width: 44, height: 44)
                    .contentShape(Rectangle())
            }
            .buttonStyle(PressableStyle(scale: 0.8))
            .foregroundStyle(t == nil ? .tertiary : .primary)
            .disabled(t == nil)
            .accessibilityLabel("Next")
            .accessibilityIdentifier("mini.next")
        }
        // The cover stands clear of the capsule's curve, as far in as the last symbol is.
        .padding(.leading, 4)
        .padding(.trailing, 8)
        .frame(minHeight: 56)
        .contentShape(Rectangle())
    }

    private func song(_ t: Track?) -> some View {
        HStack(spacing: 12) {
            art(t)
            VStack(alignment: .leading, spacing: 0) {
                MarqueeText(text: t?.title ?? "Not Playing")
                    .type(.label)
                if let a = t?.artist {
                    Text(a).type(.note).foregroundStyle(.primary.opacity(0.65)).lineLimit(1)
                }
            }
            .dynamicTypeSize(...DynamicTypeSize.xLarge)
            Spacer(minLength: 0)
        }
        // Clear of the fade at both ends.
        .padding(.horizontal, 12)
    }

    @ViewBuilder
    private func art(_ t: Track?) -> some View {
        if let t {
            ArtworkView(url: t.art, size: 32)
        } else {
            RoundedRectangle(cornerRadius: Metrics.radius(for: 32), style: .continuous) // aza: a cover's corner, by its size
                .fill(.quaternary)
                .frame(width: 32, height: 32)
                .overlay {
                    Image(systemName: "music.note")
                        .type(.note)
                        .foregroundStyle(.secondary)
                }
        }
    }
}
