import AVFoundation
import AzaMedia
import StreamBindings
import Testing
import UIKit
@testable import Stream

/// The app around the player: calls, headphones, the system's audio starting afresh, little memory,
/// and a library far longer than what's held of it. The scheme starts it with the fixture library.
@MainActor
@Suite(.serialized)
struct PlayingTests {
    let model = AppModel.shared
    var core: StreamCore { model.core }

    init() async throws {
        await model.opened()
        try #require(model.isOpen, "\(model.cannotOpen ?? "")")
    }

    private func until(_ what: String, _ done: () async -> Bool, at place: SourceLocation = #_sourceLocation) async {
        for _ in 0..<512 {
            if await done() { return }
            try? await Task.sleep(for: .milliseconds(16))
        }
        Issue.record("never: \(what)", sourceLocation: place)
    }

    private func playing() async {
        await until("the library is read") {
            if await core.filesStatus().scanning { return false }
            return await !core.rows(list: .uploads, order: .own, at: [0]).isEmpty
        }
        model.play(.uploads)
        await until("playing") { model.player.status == .playing }
        let from = core.positionMs()
        await until("the song moves on") { core.positionMs() > from }
    }

    @Test func aCallPausesAndGivesBack() async {
        await playing()
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        await until("paused for the call") { model.player.status == .paused }
        let at = core.positionMs()
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue,
                                 AVAudioSessionInterruptionOptionKey: AVAudioSession.InterruptionOptions.shouldResume.rawValue])
        await until("playing again") { model.player.status == .playing }
        #expect(core.positionMs() + 64 >= at && core.positionMs() < at + 1024, "it went on where it was")
    }

    @Test func anotherAppsMusicLeavesItPaused() async {
        await playing()
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        await until("paused") { model.player.status == .paused }
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue])
        try? await Task.sleep(for: .milliseconds(256))
        #expect(model.player.status == .paused)
    }

    @Test func aCallWhilePausedStartsNothing() async {
        await playing()
        model.toggle()
        await until("paused") { model.player.status == .paused }
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.began.rawValue])
        model.audio.interrupted([AVAudioSessionInterruptionTypeKey: AVAudioSession.InterruptionType.ended.rawValue,
                                 AVAudioSessionInterruptionOptionKey: AVAudioSession.InterruptionOptions.shouldResume.rawValue])
        try? await Task.sleep(for: .milliseconds(256))
        #expect(model.player.status == .paused)
    }

    @Test func unpluggedHeadphonesPause() async {
        await playing()
        model.audio.moved([AVAudioSessionRouteChangeReasonKey: AVAudioSession.RouteChangeReason.newDeviceAvailable.rawValue])
        try? await Task.sleep(for: .milliseconds(128))
        #expect(model.player.status == .playing, "plugging in changes nothing")
        model.audio.moved([AVAudioSessionRouteChangeReasonKey: AVAudioSession.RouteChangeReason.oldDeviceUnavailable.rawValue])
        await until("paused") { model.player.status == .paused }
    }

    @Test func theSystemsAudioStartsAfresh() async {
        await playing()
        NotificationCenter.default.post(name: AVAudioSession.mediaServicesWereResetNotification, object: AVAudioSession.sharedInstance())
        try? await Task.sleep(for: .milliseconds(256))
        let from = core.positionMs()
        await until("the song moves on") { core.positionMs() != from }
        #expect(model.player.status == .playing)
    }

    @Test func littleMemoryAndLeavingDontStopTheMusic() async {
        await playing()
        let missed = core.sound().missed()
        NotificationCenter.default.post(name: UIApplication.didReceiveMemoryWarningNotification, object: UIApplication.shared)
        MediaPipeline.standard.trim(memoryTo: 0)
        await core.leave()
        let from = core.positionMs()
        await until("the song moves on") { core.positionMs() != from }
        #expect(core.sound().missed() == missed, "nothing was silent")
    }

    /// 2,000 songs, of which 512 are held.
    @Test func aLongListIsRightEverywhere() async throws {
        let folder = FileManager.default.temporaryDirectory.appending(path: "many-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: folder) }
        let n = 2000
        for i in 0..<n { try Self.wav.write(to: folder.appending(path: String(format: "Song %04d.wav", i))) }
        let before = await core.folders().music
        await core.setMusicFolders(folders: [folder.path])
        let songs = Listed<SongRow>()
        songs.follow { [core] in await core.songs(list: .uploads, order: .own) }
        await until("all are there") { songs.total == n }
        for i in [0, 300, 700, 1999, 1000, 1010, 90, 0, 1500] {
            songs.appear(i)
            await until("row \(i)") { songs[i]?.track.title == String(format: "Song %04d", i) }
        }
        // Moved and asked at once, as under a thumb.
        for i in stride(from: 0, to: n, by: 37) {
            songs.appear(i)
            if i % 5 == 0 { try? await Task.sleep(for: .milliseconds(4)) }
            if let row = songs[i] { #expect(row.track.title == String(format: "Song %04d", i)) }
        }
        try FileManager.default.removeItem(at: folder.appending(path: "Song 0000.wav"))
        await core.scan()
        await until("one fewer") { songs.total == n - 1 }
        songs.appear(1200)
        await until("the rest moved up") { songs[1200]?.track.title == "Song 1201" }
        await core.setMusicFolders(folders: before)
    }

    /// A sixteenth of a second of silence.
    private static let wav: Data = {
        let frames = 2756
        func le<T: FixedWidthInteger>(_ v: T) -> Data { withUnsafeBytes(of: v.littleEndian) { Data($0) } }
        var out = Data("RIFF".utf8)
        out += le(UInt32(36 + frames * 2))
        out += Data("WAVEfmt ".utf8)
        out += le(UInt32(16))
        out += le(UInt16(1))
        out += le(UInt16(1))
        out += le(UInt32(44100))
        out += le(UInt32(88200))
        out += le(UInt16(2))
        out += le(UInt16(16))
        out += Data("data".utf8)
        out += le(UInt32(frames * 2))
        return out + Data(count: frames * 2)
    }()
}
