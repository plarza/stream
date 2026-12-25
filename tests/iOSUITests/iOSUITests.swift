import XCTest

final class iOSUITests: StreamUITestCase {
    private func openAlbum(_ title: String) {
        app.buttons["Library"].tap()
        wait(el("library.Uploads")).tap()
        wait(el("pill.Albums")).tap()
        wait(el("row.\(title)")).tap()
        wait(el("collection.play"))
    }

    func testTabsAndLibrarySections() {
        app.buttons["Library"].tap()
        for s in ["Playlists", "Artists", "Albums", "Uploads", "Downloaded", "History"] {
            wait(el("library.\(s)"))
        }
        XCTAssertFalse(el("library.Songs").exists)
        // Albums and Artists are what you saved on Spotify; your own files' are in Uploads.
        el("library.Albums").tap()
        wait(text("No saved albums"))
        back()
        wait(el("library.Uploads")).tap()
        // The list only holds the rows on screen, and Tunnel is last.
        wait(el("row.Dew"))
        for _ in 0..<4 where !el("row.Tunnel").exists { app.swipeUp() }
        wait(el("row.Tunnel"))
        for _ in 0..<4 where !el("pill.Artists").exists { app.swipeDown() }
        el("pill.Artists").tap()
        wait(el("row.Ada Field"))
        XCTAssertFalse(el("row.Ada Field feat. Juno").exists)
        // They're already on this device, so not Downloaded.
        back()
        wait(el("library.Downloaded")).tap()
        wait(text("Nothing downloaded"))
    }

    func testPlayAlbumFromItsPage() {
        openAlbum("Night Drive")
        el("collection.play").tap()
        waitLabel(el("mini.title"), "Neon Lights")
        waitLabel(el("mini.playPause"), "Pause")
        // The page knows it's the one playing: its button pauses and resumes it.
        waitLabel(el("collection.play"), "Pause")
        el("collection.play").tap()
        waitLabel(el("mini.playPause"), "Play")
        waitLabel(el("collection.play"), "Play")
        el("collection.play").tap()
        waitLabel(el("mini.title"), "Neon Lights")
        waitLabel(el("mini.playPause"), "Pause")
        // Scrolling the page leaves the playing bar full size, next button and all.
        app.swipeUp()
        app.swipeUp()
        XCTAssertTrue(el("mini.next").isHittable, "the playing bar collapsed on scroll")
        el("mini.next").tap()
        waitLabel(el("mini.title"), "Tunnel")
        el("mini.playPause").tap()
        waitLabel(el("mini.playPause"), "Play")
    }

    func testNowPlayingTransportLyricsAndQueue() {
        openAlbum("Singles")
        wait(el("track.Loose Song")).tap()
        waitLabel(el("mini.title"), "Loose Song")
        el("miniPlayer").tap()
        waitLabel(wait(el("nowPlaying.title")), "Loose Song")
        el("nowPlaying.playPause").tap()
        waitLabel(el("nowPlaying.playPause"), "Play")
        let shuffle = el("nowPlaying.shuffle")
        shuffle.tap()
        waitValue(shuffle, "on")
        shuffle.tap()
        waitValue(shuffle, "off")
        let loop = el("nowPlaying.repeat")
        loop.tap()
        waitValue(loop, "on")
        loop.tap()
        waitValue(loop, "off")
        let visualizer = el("nowPlaying.visualizer")
        waitValue(visualizer, "on")
        visualizer.tap()
        waitValue(visualizer, "off")
        visualizer.tap()
        waitValue(visualizer, "on")
        el("nowPlaying.lyrics").tap()
        wait(text("Second line comes in"))
        el("nowPlaying.queue").tap()
        wait(app.staticTexts["Nothing up next"])
        el("nowPlaying.queue").tap()
        wait(el("nowPlaying.title"))
        // Pull the cover down, like a person would.
        let top = el("nowPlaying.cover").coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.5))
        top.press(forDuration: 0.05, thenDragTo: app.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.9)), withVelocity: .fast, thenHoldForDuration: 0)
        waitGone(el("nowPlaying.title"))
    }

    func testCoverOpensItsAlbumOnce() {
        openAlbum("Singles")
        wait(el("track.Loose Song")).tap()
        el("miniPlayer").tap()
        wait(el("nowPlaying.cover")).tap()
        waitGone(el("nowPlaying.title"))
        // Already on Singles: no second copy, so Back goes straight to Albums.
        wait(el("track.Loose Song"))
        back()
        wait(el("row.Singles"))
    }

    func testAlbumCoverOpensFullScreen() {
        openAlbum("Night Drive")
        el("collection.cover").tap()
        wait(el("cover.close")).tap()
        waitGone(el("cover.close"))
        wait(el("collection.play"))
    }

    func testPinShowsOnHome() {
        openAlbum("Morning Light")
        el("collection.pin").tap()
        app.buttons["Home"].tap()
        wait(el("pin.Morning Light")).tap()
        wait(el("track.Sunrise"))
    }

    func testSearchFindsSongs() {
        app.buttons["Search"].tap()
        let field = wait(app.searchFields.firstMatch)
        XCTAssertEqual(field.placeholderValue, "Search")
        field.tap()
        field.typeText("tunnel")
        wait(el("result.Tunnel"))
        // Signed out of Spotify: search says so rather than looking like Spotify found nothing.
        wait(el("search.problem"))
        el("result.Tunnel").tap()
        waitLabel(el("mini.title"), "Tunnel")
        // Recent searches are what you played or opened from results, not what you typed.
        field.buttons["Clear text"].tap()
        wait(el("recentSearch.Tunnel"))
        el("recentSearch.remove.Tunnel").tap()
        XCTAssertTrue(el("recentSearch.Tunnel").waitForNonExistence(timeout: 2))
    }

    func testHistoryShowsPlayedSongs() {
        openAlbum("Night Drive")
        wait(el("track.Tunnel")).tap()
        waitLabel(el("mini.title"), "Tunnel")
        // Past halfway through a song under 10 seconds, it counts as played.
        app.buttons["Library"].tap()
        wait(el("library.History")).tap()
        wait(text("Today"), 10)
        wait(el("history.Tunnel")).tap()
        waitLabel(el("mini.title"), "Tunnel")
        waitLabel(el("mini.playPause"), "Pause")
    }

    func testSettingsOpen() {
        wait(el("profile")).tap()
        // Services in their order, each opening its own page.
        wait(el("setting.Spotify")).tap()
        wait(el("setting.spotify.signIn"))
        back()
        let normalise = el("setting.Normalise loudness")
        for _ in 0..<4 where !(normalise.exists && normalise.isHittable) { app.swipeUp() }
        wait(normalise)
        // Shut, and the page under it is there again.
        el("settings.close").tap()
        wait(el("profile"))
    }
}
