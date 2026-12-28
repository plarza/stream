import AVFoundation
import Synchronization
#if os(macOS)
import CoreAudio
#endif

/// The device end of the audio: an AVAudioSourceNode takes what's decoded straight out of the core, on the
/// device's own thread. The engine only runs while something plays, so a paused player costs nothing.
/// Interruptions, headphones, AirPlay and the system's audio starting afresh end up here.
@MainActor
final class AudioOutput {
    private let core: Core
    private var engine = AVAudioEngine()
    private var source: AVAudioSourceNode?
    private var stopping: Task<Void, Never>?
    private var watching: [any NSObjectProtocol] = []
    private var playing = false
    /// Whether music was playing when a call or Siri took the audio: only then does it go on.
    private var playedBefore = false
    private var interruptedNow = false
    /// The device takes no sound, as during a call: it was tried twice.
    var failed: () -> Void = {}
    private var starting: Task<Void, Never>?

    init(core: Core, muted: Bool = false) {
        self.core = core
        self.muted = muted
        #if os(iOS)
        try? AVAudioSession.sharedInstance().setCategory(.playback, mode: .default, policy: .longFormAudio)
        // Large pieces, asked for seldom: a twelfth of a second is soon enough for a button.
        try? AVAudioSession.sharedInstance().setPreferredIOBufferDuration(4096.0 / 48000)
        #endif
        listen()
        connect()
    }

    /// Plays into nothing: tests and recordings are heard by nobody.
    private let muted: Bool

    #if os(macOS)
    private var noDevice: Bool { muted && AppModel.argument("-audioDevice") != "YES" }
    private var nowhere: Nowhere?
    #endif

