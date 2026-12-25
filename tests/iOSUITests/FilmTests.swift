import XCTest

/// Slow hands for a recording: `simctl io recordVideo` beside
/// `TEST_RUNNER_STREAM_LIBRARY=<folder> TEST_RUNNER_STREAM_FILM=<album>|<song>|<its row> … -only-testing:StreamUITests-iOS/FilmTests`.
final class FilmTests: StreamUITestCase {
    func testSwipes() throws {
        guard let what = ProcessInfo.processInfo.environment["STREAM_FILM"] else { throw XCTSkip("only for films") }
        let names = what.split(separator: "|").map(String.init)
        app.buttons["Library"].tap()
        sleep(1)
        wait(el("library.Uploads")).tap()
        wait(el("pill.Albums")).tap()
        let album = wait(el("row.\(names[0])"))
        for _ in 0..<4 where !album.isHittable { app.swipeUp() }
        album.tap()
        wait(el("track.\(names[1])")).tap()
        sleep(3)
        let start = el("track.\(names[2])").coordinate(withNormalizedOffset: CGVector(dx: 0.35, dy: 0.5))
        for (far, hold) in [(76.0, 0.6), (150, 0.8), (210, 0.3)] {
            start.press(forDuration: 0.05, thenDragTo: start.withOffset(CGVector(dx: far, dy: 0)), withVelocity: 160, thenHoldForDuration: hold)
            sleep(2)
        }
        el("miniPlayer").tap()
        sleep(2)
        el("nowPlaying.queue").tap()
        sleep(2)
        el("nowPlaying.lyrics").tap()
        sleep(3)
        el("nowPlaying.lyrics").tap()
        sleep(1)
        el("nowPlaying.next").tap()
        sleep(2)
        el("nowPlaying.previous").tap()
        sleep(2)
    }

    // MARK: Every screen with years in it

    private var notes = ""

    /// Does a step and notes when it began, to find it in the recording.
    private func step(_ name: String, _ rest: Double = 0.6, _ what: () -> Void) {
        notes += "\(Date.now.timeIntervalSince1970) \(name)\n"
        what()
        Thread.sleep(forTimeInterval: rest)
        if let to = ProcessInfo.processInfo.environment["STREAM_NOTES"] { try? notes.write(toFile: to, atomically: true, encoding: .utf8) }
    }

    private func point(_ x: Double, _ y: Double) -> XCUICoordinate { app.coordinate(withNormalizedOffset: CGVector(dx: x, dy: y)) }
    private func flick(_ up: Bool) {
        point(0.5, up ? 0.7 : 0.3).press(forDuration: 0.02, thenDragTo: point(0.5, up ? 0.25 : 0.75), withVelocity: 4000, thenHoldForDuration: 0)
    }

