import XCTest

/// Fingers on the songs: pulled aside a row plays next, and scrolling, going back, holding and tapping do what they did.
final class GestureTests: StreamUITestCase {
    private func openAlbum() {
        app.buttons["Library"].tap()
        wait(el("library.Uploads")).tap()
        wait(el("pill.Albums")).tap()
        wait(el("row.Night Drive")).tap()
        // The song, not Play: that would only go on with what the test before left.
        wait(el("track.Neon Lights")).tap()
        waitLabel(el("mini.title"), "Neon Lights")
        // The fixtures are six seconds long: paused, what's queued stays queued.
        el("mini.playPause").tap()
        waitLabel(el("mini.playPause"), "Play")
    }

    private func pull(_ row: String, by points: CGFloat, from x: CGFloat = 0.4, velocity: XCUIGestureVelocity = 180, hold: TimeInterval = 0.4) {
        let start = wait(el("track.\(row)")).coordinate(withNormalizedOffset: CGVector(dx: x, dy: 0.5))
        start.press(forDuration: 0.02, thenDragTo: start.withOffset(CGVector(dx: points, dy: 0)), withVelocity: velocity, thenHoldForDuration: hold)
    }

    /// What's under "Added by you", top first.
    private func added() -> Bool {
        el("miniPlayer").tap()
        wait(el("nowPlaying.queue")).tap()
        let there = app.staticTexts["Added by you"].waitForExistence(timeout: 2)
        el("nowPlaying.queue").tap()
        let top = wait(el("nowPlaying.cover")).coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.3))
        top.press(forDuration: 0.05, thenDragTo: app.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.95)), withVelocity: .fast, thenHoldForDuration: 0)
        waitGone(el("nowPlaying.title"))
        return there
    }

    func testPullingARowPlaysItNext() {
        openAlbum()
        // Not far enough: nothing.
        pull("Tunnel", by: 80)
        XCTAssertFalse(added(), "a short pull queued the song")
        // Up and down is still the page's, wherever it starts.
        app.swipeUp()
        app.swipeDown()
        XCTAssertFalse(added(), "scrolling queued a song")
        pull("Tunnel", by: 170)
        XCTAssertTrue(added(), "a full pull didn't queue the song")
        // It didn't play it, and the page is still there.
        waitLabel(el("mini.title"), "Neon Lights")
        XCTAssertTrue(el("track.Tunnel").isHittable)
        // To the left there's nothing on an album.
        pull("Tunnel", by: -150, from: 0.8)
        XCTAssertTrue(el("track.Tunnel").isHittable)
    }

    func testTheEdgeStillGoesBackAndATapStillPlays() {
        openAlbum()
        el("track.Tunnel").tap()
        waitLabel(el("mini.title"), "Tunnel")
        let y = el("track.Tunnel").frame.midY
        let edge = app.coordinate(withNormalizedOffset: .zero).withOffset(CGVector(dx: 1, dy: y))
        edge.press(forDuration: 0.02, thenDragTo: edge.withOffset(CGVector(dx: 330, dy: 0)), withVelocity: .fast, thenHoldForDuration: 0)
        wait(el("row.Night Drive"))
        XCTAssertFalse(added(), "going back queued a song")
    }

    func testHoldingASongOpensItsMenu() {
        openAlbum()
        el("track.Tunnel").press(forDuration: 0.9)
        wait(el("menu.playNext")).tap()
        XCTAssertTrue(added())
    }

    func testAQueueHandleMovesASongAndTheSheetStays() {
        openAlbum()
        el("miniPlayer").tap()
        wait(el("nowPlaying.queue")).tap()
        let rows = app.descendants(matching: .any).matching(NSPredicate(format: "identifier BEGINSWITH 'queue.' AND identifier != 'queue.clear' AND identifier != 'queue.autoplay'"))
        XCTAssertTrue(poll(5) { rows.count >= 3 })
        let first = rows.element(boundBy: 0).identifier
        let handle = rows.element(boundBy: 0).coordinate(withNormalizedOffset: CGVector(dx: 0.97, dy: 0.5))
        handle.press(forDuration: 0.05, thenDragTo: handle.withOffset(CGVector(dx: 0, dy: 130)), withVelocity: .slow, thenHoldForDuration: 0.3)
        XCTAssertTrue(el("nowPlaying.queue").isHittable, "the player came down")
        XCTAssertTrue(poll(5) { rows.element(boundBy: 0).identifier != first }, "the handle didn't move the song")
        // Swiped to the left, it goes.
        let gone = rows.element(boundBy: 0).identifier
        rows.element(boundBy: 0).swipeLeft(velocity: .fast)
        if app.buttons["Delete"].waitForExistence(timeout: 2) { app.buttons["Delete"].tap() }
        XCTAssertTrue(poll(5) { !self.el(gone).exists }, "the song is still there")
        el("nowPlaying.queue").tap()
    }
}
