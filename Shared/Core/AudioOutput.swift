import AVFoundation
import StreamBindings
#if os(macOS)
import CoreAudio
#endif

/// The device end of the audio: an AVAudioSourceNode takes what's decoded straight out of the core,
/// on the device's own thread. The engine only runs while something plays, so a paused player costs
/// nothing. Interruptions, headphones, AirPlay and the system's audio starting afresh end up here.
@MainActor
final class AudioOutput {
    private let core: StreamCore
    private let sound: Sound
    private var engine = AVAudioEngine()
    private var source: AVAudioSourceNode?
    private var stopping: Task<Void, Never>?
    private var watching: [any NSObjectProtocol] = []
    private var playing = false
    /// Whether music was playing when a call or Siri took the audio: only then does it go on.
    private var playedBefore = false

    init(core: StreamCore, muted: Bool = false) {
        self.core = core
        sound = core.sound()
        meter = LevelMeter(sound)
        self.muted = muted
        #if os(iOS)
        try? AVAudioSession.sharedInstance().setCategory(.playback, mode: .default, policy: .longFormAudio)
        #endif
        listen()
        connect()
    }

    /// Loudness of what's playing in three bands, for what moves with the music.
    let meter: LevelMeter
    /// Plays into nothing: tests and recordings are heard by nobody.
    private let muted: Bool

    #if os(macOS)
    private var noDevice: Bool { muted && AppModel.argument("-audioDevice") != "YES" }
    #endif

    var volume: Double = 1 {
        didSet { sound.setVolume(volume: Float(volume)) }
    }

    /// Runs while playing, and until the fade-out after it has been heard.
    func setPlaying(_ on: Bool) {
        guard on != playing else { return }
        playing = on
        stopping?.cancel()
        #if os(macOS)
        if noDevice { return }
        #endif
        if on { return run() }
        stopping = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(512))
            guard !Task.isCancelled, let self else { return }
            self.engine.pause()
        }
    }

    /// For good: another one takes over.
    func stop() {
        watching.forEach(NotificationCenter.default.removeObserver)
        watching = []
        stopping?.cancel()
        engine.stop()
    }

    // MARK: The engine

    private func connect() {
        #if os(macOS)
        // Heard by nobody on a Mac also means that nothing is asked of his speakers. (`-audioDevice YES`: silence, but
        // through the device, to measure what that costs.)
        if noDevice { return nowhere() }
        #endif
        let was = engine.isRunning || playing
        engine.stop()
        if let source { engine.detach(source) }
        let found = engine.outputNode.outputFormat(forBus: 0).sampleRate
        let rate = found > 0 ? found : 48_000
        let format = AVAudioFormat(standardFormatWithSampleRate: rate, channels: 2)!
        let node = Self.node(format, sound, muted: muted)
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        source = node
        meter.sampleRate = Float(rate)
        #if os(macOS)
        takeMoreAtOnce()
        #endif
        sound.setDevice(rate: UInt32(rate), latencyMs: latency)
        if was { run() }
    }

    private func run() {
        #if os(iOS)
        try? AVAudioSession.sharedInstance().setActive(true)
        #endif
        guard !engine.isRunning else { return }
        engine.prepare()
        do { try engine.start() } catch {
            // The device went away between two songs: once more on whatever is there now.
            engine.reset()
            try? engine.start()
        }
        // AirPlay takes about two seconds to the ear, a cable a few milliseconds.
        sound.setDevice(rate: UInt32(source?.outputFormat(forBus: 0).sampleRate ?? 48_000), latencyMs: latency)
    }

    private var latency: UInt32 {
        #if os(iOS)
        let s = AVAudioSession.sharedInstance()
        let seconds = s.outputLatency + s.ioBufferDuration
        #else
        let seconds = engine.outputNode.presentationLatency
        #endif
        return UInt32(clamping: Int((seconds * 1000).rounded()))
    }

    /// Made where nothing is on the main actor: the block runs on the device's thread.
    nonisolated private static func node(_ format: AVAudioFormat, _ sound: Sound, muted: Bool) -> AVAudioSourceNode {
        typealias Render = @convention(c) (UnsafeRawPointer?, UnsafeMutablePointer<Float>, UnsafeMutablePointer<Float>, UInt32) -> UInt32
        let render = unsafeBitCast(UInt(sound.render()), to: Render.self)
        let address = UInt(sound.address())
        return AVAudioSourceNode(format: format) { [sound] silent, _, frames, buffers -> OSStatus in
            // Held for as long as the device may ask.
            withExtendedLifetime(sound) {
                let out = UnsafeMutableAudioBufferListPointer(buffers)
                guard out.count >= 2, let l = out[0].mData?.assumingMemoryBound(to: Float.self), let r = out[1].mData?.assumingMemoryBound(to: Float.self) else { return }
                let real = render(UnsafeRawPointer(bitPattern: address), l, r, frames)
                if muted {
                    memset(l, 0, Int(frames) * 4)
                    memset(r, 0, Int(frames) * 4)
                }
                silent.pointee = ObjCBool(real == 0)
            }
            return noErr
        }
    }

    #if os(macOS)
    /// The device's thread comes for 4,096 frames at a time where it can, not 512: a dozen times a
    /// second instead of a hundred. It's this app's own setting, not the device's.
    private func takeMoreAtOnce() {
        guard let unit = engine.outputNode.audioUnit else { return }
        var frames: UInt32 = 4096
        engine.outputNode.auAudioUnit.maximumFramesToRender = frames
        AudioUnitSetProperty(unit, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames, UInt32(MemoryLayout<UInt32>.size))
    }
    #endif

    #if os(macOS)
    /// Takes the sound at a device's pace and drops it.
    private func nowhere() {
        sound.setDevice(rate: 48_000, latencyMs: 0)
        let (sound, frames) = (sound, 4096)
        Thread.detachNewThread {
            typealias Render = @convention(c) (UnsafeRawPointer?, UnsafeMutablePointer<Float>, UnsafeMutablePointer<Float>, UInt32) -> UInt32
            let render = unsafeBitCast(UInt(sound.render()), to: Render.self)
            let both = UnsafeMutablePointer<Float>.allocate(capacity: frames * 2)
            while true {
                _ = render(UnsafeRawPointer(bitPattern: UInt(sound.address())), both, both + frames, UInt32(frames))
                usleep(UInt32(frames * 1_000_000 / 48_000))
            }
        }
    }
    #endif

    // MARK: What happens around it

    private func listen() {
        let on = { [weak self] (name: Notification.Name, object: AnyObject?, does: @escaping @MainActor (AudioOutput, Notification) -> Void) in
            guard let self else { return }
            self.watching.append(NotificationCenter.default.addObserver(forName: name, object: object, queue: .main) { [weak self] note in
                nonisolated(unsafe) let note = note
                MainActor.assumeIsolated { if let self { does(self, note) } }
            })
        }
        #if os(macOS)
        if noDevice { return }
        #endif
        // The device's rate or number of channels changed, or it's another device.
        on(.AVAudioEngineConfigurationChange, nil) { me, note in
            if note.object as? AVAudioEngine === me.engine { me.connect() }
        }
        #if os(iOS)
        let session = AVAudioSession.sharedInstance()
        on(AVAudioSession.interruptionNotification, session) { me, note in me.interrupted(note.userInfo ?? [:]) }
        on(AVAudioSession.routeChangeNotification, session) { me, note in me.moved(note.userInfo ?? [:]) }
        // The system's audio died and came back: nothing made before works any more.
        on(AVAudioSession.mediaServicesWereResetNotification, session) { me, _ in
            me.engine = AVAudioEngine()
            me.source = nil
            try? AVAudioSession.sharedInstance().setCategory(.playback, mode: .default, policy: .longFormAudio)
            me.connect()
        }
        #endif
    }

    #if os(iOS)
    func interrupted(_ info: [AnyHashable: Any]) {
        guard let raw = info[AVAudioSessionInterruptionTypeKey] as? UInt, let type = AVAudioSession.InterruptionType(rawValue: raw) else { return }
        let options = AVAudioSession.InterruptionOptions(rawValue: info[AVAudioSessionInterruptionOptionKey] as? UInt ?? 0)
        if type == .began {
            playedBefore = core.state().status == .playing
            core.pause()
        } else {
            if options.contains(.shouldResume), playedBefore { core.resume() }
            playedBefore = false
        }
    }

    func moved(_ info: [AnyHashable: Any]) {
        guard let raw = info[AVAudioSessionRouteChangeReasonKey] as? UInt, let reason = AVAudioSession.RouteChangeReason(rawValue: raw) else { return }
        // Headphones unplugged: pause, like every music app.
        if reason == .oldDeviceUnavailable { core.pause() }
        sound.setDevice(rate: UInt32(source?.outputFormat(forBus: 0).sampleRate ?? 48_000), latencyMs: latency)
    }
    #endif
}

