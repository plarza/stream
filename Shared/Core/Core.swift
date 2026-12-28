import Foundation

/// Stream's core, which is C (`c/stream_core.h`), as the app around the interface asks it.
typealias Core = OpaquePointer

/// Why something couldn't be done, in words for people.
struct Refused: LocalizedError {
    var code = STREAM_FAILED
    let message: String
    var errorDescription: String? { message }
}

/// Something asked for, until it's answered or given up. The core holds it until `done`, which comes once, or never
/// after `stream_cancel`.
@MainActor
private final class Asking<T: Sendable>: Ended {
    private let core: Core
    private let read: (StreamAnswer) -> T
    private var waiting: CheckedContinuation<T, any Error>?
    private var ticket: StreamTicket = 0
    private var givenUp = false

    init(_ core: Core, _ read: @escaping (StreamAnswer) -> T) {
        (self.core, self.read) = (core, read)
        super.init()
    }

    func begin(_ waiting: CheckedContinuation<T, any Error>, _ ask: (StreamDone, UnsafeMutableRawPointer) -> StreamTicket) {
        guard !givenUp else { return waiting.resume(throwing: CancellationError()) }
        self.waiting = waiting
        ticket = ask({ context, answer in
            MainActor.assumeIsolated { Unmanaged<Ended>.fromOpaque(context!).takeRetainedValue().end(answer.pointee) }
        }, Unmanaged<Ended>.passRetained(self).toOpaque())
    }

    override func end(_ answer: StreamAnswer) {
        if answer.error == STREAM_OK {
            waiting?.resume(returning: read(answer))
        } else {
            let said = String(cString: answer.message)
            waiting?.resume(throwing: Refused(code: answer.error, message: said.isEmpty ? "That isn’t there" : said))
        }
        waiting = nil
    }

    func giveUp() {
        givenUp = true
        guard let waiting else { return }
        stream_cancel(core, ticket)
        Unmanaged<Ended>.passUnretained(self).release()
        waiting.resume(throwing: CancellationError())
        self.waiting = nil
    }
}

@MainActor
private class Ended {
    init() {}
    func end(_ answer: StreamAnswer) {}
}

/// Asks, and waits for the answer: `read` takes from it what's wanted, whose pointers are only good meanwhile.
@MainActor
func answer<T: Sendable>(_ core: Core, reading read: @escaping (StreamAnswer) -> T,
                         to ask: (StreamDone, UnsafeMutableRawPointer) -> StreamTicket) async throws -> T {
    let asking = Asking(core, read)
    return try await withTaskCancellationHandler {
        try await withCheckedThrowingContinuation { asking.begin($0, ask) }
    } onCancel: {
        Task { @MainActor in asking.giveUp() }
    }
}

@MainActor
func answer(_ core: Core, to ask: (StreamDone, UnsafeMutableRawPointer) -> StreamTicket) async throws {
    try await answer(core, reading: { _ in }, to: ask)
}

/// Looks at a snapshot, and lets go of it.
@discardableResult
nonisolated func look<S, T>(_ snapshot: UnsafePointer<S>?, _ at: (S) -> T) -> T? {
    guard let snapshot else { return nil }
    defer { stream_release(snapshot) }
    return at(snapshot.pointee)
}

nonisolated func text(_ s: UnsafePointer<CChar>?) -> String? { s.map { String(cString: $0) } }

/// What plays, as the menu bar, the lock screen and Handoff show it.
struct Playing: Equatable {
    var id: StreamId = 0
    var title = "", artist = "", album = ""
    var art: String?
    var isSpotify = false
    var seconds = 0.0, at = 0.0
    var status = STREAM_STOPPED
    /// On, but its sound is still on the way.
    var waiting = false
    var from: String?

    var isPlaying: Bool { status == STREAM_PLAYING }

    init() {}

    init(_ core: Core) {
        look(stream_player(core)) { p in
            status = p.status
            waiting = p.waiting
            at = Double(p.position_ms) / 1000
            from = text(p.context_title)
            guard let t = p.track?.pointee else { return }
            (id, title, artist, album) = (t.id, String(cString: t.title), String(cString: t.artist), String(cString: t.album))
            (art, isSpotify, seconds) = (text(t.art), t.source == STREAM_SPOTIFY, Double(t.duration_ms) / 1000)
        }
    }
}
