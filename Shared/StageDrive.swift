#if DEBUG
#if os(macOS)
import AppKit
#endif
import ImageIO
import QuartzCore
import UniformTypeIdentifiers

/// Drives the interface under test, on the real core, without a window anyone sees or a mouse anyone holds:
/// `-uiTesting YES -drive "wait 2; link network-aza-stream://open?id=…; shot /tmp/a.png; key r; tap 400 300; type kanye; name Play; pace"`.
@MainActor
enum StageDrive {
    static func run(_ script: String, _ app: AzApp, _ gpu: OpaquePointer, _ device: any MTLDevice) async {
        for step in script.split(separator: ";").map({ $0.split(separator: " ").map(String.init) }) where !step.isEmpty {
            let n = step.dropFirst().compactMap(Float.init), now = CACurrentMediaTime()
            switch step[0] {
            case "wait": try? await Task.sleep(for: .seconds(Double(step[1]) ?? 1))
            case "tap": tap(app, n[0], n[1], now)
            case "drag":                                      // from x y, by dx dy
                for i in 0...16 {
                    let t = Float(i) / 16
                    Stage.shared.tell { app.touch(i == 0 ? AZ_TOUCH : i == 16 && n.count < 5 ? AZ_UP : AZ_MOVE, n[0] + n[2] * t, n[1] + n[3] * t, CACurrentMediaTime()) }
                    try? await Task.sleep(for: .milliseconds(8))
                }
            case "key": Stage.shared.tell { _ = app.key(Int32(["esc": 27, "return": 10, "up": 117, "down": 100, "left": 108, "right": 114][step[1]] ?? Int(step[1].utf8.first!)), false) }
            case "type": step.dropFirst().joined(separator: " ").withCString { t in Stage.shared.tell { az_text_changed(t) } }
            case "wheel": Stage.shared.tell { app.wheel(AZ_FINGERS, n[0], n[1], n[2], n[3]) }
            #if os(macOS)
            case "close": Stage.shared.view?.perform(Selector(("away")))
            case "open": Stage.shared.view?.perform(Selector(("back")))
            #endif
            case "player": Stage.shared.tell { ui_player(Int32(n[0])) }
            case "settings": step.dropFirst().joined(separator: " ").withCString { p in Stage.shared.tell { ui_settings(p) } }
            case "name": touch(named: step.dropFirst().joined(separator: " "), app, now)
            case "pace":
                let p = az_pace()
                print("pace: \(p.frames) frames, \(p.late) late, cpu \(p.cpu_ms) worst \(p.cpu_worst_ms), gpu \(p.gpu_ms) worst \(p.gpu_worst_ms) ms")
            case "names":
                az_lock()
                var n: Int32 = 0
                let all = az_hots(&n)
                for i in 0..<Int(n) { if let h = all?[i], let l = h.label { print("name: \(String(cString: l)) at \(Int(h.r.x)) \(Int(h.r.y)) \(Int(h.r.w)) x \(Int(h.r.h))") } }
                az_unlock()
            case "shot": shot(step[1], app, gpu, device)
            case "link": if let url = URL(string: step[1]) { await AppModel.shared.perform(url); print("link: done, said \(AppModel.shared.lastSaid)") }
            case "quit": exit(0)
            case "select": Stage.shared.tell { az_text_selected(Int32(n[0]), Int32(n[1])) }
            #if os(macOS)
            case "leave": RunLoop.main.perform { MainActor.assumeIsolated { NSApp.terminate(nil) } }   // as ⌘Q does
            case "leavehere": NSApp.terminate(nil)             // from the main queue
            #endif
            default: print("drive: no \(step[0])")
            }
            await Task.yield()
        }
    }

    private static func tap(_ app: AzApp, _ x: Float, _ y: Float, _ now: Double) {
        Stage.shared.tell {
            app.touch(AZ_TOUCH, x, y, now)
            app.touch(AZ_UP, x, y, now + 0.05)
        }
    }

    private static func touch(named name: String, _ app: AzApp, _ now: Double) {
        az_lock()
        var n: Int32 = 0
        let all = az_hots(&n)
        let found = (0..<Int(n)).reversed().compactMap { i in all.flatMap { a in a[i].label.map { String(cString: $0) } == name ? a[i].r : nil } }.first
        az_unlock()
        guard let r = found else { return print("drive: nothing here is called \(name)") }
        tap(app, r.x + r.w / 2, r.y + r.h / 2, now)
    }

    private static func shot(_ path: String, _ app: AzApp, _ gpu: OpaquePointer, _ device: any MTLDevice) {
        guard let size = Stage.shared.view?.bounds.size, size.width > 1 else { return print("drive: no size yet") }
        #if os(iOS)
        let k: CGFloat = 3, s = Stage.shared.view!.safeAreaInsets
        let safe = AzRect(x: 0, y: Float(s.top), w: Float(size.width), h: Float(size.height - s.top - s.bottom))
        #else
        let k: CGFloat = 2, safe = AzRect(x: 0, y: 0, w: Float(size.width), h: Float(size.height))
        #endif
        let w = Int(size.width * k), h = Int(size.height * k), d = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .bgra8Unorm, width: w, height: h, mipmapped: false)
        d.usage = [.renderTarget, .shaderRead]
        d.storageMode = .shared
        guard let out = device.makeTexture(descriptor: d), let buffer = device.makeCommandQueue()?.makeCommandBuffer() else { return }
        let now = CACurrentMediaTime()
        az_lock()
        az_begin(Float(size.width), Float(size.height), Float(k), now)
        app.draw(Float(size.width), Float(size.height), Float(k), now, safe)
        az_gpu_draw(gpu, buffer, az_end(), out)
        buffer.commit()
        az_unlock()
        buffer.waitUntilCompleted()
        var bytes = [UInt8](repeating: 0, count: w * h * 4)
        out.getBytes(&bytes, bytesPerRow: w * 4, from: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0)
        let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue)
        guard let image = CGImage(width: w, height: h, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: w * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: info,
                                  provider: CGDataProvider(data: Data(bytes) as CFData)!, decode: nil, shouldInterpolate: false, intent: .defaultIntent),
              let to = CGImageDestinationCreateWithURL(URL(filePath: path) as CFURL, UTType.png.identifier as CFString, 1, nil) else { return }
        CGImageDestinationAddImage(to, image, nil)
        CGImageDestinationFinalize(to)
    }
}
#endif
