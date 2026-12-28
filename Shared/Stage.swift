import AVKit
import AzaUI
import QuartzCore
import SwiftUI
import os

/// The interface is C (`ui/`). This makes the view it draws in, and does what only an app can: sheets, folders, sign-ins, covers from the web.
@MainActor
final class Stage {
    static let shared = Stage()
    private nonisolated static let device = MTLCreateSystemDefaultDevice()!
    private(set) var view: AzView?
    /// The GPU, its shaders, room for covers, and the letters. Made beside the library while the system is still making a window.
    private nonisolated(unsafe) static let gpu: OpaquePointer = {
        #if os(iOS)
        let room = AzRoom(great: 2, large: 32, small: 128)
        #else
        let room = AzRoom(great: 4, large: 64, small: 128)
        #endif
        // A test has covers of its own: what it does is nothing to the ones that are looked at.
        let caches = AppModel.isTesting ? AppModel.argument("-dataFolder").map { URL(filePath: $0) } : nil
        az_pictures_open((caches ?? URL.cachesDirectory).appending(path: "network.aza.stream/covers").path, 1 << 30)
        let font = NSData(contentsOf: Bundle.main.url(forResource: "SF", withExtension: "ttf")!)!
        _ = Unmanaged.passRetained(font)   // read for as long as the app runs
        az_init(font.bytes, font.length)
        az_system_letters()
        let gpu = az_gpu(device, Bundle.main.resourcePath!, room)
        az_gpu_ready(gpu, .bgra8Unorm)
        az_tell("gpu")
        return gpu!
    }()
    nonisolated static func warm() { DispatchQueue.global(qos: .userInteractive).async { _ = gpu } }
    private let host = Black()
    private nonisolated(unsafe) static var covers = ""
    private nonisolated(unsafe) static var mine: CGImage?

    /// What the window shows: black until the library is open, which is before anyone sees it.
    var surface: PlatformView { host }

    // MARK: The library

