import AzaUI
import QuartzCore
import SwiftUI

/// The interface is C (`ui/`). This makes the view it draws in, and does what only an app can: sheets, folders, sign-ins, covers from the web.
@MainActor
final class Stage {
    static let shared = Stage()
    let device = MTLCreateSystemDefaultDevice()!
    private(set) var view: AzView?
    /// Set once, before anything draws.
    private nonisolated(unsafe) static var gpu: OpaquePointer!
    private let host = Black()
    private nonisolated(unsafe) static var covers = ""
    private nonisolated(unsafe) static var mine: CGImage?

    /// What the window shows: black until the library is open, which is before anyone sees it.
    var surface: PlatformView { host }

    // MARK: The library

    private var started = false
    func opened(_ core: OpaquePointer) {
        if !started {
            started = true
            Self.gpu = az_gpu(device, Bundle.main.resourcePath!, 16, 128)
            let font = NSData(contentsOf: Bundle.main.url(forResource: "SF", withExtension: "ttf")!)!
            _ = Unmanaged.passRetained(font)   // read for as long as the app runs
            az_init(font.bytes, font.length)
            az_system_letters()
            az_pictures_open(URL.cachesDirectory.appending(path: "network.aza.stream/covers").path, 1 << 30)
        }
        if let folders = stream_folders(core) {
            Self.covers = String(cString: folders.pointee.covers)
            stream_release(folders)
        }
        #if os(iOS)
        let wide = false
        #else
        let wide = true
        #endif
        let app = ui_open(core, UiHost(wish: { @Sendable wish, text in
            let text = text.map { String(cString: $0) }
            Task { @MainActor in Stage.shared.do_(wish, text ?? "") }
        }, picture: { @Sendable art, layer in Stage.picture(String(cString: art!), layer) }), wide)
        if view == nil, let v = AzView(app: app, gpu: Self.gpu, device: device) {
            view = v
            host.fill(with: v)
        }
        follow()
        az_wake()
        #if DEBUG
        if AppModel.isTesting, let script = AppModel.argument("-drive") { Task { await StageDrive.run(script, app, Self.gpu, device) } }
        #endif
    }

    func closing() {
        az_lock()
        ui_close()
        az_unlock()
    }

    /// With the lock, and a frame after it.
    func tell(_ what: () -> Void) {
        guard view != nil else { return }
        az_lock()
        what()
        az_unlock()
        az_wake()
    }
    func say(_ text: String) { tell { ui_say(text) } }
    func search(_ text: String = "") {
        tell { text.withCString { ui_search($0) } }
        view?.keyboard()
    }
    func show(_ item: UnsafePointer<StreamItem>) { tell { ui_show(item) } }

    // MARK: You

    private var version: Int32 = 0
    private func follow() {
        withObservationTracking { sendMe() } onChange: { Task { @MainActor in self.follow() } }
    }
    private func sendMe() {
        let a = Account.shared, p = a.profile
        if Self.mine !== a.picture { version += 1 }
        Self.mine = a.picture
        let name = p?.name ?? "", handle = p?.handle ?? "", id = p?.shortID ?? ""
        let asking = if case .asking = a.state { true } else { false }
        tell {
            name.withCString { n in handle.withCString { h in id.withCString { i in
                ui_me(UiMe(name: n, handle: h, id: i, signed_in: p != nil, asking: asking, picture: a.picture != nil || p?.picture != nil, picture_version: version))
            } } }
        }
        Self.address = p?.picture?.absoluteString
    }
    private nonisolated(unsafe) static var address: String?

    // MARK: Covers

    /// Spotify keeps a cover at 2000, 640, 300 and 64 pixels under one name; only the largest isn't always there.
    private nonisolated static func places(_ art: String, large: Bool) -> [String] {
        if art == "me" { return address.map { [$0] } ?? [] }
        guard art.hasPrefix("http") else { return [covers + "/" + art] }
        guard large, art.contains("ab67616d0000b273") else { return [art] }
        return [art.replacingOccurrences(of: "ab67616d0000b273", with: "ab67616d000082c1"), art]
    }

