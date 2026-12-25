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
}
