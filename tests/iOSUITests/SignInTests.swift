import XCTest

/// Spotify sign-in from Settings, end to end against FakeSpotify: the browser sheet,
/// the app's loopback listener, the token exchange and both approvals; then a real
/// login to Spotify's streaming servers, which turn the stand-in's token away. Then the
/// synced library: a playlist's sort menu, a song by two artists opening either one's
/// page, and an artist's releases filtered by kind.
final class SignInTests: StreamUITestCase {
    /// iOS asks before every sign-in sheet ("“Stream” Wants to Use … to Sign In").
    private func allowSignInSheet(file: StaticString = #filePath, line: UInt = #line) {
        let springboard = XCUIApplication(bundleIdentifier: "com.apple.springboard")
        let allow = springboard.buttons["Continue"]
        XCTAssertTrue(poll(10) { allow.exists }, "the sign-in sheet never asked", file: file, line: line)
        allow.tap()
    }

    func testSpotifySignIn() {
        let approvals = FakeSpotify.shared.approvals
        wait(el("profile")).tap()
        wait(el("setting.Spotify")).tap()
        let clientId = wait(app.textFields["Client ID"])
        clientId.tap()
        clientId.typeText("test-client-id")
        el("setting.spotify.signIn").tap()

        // Approval 1 of 2: the account.
        allowSignInSheet()
        wait(text(FakeSpotify.listener), 15)
        // Approval 2 of 2: playback, straight after.
        allowSignInSheet()
        XCTAssertTrue(poll(10) { FakeSpotify.shared.approvals == approvals + 2 }, "both approvals should reach Spotify")

        // The streaming servers are Spotify's own and refuse the stand-in's token; the
        // app says so in words and offers to try again.
        wait(app.staticTexts.matching(NSPredicate(format: "label CONTAINS %@", "didn't accept the playback sign-in")).firstMatch, 45)
        wait(text("Connect playback"))

        // The Web API side still works: the library from FakeSpotify.
        checkPlaylistSortArtistLinksAndReleases()
    }

    private func order(_ titles: [String], file: StaticString = #filePath, line: UInt = #line) {
        let ok = poll(5) {
            let ys = titles.map { el("track.\($0)").frame.minY }
            return titles.allSatisfy { el("track.\($0)").exists } && ys == ys.sorted()
        }
        XCTAssertTrue(ok, "songs aren't in the order \(titles)", file: file, line: line)
    }

    /// Runs signed in from testSpotifySignIn: one sign-in per launch, as a second
    /// one in the same run doesn't always get iOS to open its playback sheet.
    func checkPlaylistSortArtistLinksAndReleases() {
        el("settings.close").tap()
        app.buttons["Library"].tap()

        // A playlist sorted by title, then back in playlist order.
        wait(el("library.Playlists")).tap()
        // Pulled down to sync now, rather than waiting on the sync after sign-in.
        let mix = el("row.Test Mix")
        XCTAssertTrue(poll(45) {
            if !mix.exists { app.swipeDown() }
            return mix.exists
        }, "the playlist never synced")
        mix.tap()
        order(["Zebra", "Apple", "Mango"])
        wait(el("sort")).tap()
        wait(app.buttons["Title"]).tap()
        order(["Apple", "Mango", "Zebra"])
        el("sort").tap()
        wait(app.buttons["Playlist Order"]).tap()
        order(["Zebra", "Apple", "Mango"])

        // A song by two artists offers both; the second opens their page.
        el("track.Mango").press(forDuration: 1)
        wait(app.buttons["Go to Artist"]).tap()
        wait(app.buttons["Mira Vale"])
        app.buttons["Otto Rhee"].tap()

        // Every release, newest first, filtered by the pills.
        wait(el("release.One Song"), 15)
        for r in ["Big Album", "Short Set"] { wait(el("release.\(r)")) }
        XCTAssertLessThan(el("release.One Song").frame.minX + el("release.One Song").frame.minY * 10,
                          el("release.Big Album").frame.minX + el("release.Big Album").frame.minY * 10, "newest first")
        el("pill.EPs").tap()
        wait(el("release.Short Set"))
        waitGone(el("release.Big Album"))
        XCTAssertFalse(el("release.One Song").exists)
        el("pill.EPs").tap()
        let album = wait(el("release.Big Album"))

        // Without a network a page never seen says so, and trying again is offered.
        FakeSpotify.shared.offline = true
        defer { FakeSpotify.shared.offline = false }
        album.tap()
        wait(app.staticTexts["No connection"], 30)
        XCTAssertTrue(app.buttons["Try again"].exists)
        let shot = XCTAttachment(screenshot: app.screenshot())
        (shot.name, shot.lifetime) = ("offline", .keepAlways)
        add(shot)
    }
}