    private nonisolated static func picture(_ art: String, _ layer: Int32) {
        let large = layer < AZ_SMALL
        let show = { @Sendable (image: CGImage?) in
            guard let image else { return done(art, layer, nil) }
            az_gpu_picture(gpu, layer, image) { @Sendable color in done(art, layer, color) }
        }
        if art == "me", let mine { return DispatchQueue.global(qos: .userInitiated).async { show(mine) } }
        az_picture_get(places(art, large: large), Int32(large ? AZ_COVER : AZ_THUMB)) { @Sendable in show($0) }
    }

    private nonisolated static func done(_ art: String, _ layer: Int32, _ color: AzColor?) {
        az_lock()
        art.withCString { a in
            if var c = color { ui_pictured(layer, a, &c) } else { ui_pictured(layer, a, nil) }
        }
        az_unlock()
        az_wake()
    }

    // MARK: What only an app can do

    private func do_(_ wish: UiWish, _ text: String) {
        let model = AppModel.shared
        switch wish {
        case UI_SIGN_IN: Task { await Account.shared.signIn(label: nil) { await Self.open($0) } }
        case UI_SIGN_OUT: Account.shared.signOut()
        case UI_SOUNDCLOUD: model.soundCloudAsks = true
        case UI_OPEN_URL: if let url = URL(string: text) { Task { _ = await Self.open(url) } }
        case UI_FELT: Haptic.tick.play()
        #if os(macOS)
        case UI_SHOW_FILE:
            let url = URL(filePath: text)
            if !FileManager.default.fileExists(atPath: text) { try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true) }
            NSWorkspace.shared.activateFileViewerSelecting([url])
        case UI_PICK_MUSIC: pick(several: true) { model.addMusicFolders($0) }
        case UI_PICK_DOWNLOADS: pick(several: false) { model.moveDownloads(to: $0[0]) }
        #endif
        default: break
        }
    }

    #if os(macOS)
    private func pick(several: Bool, _ then: @escaping ([String]) -> Void) {
        let panel = NSOpenPanel()
        (panel.canChooseDirectories, panel.canChooseFiles, panel.allowsMultipleSelection, panel.canCreateDirectories) = (true, false, several, !several)
        panel.begin { if $0 == .OK, !panel.urls.isEmpty { then(panel.urls.map(\.path)) } }
    }
    private static func open(_ url: URL) async -> Bool { NSWorkspace.shared.open(url) }
    #else
    private static func open(_ url: URL) async -> Bool { await UIApplication.shared.open(url) }
    #endif
}

#if os(iOS)
typealias PlatformView = UIView
struct StageScreen: UIViewRepresentable {
    func makeUIView(context: Context) -> UIView { Stage.shared.surface }
    func updateUIView(_ view: UIView, context: Context) {}
}
private final class Black: UIView {
    init() {
        super.init(frame: .zero)
        backgroundColor = .black
    }
    required init?(coder: NSCoder) { nil }
}
#else
typealias PlatformView = NSView
struct StageScreen: NSViewRepresentable {
    func makeNSView(context: Context) -> NSView { Stage.shared.surface }
    func updateNSView(_ view: NSView, context: Context) {}
}
private final class Black: NSView {
    init() {
        super.init(frame: .zero)
        wantsLayer = true
        layer?.backgroundColor = .black
    }
    required init?(coder: NSCoder) { nil }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        // A test's window is never seen, and takes no clicks.
        if AppModel.isTesting, let window { (window.alphaValue, window.ignoresMouseEvents) = (0, true) }
    }
}
#endif

private extension PlatformView {
    func fill(with view: PlatformView) {
        view.frame = bounds
        #if os(iOS)
        view.autoresizingMask = [.flexibleWidth, .flexibleHeight]
        #else
        view.autoresizingMask = [.width, .height]
        #endif
        addSubview(view)
    }
}
