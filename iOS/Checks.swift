import AVFoundation
import Testing
import UIKit
@testable import Stream

/// The app around the player: calls, headphones, the system's audio starting afresh, little memory, links. What the
/// core does by itself is tested in c/tests. The scheme starts it with the fixture library.
@MainActor
@Suite(.serialized)
struct PlayingTests {
    let model = AppModel.shared
    var core: Core { model.core }

    init() async throws {
        await model.opened()
        try #require(model.core != nil, "\(model.cannotOpen ?? "")")
    }

    private func until(_ what: String, _ done: () async -> Bool, at place: SourceLocation = #_sourceLocation) async {
        for _ in 0..<512 {
            if await done() { return }
            try? await Task.sleep(for: .milliseconds(16))
        }
        Issue.record("never: \(what)", sourceLocation: place)
    }

    private var at: UInt32 { stream_position_ms(core) }

    private func playing() async {
        let uploads = StreamList(kind: STREAM_UPLOADS, of: 0, ids: nil, count: 0), order = StreamOrder(sort: STREAM_OWN_ORDER, reversed: false, find: nil)
        let songs = stream_songs_open(core, uploads, order)
        await until("the library is read") {
            let still = look(stream_files(core)) { $0.scanning } ?? true
            return !still && (look(stream_songs(songs)) { $0.count > 0 } ?? false)
        }
        stream_songs_close(songs)
        do { try await answer(core) { stream_play(core, uploads, order, 0, nil, false, $0, $1) } } catch { Issue.record(error) }
        await until("playing") { model.player.isPlaying }
        let from = at
        await until("the song moves on") { at > from }
    }

    @Test func aCallPausesAndGivesBack() async {
        await playing()
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        await until("paused for the call") { model.player.status == STREAM_PAUSED }
        let before = at
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue,
                                 AVAudioSessionInterruptionOptionKey: AVAudioSession.InterruptionOptions.shouldResume.rawValue])
        await until("playing again") { model.player.isPlaying }
        #expect(at + 64 >= before && at < before + 1024, "it went on where it was")
    }

    @Test func anotherAppsMusicLeavesItPaused() async {
        await playing()
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        await until("paused") { model.player.status == STREAM_PAUSED }
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue])
        try? await Task.sleep(for: .milliseconds(256))
        #expect(model.player.status == STREAM_PAUSED)
    }

    @Test func aCallWhilePausedStartsNothing() async {
        await playing()
        model.toggle()
        await until("paused") { model.player.status == STREAM_PAUSED }
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue,
                                 AVAudioSessionInterruptionOptionKey: AVAudioSession.InterruptionOptions.shouldResume.rawValue])
        try? await Task.sleep(for: .milliseconds(256))
        #expect(model.player.status == STREAM_PAUSED)
    }

    private func siri(_ type: AVAudioSession.InterruptionType) {
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: type.rawValue, AVAudioSessionInterruptionOptionKey: AVAudioSession.InterruptionOptions.shouldResume.rawValue])
    }

    @Test func pausedByVoiceItStaysPaused() async throws {
        await playing()
        siri(.began)
        await until("paused for Siri") { model.player.status == STREAM_PAUSED }
        _ = try await PauseIntent().perform()
        siri(.ended)
        try? await Task.sleep(for: .milliseconds(256))
        #expect(model.player.status == STREAM_PAUSED)
        siri(.began)
        _ = try await ResumeIntent().perform()
        siri(.ended)
        await until("resumed by voice") { model.player.isPlaying }
    }

    @Test func resumeWorksAfterAnInterruptionThatNeverEnded() async throws {
        await playing()
        siri(.began)
        await until("paused") { model.player.status == STREAM_PAUSED }
        model.toggle()
        await until("played by hand") { model.player.isPlaying }
        model.toggle()
        await until("paused by hand") { model.player.status == STREAM_PAUSED }
        _ = try await ResumeIntent().perform()
        await until("resumed by voice") { model.player.isPlaying }
    }

    @Test func unpluggedHeadphonesPause() async {
        await playing()
        model.audio.moved([AVAudioSessionRouteChangeReasonKey: AVAudioSession.RouteChangeReason.newDeviceAvailable.rawValue])
        try? await Task.sleep(for: .milliseconds(128))
        #expect(model.player.isPlaying, "plugging in changes nothing")
        model.audio.moved([AVAudioSessionRouteChangeReasonKey: AVAudioSession.RouteChangeReason.oldDeviceUnavailable.rawValue])
        await until("paused") { model.player.status == STREAM_PAUSED }
    }

    @Test func theSystemsAudioStartsAfresh() async {
        await playing()
        NotificationCenter.default.post(name: AVAudioSession.mediaServicesWereResetNotification, object: AVAudioSession.sharedInstance())
        try? await Task.sleep(for: .milliseconds(256))
        let from = at
        await until("the song moves on") { at != from }
        #expect(model.player.isPlaying)
    }

    @Test func littleMemoryAndLeavingDontStopTheMusic() async throws {
        await playing()
        let missed = stream_missed(core)
        NotificationCenter.default.post(name: UIApplication.didReceiveMemoryWarningNotification, object: UIApplication.shared)
        try await answer(core) { stream_leave(core, $0, $1) }
        let from = at
        await until("the song moves on") { at != from }
        #expect(stream_missed(core) == missed, "nothing was silent")
    }

    @Test func aLinkSeeks() async {
        await playing()
        await model.perform(URL(string: "network-aza-stream://seek?ms=1000")!)
        #expect(at >= 1000 && at < 4096)
    }

    @Test func theLibraryOpensAgain() async {
        await playing()
        await model.reopen()
        #expect(model.core != nil && model.cannotOpen == nil)
        await playing()
    }
}