    func opened(_ core: OpaquePointer) {
        az_tell("library open")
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
        if view == nil, let v = AzView(app: app, gpu: Self.gpu, device: Self.device) {
            view = v
            #if os(macOS)
            v.zoom = zoom
            v.dropped = { folders in
                let paths = (folders ?? []).map(\.path)
                MainActor.assumeIsolated { AppModel.shared.addMusicFolders(paths) }
                return true
            }
            #endif
            host.fill(with: v)
            #if os(macOS)
            fit()
            #endif
        }
        ui_volume(Float(AppModel.shared.volume))
        Self.ahead(after: 4)
        Self.ahead(after: 64)   // and what the services brought since
        follow()
        az_wake()
        #if DEBUG
        if AppModel.isTesting, let script = AppModel.argument("-drive") { Task { await StageDrive.run(script, app, Self.gpu, Self.device) } }
        #if os(iOS)
        if AppModel.isTesting, AppModel.argument("-check") != nil { Task { await Checks.run() } }
        #endif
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

    /// Where a cover is, the sharpest first. Spotify keeps an album's at 2000, 640 and 300 pixels under one name, a playlist's
    /// own at 640 and 300; SoundCloud makes any size.
    private nonisolated static func places(_ art: String, large: Bool) -> [String] {
        if art == "me" { return address.map { [$0] } ?? [] }
        guard art.hasPrefix("http") else { return [covers + "/" + art] }
        let album = "ab67616d0000"
        if let at = art.range(of: album), art.distance(from: at.upperBound, to: art.endIndex) == 28, !art.contains("mosaic") {
            let name = art[art.index(at.upperBound, offsetBy: 4)...], one = { (size: String) in "https://i.scdn.co/image/\(album)\(size)\(name)" }
            return large ? [one("82c1"), one("b273"), art] : [one("b273"), art]
        }
        if art.contains("ab67706c0000da84") { return ["https://i.scdn.co/image/ab67706c0000bebb" + art.suffix(24), art] }
        if art.contains("sndcdn.com"), let size = art.range(of: #"-(large|t\d+x\d+)\.(jpg|png)$"#, options: .regularExpression) {
            let end = art[size].suffix(4)
            return [art.replacingCharacters(in: size, with: (large ? "-t1080x1080" : "-t500x500") + end), art]
        }
        return [art]
    }

    /// Four albums' covers in one are only as sharp as one small picture; made of the four themselves they are as sharp as any.
    private nonisolated static func four(_ art: String) -> [String]? {
        guard let names = art.range(of: #"mosaic\.scdn\.co/\d+/([0-9a-f]{160})$"#, options: .regularExpression) else { return nil }
        let all = Array(art[names].suffix(160))
        return (0..<4).map { "https://i.scdn.co/image/" + String(all[$0 * 40..<($0 + 1) * 40]) }
    }

    private nonisolated static func picture(_ art: String, _ layer: Int32) -> Bool {
        let great = layer >= Int32(AZ_FULL), small = !great && layer >= Int32(AZ_SMALL)
        let side = great ? AZ_GREAT : small ? AZ_THUMB : AZ_COVER
        let kept = az_picture_kept(art, Int32(side))
        let show = { @Sendable (image: CGImage?, best: Bool) in
            guard let image else { return done(art, layer, nil) }
            az_gpu_picture(gpu, layer, image, best ? kept : nil) { @Sendable color in done(art, layer, color) }
        }
        if art == "me", let mine {
            DispatchQueue.global(qos: .userInitiated).async { show(mine, false) }
            return true
        }
        // One that was here before is copied to the GPU as it is.
        if az_gpu_kept(gpu, layer, kept, { @Sendable color in done(art, layer, color) }) { return true }
        DispatchQueue.global(qos: .userInitiated).async { make(art, great: great, small: small, side: Int32(side), show) }
        return false
    }

    private nonisolated static func make(_ art: String, great: Bool, small: Bool, side: Int32, _ show: @escaping @Sendable (CGImage?, Bool) -> Void) {
        // What no one photographed is printed here; a real label comes with the app.
        if let made = az_printed(art, side) { return show(made, true) }
        if art.hasPrefix("press:") {
            let file = Bundle.main.url(forResource: String(art.dropFirst(6)), withExtension: "webp", subdirectory: "Pressings")
            return az_picture_get([file?.path ?? ""], side) { @Sendable in show($0, $1) }
        }
        let whole = { @Sendable in az_picture_get(places(art, large: !small), side) { @Sendable in show($0, $1 && art != "me") } }
        guard !small, let four = four(art) else { return whole() }
        let parts = Parts(), all = DispatchGroup()
        for (i, one) in four.enumerated() {
            all.enter()
            az_picture_get(places(one, large: true), side / 2) { @Sendable image, best in
                parts.put(i, image, best)
                all.leave()
            }
        }
        all.notify(queue: .global(qos: .userInitiated)) {
            if let one = parts.together(Int(side)) { show(one, parts.best) } else { whole() }
        }
    }

    /// The network or the battery is to be spared, or nobody is looking: then covers are only fetched as they are seen.
    private nonisolated static let spares = OSAllocatedUnfairLock(initialState: false)
    nonisolated static func spare(_ on: Bool) { spares.withLock { $0 = on } }
    /// Every cover of the library, made ready while nothing else is to be done: so that none is waited for the first time it comes into sight.
    private nonisolated static func ahead(after seconds: Double) {
        DispatchQueue.global(qos: .utility).asyncAfter(deadline: .now() + seconds) {
            // The first of them only: more would be most of what the disk may keep, and push out what is looked at.
            var art = [CChar](repeating: 0, count: 512), i: Int32 = 0
            while i < 128, !spares.withLock({ $0 }) {
                az_lock()
                let more = ui_cover_at(i, &art)
                az_unlock()
                guard more else { break }
                i += 1
                let name = String(cString: art)
                guard !name.isEmpty, let kept = az_picture_kept(name, Int32(AZ_COVER)), !FileManager.default.fileExists(atPath: kept) else { continue }
                let done = DispatchSemaphore(value: 0)
                make(name, great: false, small: false, side: Int32(AZ_COVER)) { image, best in
                    if best, let image { az_cover_keep(image, Int32(AZ_COVER), kept) }
                    done.signal()
                }
                done.wait()
            }
            az_tell("\(i) covers ready")
        }
    }

    private nonisolated final class Parts: @unchecked Sendable {
        private var images = [CGImage?](repeating: nil, count: 4)
        private var all = true
        private let lock = NSLock()
        var best: Bool { lock.withLock { all } }
        func put(_ i: Int, _ image: CGImage?, _ best: Bool) { lock.withLock { images[i] = image; all = all && best } }
        func together(_ side: Int) -> CGImage? {
            let all = lock.withLock { images.compactMap { $0 } }
            guard all.count == 4, let c = CGContext(data: nil, width: side, height: side, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return nil }
            c.interpolationQuality = .high
            let half = side / 2
            for (i, image) in all.enumerated() { c.draw(image, in: CGRect(x: i % 2 * half, y: (1 - i / 2) * half, width: half, height: half)) }
            return c.makeImage()
        }
    }

    private nonisolated static func done(_ art: String, _ layer: Int32, _ color: AzColor?) {
        az_lock()
        art.withCString { a in
            if var c = color { ui_pictured(layer, a, &c) } else { ui_pictured(layer, a, nil) }
        }
        az_unlock()
        az_wake()
        az_tell("picture \(layer)")
    }

    // MARK: What only an app can do

    private func do_(_ wish: UiWish, _ text: String) {
        let model = AppModel.shared
        switch wish {
        case UI_SIGN_IN: Task { await Account.shared.signIn(label: nil) { await Self.open($0) } }
        case UI_SIGN_OUT: Account.shared.signOut()
        case UI_SOUNDCLOUD: model.soundCloudAsks = true
        case UI_OPEN_URL: if let url = URL(string: text) { Task { _ = await Self.open(url) } }
        case UI_FELT: (text == "grab" ? Haptic.grab : text == "done" ? .done : text == "no" ? .no : .tick).play()
        case UI_VOLUME: model.volume = Double(text) ?? model.volume
        case UI_ROUTE: route(text.split(separator: " ").compactMap { Double($0) })
        case UI_HELD: model.audio.inHand = !text.isEmpty
        case UI_COPY: Clipboard.string = text
        case UI_PASTE, UI_LINK:
            // Only looked at when it is asked for, or when it may well be the link that is wanted.
            let now = Clipboard.string ?? ""
            tell { now.withCString { ui_pasted($0) } }
        #if os(iOS)
        case UI_SHARE:
            guard let url = URL(string: text), let view, var top = view.window?.rootViewController else { break }
            while let next = top.presentedViewController { top = next }
            let sheet = UIActivityViewController(activityItems: [url], applicationActivities: nil)
            sheet.popoverPresentationController?.sourceView = view
            top.present(sheet, animated: true)
        #endif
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

    // MARK: Where sound goes

    private var picker: Picker?
    /// The system's list of speakers opens from its own button. That lies unseen where ours was drawn, and takes no touches itself.
    private final class Picker: AVRoutePickerView {
        #if os(iOS)
        override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? { nil }
        #else
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        #endif
    }

    private func route(_ r: [Double]) {
        guard r.count == 4, let view else { return }
        let p = picker ?? Picker()
        if picker == nil {
            picker = p
            view.addSubview(p)
        }
        #if os(iOS)
        let k = view.zoom
        p.frame = CGRect(x: r[0] * k, y: r[1] * k, width: r[2] * k, height: r[3] * k)
        (p.tintColor, p.activeTintColor) = (.clear, .clear)
        p.layoutIfNeeded()
        func press(_ v: UIView) -> Bool {
            if let button = v as? UIControl, !button.allTargets.isEmpty { button.sendActions(for: .touchUpInside); return true }
            return v.subviews.contains(where: press)
        }
        if !press(p) { _ = p.accessibilityActivate() }
        #else
        let k = view.zoom
        p.frame = CGRect(x: r[0] * k, y: r[1] * k, width: r[2] * k, height: r[3] * k)
        p.isRoutePickerButtonBordered = false
        for state in [AVRoutePickerView.ButtonState.normal, .normalHighlighted, .active, .activeHighlighted] { p.setRoutePickerButtonColor(.clear, for: state) }
        _ = p.accessibilityPerformPress()
        #endif
    }

    #if os(macOS)
    // MARK: Zoom, as in a browser

    private static let steps = [0.8, 0.9, 1.0, 1.1, 1.2, 1.35, 1.5]
    private var zoom = AppModel.isTesting ? 1 : UserDefaults.standard.object(forKey: "zoom") as? Double ?? 1
    /// 1 larger, -1 smaller, 0 as it was made.
    func zoom(_ by: Int) {
        let i = Self.steps.firstIndex { $0 >= zoom - 0.001 } ?? 2
        zoom = by == 0 ? 1 : Self.steps[min(max(i + by, 0), Self.steps.count - 1)]
        if !AppModel.isTesting { UserDefaults.standard.set(zoom, forKey: "zoom") }
        view?.zoom = zoom
        fit()
    }
    /// Zoomed in there is less room, and the smallest window is larger.
    func fit() {
        guard let window = view?.window else { return }
        let room = window.screen.map { window.contentRect(forFrameRect: $0.visibleFrame).size } ?? CGSize(width: 1280, height: 800)
        let least = CGSize(width: min(900 * max(zoom, 1), room.width), height: min(600 * max(zoom, 1), room.height)), now = window.contentLayoutRect.size
        window.contentMinSize = least
        let size = window.contentView?.frame.size ?? now
        if size.width < least.width || size.height < least.height { window.setContentSize(CGSize(width: max(size.width, least.width), height: max(size.height, least.height))) }
        // It grows to the right and down: back onto the screen with it.
        guard let seen = window.screen?.visibleFrame, !window.styleMask.contains(.fullScreen) else { return }
        var frame = window.frame
        frame.origin.x = max(min(frame.minX, seen.maxX - frame.width), seen.minX)
        frame.origin.y = min(max(frame.minY, seen.minY), seen.maxY - frame.height)
        if size.width < least.width || size.height < least.height, frame.origin != window.frame.origin { window.setFrame(frame, display: true) }
    }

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

/// The system's clipboard, as text.
enum Clipboard {
    #if os(macOS)
    static var string: String? {
        get { NSPasteboard.general.string(forType: .string) }
        set {
            NSPasteboard.general.clearContents()
            NSPasteboard.general.setString(newValue ?? "", forType: .string)
        }
    }
    #else
    static var string: String? {
        get { UIPasteboard.general.hasStrings ? UIPasteboard.general.string : nil }
        set { UIPasteboard.general.string = newValue }
    }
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
