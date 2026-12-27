import QuartzCore
import SwiftUI

/// The whole app on screen: one Metal layer, drawn by the engine, and touches passed on as they come. Draws only while something moves.
#if os(iOS)
typealias PlatformView = UIView
struct StageScreen: UIViewRepresentable {
    func makeUIView(context: Context) -> StageView { StageView() }
    func updateUIView(_ view: StageView, context: Context) {}
}
#else
typealias PlatformView = NSView
struct StageScreen: NSViewRepresentable {
    func makeNSView(context: Context) -> StageView { StageView() }
    func updateNSView(_ view: StageView, context: Context) {}
}
#endif

final class StageView: PlatformView {
    private let metal = CAMetalLayer(), stage = Stage.shared
    private var link: CADisplayLink?, last: CFTimeInterval = 0
    private lazy var queue = stage.device.makeCommandQueue()!
    #if os(iOS)
    private let field = UITextField()
    #else
    private let field = NSTextField()
    #endif

    init() {
        super.init(frame: .zero)
        stage.start()
        metal.device = stage.device
        metal.pixelFormat = .bgra8Unorm
        metal.isOpaque = true
        #if os(iOS)
        layer.addSublayer(metal)
        isMultipleTouchEnabled = true
        field.autocorrectionType = .no
        field.autocapitalizationType = .none
        field.keyboardAppearance = .dark
        field.returnKeyType = .done
        field.addTarget(self, action: #selector(typed), for: .editingChanged)
        field.addTarget(self, action: #selector(returned), for: .editingDidEndOnExit)
        addSubview(field)
        let pinch = UIPinchGestureRecognizer(target: self, action: #selector(pinched))
        pinch.delaysTouchesEnded = false
        addGestureRecognizer(pinch)
        NotificationCenter.default.addObserver(self, selector: #selector(back), name: UIApplication.willEnterForegroundNotification, object: nil)
        #else
        wantsLayer = true
        layer = metal
        field.alphaValue = 0
        field.delegate = self
        addSubview(field)
        #endif
        stage.wake = { [weak self] in self?.wake() }
    }

    required init?(coder: NSCoder) { fatalError() }

    private func wake() {
        guard let link, link.isPaused else { return }
        last = CACurrentMediaTime()
        link.isPaused = false
    }

    @objc private func back() { wake() }

    private func start() {
        guard link == nil else { return }
        #if os(iOS)
        let l = CADisplayLink(target: self, selector: #selector(tick))
        #else
        let l = displayLink(target: self, selector: #selector(tick))
        #endif
        l.preferredFrameRateRange = CAFrameRateRange(minimum: 80, maximum: 120, preferred: 120)
        l.add(to: .main, forMode: .common)
        link = l
    }

    @objc private func tick(_ l: CADisplayLink) {
        let size = metal.drawableSize, now = CACurrentMediaTime()
        guard size.width > 1, let gpu = stage.gpu else { return }
        let moving = st_step(Float(min(now - last, 1.0 / 32)), now)
        last = now
        guard let drawable = metal.nextDrawable(), let buffer = queue.makeCommandBuffer() else { return }
        let w = Float(bounds.width), h = Float(bounds.height), k = Float(size.width) / w
        #if os(iOS)
        let s = safeAreaInsets, safe = AzRect(x: 0, y: Float(s.top), w: w, h: h - Float(s.top + s.bottom)), wide = false
        #else
        let safe = AzRect(x: 0, y: 0, w: w, h: h), wide = true
        #endif
        az_begin(w, h, k, now)
        st_draw(w, h, k, now, wide, safe)
        az_gpu_draw(gpu, buffer, az_end(), drawable.texture)
        buffer.present(drawable)
        buffer.commit()
        l.isPaused = !moving
        keyboard()
    }

    private func touch(_ phase: Int32, _ p: CGPoint, _ t: TimeInterval) {
        st_touch(phase, Float(p.x), Float(p.y), t)
        wake()
        if phase >= 2 { keyboard() }
    }

    #if os(iOS)
    override func didMoveToWindow() { super.didMoveToWindow(); if window != nil { start(); wake() } }

    override func layoutSubviews() {
        super.layoutSubviews()
        let k = window?.screen.nativeScale ?? 3
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        metal.frame = bounds
        metal.contentsScale = k
        metal.drawableSize = CGSize(width: bounds.width * k, height: bounds.height * k)
        CATransaction.commit()
        wake()
    }

    override func safeAreaInsetsDidChange() { super.safeAreaInsetsDidChange(); wake() }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent?) { if event?.allTouches?.count == 1, let t = touches.first { touch(0, t.location(in: self), t.timestamp) } }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent?) { if event?.allTouches?.count == 1, let t = touches.first { touch(1, t.location(in: self), t.timestamp) } }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent?) { if let t = touches.first { touch(2, t.location(in: self), t.timestamp) } }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent?) { if let t = touches.first { touch(3, t.location(in: self), t.timestamp) } }

    private var pinchedAt = CGPoint.zero
    @objc private func pinched(_ p: UIPinchGestureRecognizer) {
        if p.numberOfTouches >= 2 { pinchedAt = p.location(in: self) } else if p.state == .changed { return }
        st_pinch(p.state == .began ? 0 : p.state == .changed ? 1 : 2, Float(p.scale), Float(pinchedAt.x), Float(pinchedAt.y))
        wake()
    }

    @objc private func typed() { az_text_changed(field.text ?? ""); wake() }
    @objc private func returned() { az_text_done(); wake() }

    /// The keyboard is up while something is typed in, and has the same in it.
    private func keyboard() {
        guard az_typing() else { if field.isFirstResponder { field.resignFirstResponder() }; return }
        let text = String(cString: az_typed())
        if field.text != text, field.markedTextRange == nil { field.text = text }
        if field.isSecureTextEntry != az_typing_secret() { field.isSecureTextEntry = az_typing_secret() }
        if !field.isFirstResponder { field.becomeFirstResponder() }
    }

    // MARK: VoiceOver: what can be touched, as the engine last drew it

    private var spots: [Spot] = [], spotted = ""
    override var isAccessibilityElement: Bool { get { false } set {} }
    /// The same ones for as long as the screen says the same: a reader holds on to them.
    override var accessibilityElements: [Any]? {
        get {
            var n: Int32 = 0
            guard let hots = az_hots(&n) else { return [] }
            let all = (0..<Int(n)).compactMap { i -> (String, CGRect)? in
                let h = hots[i]
                guard let label = h.label, label.pointee != 0 else { return nil }
                let r = CGRect(x: Double(h.r.x), y: Double(h.r.y), width: Double(h.r.w), height: Double(h.r.h)).intersection(bounds)
                return r.isEmpty ? nil : (String(cString: label), r)
            }
            let now = all.map { "\($0.0)\($0.1)" }.joined()
            if now != spotted {
                spotted = now
                spots = all.map { label, r in
                    let e = Spot(accessibilityContainer: self)
                    (e.accessibilityLabel, e.accessibilityFrameInContainerSpace, e.accessibilityTraits) = (label, r, .button)
                    e.press = { [weak self] in let t = CACurrentMediaTime(); self?.touch(0, CGPoint(x: r.midX, y: r.midY), t); self?.touch(2, CGPoint(x: r.midX, y: r.midY), t + 0.05) }
                    return e
                }
            }
            return spots
        }
        set {}
    }

    private final class Spot: UIAccessibilityElement {
        var press: () -> Void = {}
        override func accessibilityActivate() -> Bool { press(); return true }
    }
    #else
    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }
    override var mouseDownCanMoveWindow: Bool { false }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard let window else { return }
        start()
        window.makeFirstResponder(self)
        window.acceptsMouseMovedEvents = true
        window.backgroundColor = .black
        // A test draws into files: its window is never seen.
        if AppModel.isTesting { (window.alphaValue, window.ignoresMouseEvents) = (0, true) }
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self))
        wake()
    }

    override func layout() { super.layout(); resize() }
    override func viewDidChangeBackingProperties() { super.viewDidChangeBackingProperties(); resize() }
    private func resize() {
        let k = window?.backingScaleFactor ?? 2
        metal.contentsScale = k
        metal.drawableSize = CGSize(width: bounds.width * k, height: bounds.height * k)
        wake()
    }

    private func at(_ e: NSEvent) -> CGPoint { convert(e.locationInWindow, from: nil) }
    override func mouseDown(with e: NSEvent) {
        let p = at(e)
        // The strip along the top moves the window, where nothing else is.
        if p.y < 52, az_hot_at(Float(p.x), Float(p.y)).map({ $0.pointee.label == nil }) ?? true { return e.clickCount == 2 ? window!.performZoom(nil) : window!.performDrag(with: e) }
        touch(0, p, e.timestamp)
    }
    override func mouseDragged(with e: NSEvent) { touch(1, at(e), e.timestamp) }
    override func mouseUp(with e: NSEvent) { touch(2, at(e), e.timestamp) }
    override func rightMouseDown(with e: NSEvent) { let p = at(e); st_secondary(Float(p.x), Float(p.y)); wake() }
    override func mouseMoved(with e: NSEvent) { let p = at(e); st_pointer(Float(p.x), Float(p.y)); wake() }
    override func mouseExited(with e: NSEvent) { st_pointer(-1, -1); wake() }
    override func scrollWheel(with e: NSEvent) {
        let p = at(e), k: Double = e.hasPreciseScrollingDeltas ? 1 : 16
        st_wheel(Float(-e.scrollingDeltaX * k), Float(-e.scrollingDeltaY * k), Float(p.x), Float(p.y))
        wake()
    }

    override func keyDown(with e: NSEvent) {
        let key: Int32? = switch e.keyCode { case 123: 108; case 124: 114; case 125: 100; case 126: 117; case 36: 10; case 53: 27; default: nil }
        if let key, e.modifierFlags.isDisjoint(with: [.command, .option, .control]), st_key(key) { wake(); keyboard(); return }
        super.keyDown(with: e)
    }

    private func keyboard() {
        let editing = field.currentEditor() != nil
        guard az_typing() else { if editing { window?.makeFirstResponder(self) }; return }
        let text = String(cString: az_typed())
        if !editing { field.stringValue = text; window?.makeFirstResponder(field); field.currentEditor()?.selectedRange = NSRange(location: text.utf16.count, length: 0) }
        else if field.stringValue != text { field.stringValue = text }
    }
    #endif
}

#if os(macOS)
extension StageView: NSTextFieldDelegate {
    func controlTextDidChange(_ n: Notification) { az_text_changed(field.stringValue); wake() }
    func control(_ control: NSControl, textView: NSTextView, doCommandBy what: Selector) -> Bool {
        switch what {
        case #selector(NSResponder.insertNewline): az_text_done()
        case #selector(NSResponder.cancelOperation): _ = st_key(27)
        default: return false
        }
        wake()
        keyboard()
        return true
    }
}
#endif