    var volume: Double = 1 {
        didSet { stream_set_volume(core, Float(volume)) }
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

    /// For good: once this returns, nothing asks the core for sound.
    func stop() {
        watching.forEach(NotificationCenter.default.removeObserver)
        watching = []
        stopping?.cancel()
        starting?.cancel()
        engine.stop()
        if let source { engine.detach(source) }
        source = nil
        #if os(macOS)
        nowhere?.stop()
        nowhere = nil
        #endif
    }

    // MARK: The engine

    private func connect() {
        #if os(macOS)
        // Heard by nobody on a Mac also means that nothing is asked of his speakers. (`-audioDevice YES`: silence, but
        // through the device, to measure what that costs.)
        if noDevice {
            stream_set_device(core, 48_000, 0)
            nowhere = Nowhere(core)
            return
        }
        #endif
        let was = engine.isRunning || playing
        engine.stop()
        if let source { engine.detach(source) }
        let found = engine.outputNode.outputFormat(forBus: 0).sampleRate
        let rate = found > 0 ? found : 48_000
        let format = AVAudioFormat(standardFormatWithSampleRate: rate, channels: 2)!
        let node = Self.node(format, core, muted: muted)
        engine.attach(node)
        engine.connect(node, to: engine.mainMixerNode, format: format)
        source = node
        #if os(macOS)
        takeMoreAtOnce()
        device = Self.defaultDevice()
        #endif
        stream_set_device(core, UInt32(rate), latency)
        if was { run() }
    }

    private func run() {
        starting?.cancel()
        starting = nil
        if start() { return }
        // Something else may be letting go of it just now. If it isn't, the song doesn't pass by unheard.
        starting = Task { [weak self] in
            try? await Task.sleep(for: .milliseconds(512))
            guard !Task.isCancelled, let self, self.playing, !self.start() else { return }
            if self.interruptedNow { self.playedBefore = true }
            stream_pause(self.core)
            self.failed()
        }
    }

    private func start() -> Bool {
        #if os(iOS)
        do { try AVAudioSession.sharedInstance().setActive(true) } catch { return false }
        #endif
        if engine.isRunning {
            haveIt()
            return true
        }
        engine.prepare()
        do { try engine.start() } catch {
            // The device went away between two songs: once more on whatever is there now.
            engine.reset()
            do { try engine.start() } catch { return false }
        }
        // AirPlay takes about two seconds to the ear, a cable a few milliseconds.
        tellDevice()
        haveIt()
        return true
    }

    private func tellDevice() {
        stream_set_device(core, UInt32(source?.outputFormat(forBus: 0).sampleRate ?? 48_000), latency)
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
    nonisolated private static func node(_ format: AVAudioFormat, _ core: Core, muted: Bool) -> AVAudioSourceNode {
        nonisolated(unsafe) let core = core
        return AVAudioSourceNode(format: format) { silent, _, frames, buffers -> OSStatus in
            let out = UnsafeMutableAudioBufferListPointer(buffers)
            guard out.count >= 2, let l = out[0].mData?.assumingMemoryBound(to: Float.self), let r = out[1].mData?.assumingMemoryBound(to: Float.self) else { return noErr }
            let real = stream_render(core, l, r, frames)
            if muted {
                memset(l, 0, Int(frames) * 4)
                memset(r, 0, Int(frames) * 4)
            }
            silent.pointee = ObjCBool(real == 0)
            return noErr
        }
    }

    #if os(macOS)
    /// What it plays on.
    private var device: AudioDeviceID?

    private static func ask<T>(_ object: AudioObjectID, _ what: AudioObjectPropertySelector, _ into: inout T) -> Bool {
        var place = AudioObjectPropertyAddress(mSelector: what, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var size = UInt32(MemoryLayout<T>.size)
        return withUnsafeMutablePointer(to: &into) { AudioObjectGetPropertyData(object, &place, 0, nil, &size, $0) } == noErr
    }
    private static func defaultDevice() -> AudioDeviceID? {
        var id = AudioDeviceID(kAudioObjectUnknown)
        return ask(AudioObjectID(kAudioObjectSystemObject), kAudioHardwarePropertyDefaultOutputDevice, &id) && id != kAudioObjectUnknown ? id : nil
    }
    private static func isThere(_ id: AudioDeviceID) -> Bool {
        var alive: UInt32 = 0
        return ask(id, kAudioDevicePropertyDeviceIsAlive, &alive) && alive != 0
    }

    /// The device's thread comes for 4,096 frames at a time where it can, not 512: a dozen times a second instead of
    /// a hundred. It's this app's own setting, not the device's.
    private func takeMoreAtOnce() {
        engine.outputNode.auAudioUnit.maximumFramesToRender = 4096
        take(4096)
    }
    private func take(_ frames: UInt32) {
        guard let unit = engine.outputNode.audioUnit else { return }
        var frames = frames
        AudioUnitSetProperty(unit, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0, &frames, UInt32(MemoryLayout<UInt32>.size))
    }

    /// Takes the sound at a device's pace and drops it.
    private final class Nowhere: Sendable {
        private let going = Atomic(true)
        private let ended = DispatchSemaphore(value: 0)

        init(_ core: Core) {
            nonisolated(unsafe) let core = core
            Thread.detachNewThread { [self] in
                let frames = 4096
                let both = UnsafeMutablePointer<Float>.allocate(capacity: frames * 2)
                defer { both.deallocate() }
                while going.load(ordering: .acquiring) {
                    _ = stream_render(core, both, both + frames, UInt32(frames))
                    usleep(UInt32(frames * 1_000_000 / 48_000))
                }
                ended.signal()
            }
        }

        func stop() {
            going.store(false, ordering: .releasing)
            ended.wait()
        }
    }
    #endif

    /// While a song is moved through by hand the device comes for 512 frames at a time: what is under the finger is heard within a frame of the screen or two.
    var inHand = false {
        didSet {
            #if os(macOS)
            if inHand != oldValue, !noDevice { take(inHand ? 512 : 4096) }
            #endif
        }
    }

    // MARK: What happens around it

    /// Paused by voice: the end of the interruption that was changes nothing.
    func dontGoOn() { playedBefore = false }

    /// Asked to play while something else has the sound: true if that is for when it's given back.
    func goOnAfter() -> Bool {
        guard interruptedNow else { return false }
        playedBefore = true
        askedFor = true
        return true
    }
    private var askedFor = false
    /// The sound is ours again, whether or not anyone said that the interruption ended.
    private func haveIt() {
        guard playing else { return }
        (interruptedNow, askedFor, playedBefore) = (false, false, false)
    }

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
            guard note.object as? AVAudioEngine === me.engine else { return }
            #if os(macOS)
            // The headphones it played on are gone: it doesn't go on out loud.
            if let was = me.device, was != Self.defaultDevice(), !Self.isThere(was) { stream_pause(me.core) }
            #endif
            me.connect()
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
            // Unplugged headphones are one too, which no end follows.
            let why = (info[AVAudioSessionInterruptionReasonKey] as? UInt).flatMap(AVAudioSession.InterruptionReason.init)
            interruptedNow = why != .routeDisconnected
            playedBefore = Playing(core).isPlaying
            stream_pause(core)
        } else {
            interruptedNow = false
            if playedBefore, options.contains(.shouldResume) || askedFor { stream_resume(core) }
            playedBefore = false
            askedFor = false
        }
    }

    func moved(_ info: [AnyHashable: Any]) {
        guard let raw = info[AVAudioSessionRouteChangeReasonKey] as? UInt, let reason = AVAudioSession.RouteChangeReason(rawValue: raw) else { return }
        // Headphones unplugged: pause, like every music app.
        if reason == .oldDeviceUnavailable { stream_pause(core) }
        tellDevice()
    }
    #endif
}