    func testYears() throws {
        let env = ProcessInfo.processInfo.environment
        guard env["STREAM_DATA"] != nil, let only = env["STREAM_SCENES"].map({ $0.split(separator: ",").map(String.init) }) else { throw XCTSkip("only for films") }
        let on = { (n: String) in only.contains("all") || only.contains(n) }
        if on("home") {
            step("home-flick") { flick(true) }
            step("home-back") { flick(false) }
        }
        app.buttons["Library"].tap()
        if on("uploads") {
            step("uploads-open", 1) { el("library.Uploads").tap() }
            for i in 0..<8 { step("uploads-down-\(i)", 0.1) { flick(true) } }
            step("uploads-rest", 1) {}
            step("uploads-albums", 0.8) { app.swipeDown(velocity: .fast); app.swipeDown(velocity: .fast); app.swipeDown(velocity: .fast) }
            step("half-back", 0.8) { point(0.0, 0.5).press(forDuration: 0.02, thenDragTo: point(0.4, 0.5), withVelocity: 400, thenHoldForDuration: 0.3) }
            if el("BackButton").exists { step("uploads-close") { back() } }
        }
        if on("playlist") {
            step("playlists-open", 1) { el("library.Playlists").tap() }
            step("playlist-open", 1.2) { app.staticTexts["Everything, slowly"].firstMatch.tap() }
            for i in 0..<8 { step("playlist-down-\(i)", 0.1) { flick(true) } }
            step("playlist-rest", 1) {}
            step("playlist-close") { back() }
            step("playlists-close") { back() }
        }
        if on("albums") {
            step("albums-open", 1) { el("library.Albums").tap() }
            for i in 0..<8 { step("albums-down-\(i)", 0.1) { flick(true) } }
            step("albums-rest", 1) {}
            step("album-open", 1.2) { point(0.25, 0.5).tap() }
            step("album-back-half", 0.8) { point(0.0, 0.5).press(forDuration: 0.02, thenDragTo: point(0.35, 0.5), withVelocity: 300, thenHoldForDuration: 0.4) }
            step("album-close") { if app.buttons["BackButton"].firstMatch.exists { back() } }
            step("albums-close") { if !el("library.Albums").exists { back() } }
        }
        if on("history") {
            step("history-open", 1) { el("library.History").tap() }
            for i in 0..<8 { step("history-down-\(i)", 0.1) { flick(true) } }
            step("history-rest", 1) {}
            step("history-close") { back() }
        }
        if on("search") {
            step("search-tab", 0.8) { app.buttons["Search"].firstMatch.tap() }
            step("search-field", 0.8) { app.searchFields.firstMatch.tap() }
            step("search-type", 1.2) { app.searchFields.firstMatch.typeText("harbour li") }
            step("search-flick") { flick(true) }
            // The keyboard covers the tabs until the search is let go.
            step("search-close") { let x = app.buttons["Cancel"].firstMatch; if x.exists { x.tap() } else { app.buttons["close"].firstMatch.tap() } }
        }
        if on("settings") {
            app.buttons["Home"].firstMatch.tap()
            _ = el("profile").waitForExistence(timeout: 5)
            step("settings-open", 1) { el("profile").tap() }
            step("settings-toggle", 0.2) { el("setting.Autoplay similar songs").tap() }
            step("settings-toggle-back", 0.8) { el("setting.Autoplay similar songs").tap() }
            step("settings-page", 0.8) { el("setting.Spotify").tap() }
            step("settings-page-half", 0.8) { point(0.01, 0.5).press(forDuration: 0.02, thenDragTo: point(0.5, 0.5), withVelocity: 600, thenHoldForDuration: 0.2) }
            if !el("setting.Autoplay similar songs").exists { step("settings-page-back", 0.8) { back() } }
            step("settings-down", 0.6) { flick(true) }
            step("settings-up", 0.6) { flick(false) }
            step("settings-half", 0.8) { point(0.5, 0.1).press(forDuration: 0.02, thenDragTo: point(0.5, 0.4), withVelocity: 600, thenHoldForDuration: 0.2) }
            step("settings-close") { if el("settings.close").exists { el("settings.close").tap() } }
        }
        if on("player") {
            app.buttons["Home"].firstMatch.tap()
            step("player-open", 1) { el("miniPlayer").tap() }
            step("player-half", 1) { point(0.5, 0.3).press(forDuration: 0.02, thenDragTo: point(0.5, 0.45), withVelocity: 500, thenHoldForDuration: 0.3) }
            if !el("nowPlaying.queue").exists { step("player-open-2", 1) { el("miniPlayer").tap() } }
            step("player-queue", 0.15) { el("nowPlaying.queue").tap() }
            step("player-lyrics-at-once", 0.15) { el("nowPlaying.lyrics").tap() }
            step("player-cover-at-once", 1) { el("nowPlaying.lyrics").tap() }
            step("player-next", 0.8) { el("nowPlaying.next").tap() }
            step("player-swipe", 0.8) { point(0.7, 0.35).press(forDuration: 0.02, thenDragTo: point(0.3, 0.35), withVelocity: 500, thenHoldForDuration: 0.2) }
            step("player-queue-open", 0.8) { el("nowPlaying.queue").tap() }
            for i in 0..<3 { step("queue-down-\(i)", 0.1) { flick(true) } }
            step("player-close", 0.8) { point(0.5, 0.06).press(forDuration: 0.02, thenDragTo: point(0.5, 0.7), withVelocity: 1500, thenHoldForDuration: 0) }
        }
    }
}
