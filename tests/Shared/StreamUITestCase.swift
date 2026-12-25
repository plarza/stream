import UITestSupport
import XCTest

/// Launches Stream against the fixture library in test mode: isolated data,
/// silent output, nothing persisted, no network services.
class StreamUITestCase: XCTestCase {
    var app: XCUIApplication!

    /// The small generated library from tests/make-fixtures.sh.
    static var library: String {
        // Another folder of songs, for films: TEST_RUNNER_STREAM_LIBRARY=<folder> scripts/test.sh ui …
        if let other = ProcessInfo.processInfo.environment["STREAM_LIBRARY"] { return other }
        return URL(fileURLWithPath: #filePath)
            .deletingLastPathComponent()
            .deletingLastPathComponent()
            .appendingPathComponent("library/Music")
            .path
    }

    /// One launch serves every test; between tests the app is reset in place.
    private static var running: XCUIApplication?

    override func setUpWithError() throws {
        continueAfterFailure = false
        if let app = Self.running, app.state == .runningForeground {
            self.app = app
            #if os(iOS)
            XCUIDevice.shared.system.open(URL(string: "network-aza-stream://reset")!)
            let home = app.buttons["Home"].firstMatch
            // A fresh simulator asks once before an app opens its own link.
            let open = XCUIApplication(bundleIdentifier: "com.apple.springboard").buttons["Open"]
            XCTAssertTrue(poll(5) {
                if open.exists { open.tap() }
                return home.isSelected && home.isHittable
            }, "reset didn't land on Home")
            #endif
            return
        }
        app = XCUIApplication()
        // Pairs only: AppKit reads `-key value`, and a bare flag before a pair hides the window.
        let spotify = FakeSpotify.shared
        // A library from before, instead of the fixture's songs: TEST_RUNNER_STREAM_DATA=<folder with data and cache>.
        let before = ProcessInfo.processInfo.environment["STREAM_DATA"]
        app.launchArguments = (before.map { ["-dataFolder", $0] } ?? ["-musicFolder", Self.library]) + ["-uiTesting", "YES",
                               "-spotifyAccounts", spotify.accountsURL, "-spotifyApi", spotify.apiURL,
                               "-signInAnswered", "YES"]
        // Signed in to the sample profile, so the profile button shows a picture in screenshots.
        app.launchEnvironment["SAMPLE_ACCOUNT"] = "1"
        app.launch()
        Self.running = app
    }

    #if os(iOS)
    /// Back a screen. iOS 27's navigation bar isn't a navigationBars element to XCUITest; its
    /// back button is still `BackButton`.
    func back() {
        wait(app.buttons["BackButton"].firstMatch).tap()
    }
    #endif

    func el(_ id: String) -> XCUIElement {
        app.descendants(matching: .any).matching(identifier: id).firstMatch
    }

    func text(_ label: String) -> XCUIElement {
        app.staticTexts.matching(NSPredicate(format: "label == %@ OR value == %@", label, label)).firstMatch
    }

    func waitGone(_ e: XCUIElement, _ timeout: TimeInterval = 5, file: StaticString = #filePath, line: UInt = #line) {
        XCTAssertTrue(poll(timeout) { !e.exists }, "\(e) still visible", file: file, line: line)
    }

    /// Waits until an element's label (or value) equals `expected`.
    func waitLabel(_ e: XCUIElement, _ expected: String, _ timeout: TimeInterval = 5, file: StaticString = #filePath, line: UInt = #line) {
        let ok = poll(timeout) { e.exists && (e.label == expected || e.value as? String == expected) }
        XCTAssertTrue(ok, "\(e.identifier) is “\(e.label)” / “\(String(describing: e.value))”, wanted “\(expected)”", file: file, line: line)
    }

    func waitValue(_ e: XCUIElement, _ expected: String, _ timeout: TimeInterval = 5, file: StaticString = #filePath, line: UInt = #line) {
        XCTAssertTrue(poll(timeout) { e.exists && e.value as? String == expected }, "\(e.identifier) value is \(String(describing: e.value)), wanted \(expected)", file: file, line: line)
    }
}