/// Bass, mids and highs of what's being heard, each 0…1. Nothing is measured unless something on
/// screen moves with it.
@MainActor
final class LevelMeter {
    private let sound: Sound
    private var watchers = 0
    private var samples: [Float] = []
    private var taken: ContinuousClock.Instant?
    var sampleRate: Float = 48_000

    init(_ sound: Sound) { self.sound = sound }

    /// While something watches, the core keeps the last frames heard.
    func watch(_ on: Bool) {
        watchers += on ? 1 : -1
        if watchers == (on ? 1 : 0) { sound.watch(on: on) }
    }

    /// The last 4,096 frames heard, oldest first; once for all that ask within a frame.
    var recent: [Float] {
        let now = ContinuousClock.now
        if let taken, now - taken < .milliseconds(4) { return samples }
        taken = now
        samples = sound.heard().withUnsafeBytes { Array($0.bindMemory(to: Float.self)) }
        return samples
    }

    /// Split by one-pole filters at 250 Hz and 2,500 Hz, over the last 1,024 frames.
    var levels: (Float, Float, Float) {
        let all = recent
        let a1 = 1 - exp(-2 * Float.pi * 250 / sampleRate), a2 = 1 - exp(-2 * Float.pi * 2500 / sampleRate)
        var low: Float = 0, mid: Float = 0, e = (Float(0), Float(0), Float(0))
        let measured = max(0, all.count - 1024)
        for i in max(0, measured - 1024)..<all.count {
            let x = all[i]
            low += a1 * (x - low)
            mid += a2 * (x - mid)
            guard i >= measured else { continue }
            let b = (low, mid - low, x - mid)
            e.0 += b.0 * b.0; e.1 += b.1 * b.1; e.2 += b.2 * b.2
        }
        return (Self.level(e.0 / 1024), Self.level(e.1 / 1024), Self.level(e.2 / 1024))
    }

    /// Mean square to 0…1 on a decibel scale: -54 dB is silent, -6 dB is full.
    private static func level(_ meanSquare: Float) -> Float {
        min(max((10 * log10(max(meanSquare, 1e-12)) + 54) / 48, 0), 1)
    }
}
