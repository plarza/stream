import AzaKit
import AzaUI
import Foundation
import Network
import StreamBindings
#if os(iOS)
import UIKit
#endif

/// What follows the app's life: the aza account, the network, coming to the front and being left.
@MainActor
final class Life {
    static let app = AzaApp(name: "Stream", appID: "stream.aza.network", scopes: ["sign-in", "read", "write"])
    /// Stream's own colour until another is picked.
    static let accent = "FF375F"

    private let model: AppModel
    private let network = NWPathMonitor()
    /// The account the core follows.
    private var connected: String?
    private var connecting: Task<Void, Never>?

    init(_ model: AppModel) {
        self.model = model
        network.pathUpdateHandler = { path in
            let online = path.status == .satisfied
            let metered = path.isExpensive || path.isConstrained
            Task { @MainActor in (self.model.online, self.model.metered) = (online, metered) }
            guard online else { return }
            Task { @MainActor in
                self.model.core.setMetered(on: metered)
                self.awake()
            }
        }
        network.start(queue: .global(qos: .utility))
        watchAccount()
    }

    /// Back in front, or on a network again.
    func awake() {
        model.core.wake()
        connect()
    }

    private func watchAccount() {
        withObservationTracking { _ = Account.shared.state } onChange: {
            Task { @MainActor in
                self.connect()
                self.watchAccount()
            }
        }
        connect()
    }

    private func connect() {
        let before = connecting
        connecting = Task {
            await before?.value
            guard let client = Account.shared.client, let identity = await client.identity() else {
                // Also when that happened while the app was away. Not read from the Keychain yet isn't signed out.
                switch Account.shared.state {
                case .signedOut, .revoked:
                    connected = nil
                    await model.core.disconnect()
                default: break
                }
                return
            }
            guard connected != identity else { return }
            var again = false
            do {
                try await model.core.connect(client: client.uniffiCloneHandle())
                connected = identity
            } catch CoreError.OtherAccount {
                // Another account has a library of its own.
                await model.reopen()
                again = true
            } catch { /* No network: again once there is one. */ }
            if again { Task { connect() } }
        }
    }

    #if os(iOS)
    /// Sends what waits. iOS gives the app a little longer, and ends it if it isn't told when that's enough.
    func left() {
        let app = UIApplication.shared
        var task = UIBackgroundTaskIdentifier.invalid
        let done = {
            if task != .invalid { app.endBackgroundTask(task) }
            task = .invalid
        }
        task = app.beginBackgroundTask(withName: "sync") { done() }
        Task {
            await model.core.leave()
            done()
        }
    }
    #endif
}

/// The app's own preferences that follow you to your other devices: kept in UserDefaults (for
/// `@AppStorage`), synced by the core. Volume and the Mac's zoom stay per device.
@MainActor
enum SyncedDefaults {
    static let keys = ["appearance", "accent", "visualizer", "playlistSort", "playlistSortReversed"]
    /// Each key's value in UserDefaults as last sent to the core or taken from it, as JSON.
    private static var known: [String: String]?

    static func start(_ core: StreamCore) {
        let first = known == nil
        known = core.appPreferences()
        send(core)
        guard first else { return }
        NotificationCenter.default.addObserver(forName: UserDefaults.didChangeNotification, object: nil, queue: .main) { _ in
            MainActor.assumeIsolated { send(AppModel.shared.core) }
        }
    }

    /// What changed here, to the core.
    private static func send(_ core: StreamCore) {
        // Only what was chosen here: a default that's sent would undo another device's choice.
        let chosen = UserDefaults.standard.persistentDomain(forName: Bundle.main.bundleIdentifier ?? "") ?? [:]
        for key in keys {
            let value = json(chosen[key])
            guard value != known?[key] else { continue }
            known?[key] = value
            Task { await core.setAppPreference(key: key, json: value) }
        }
    }

    /// What another device changed, from the core.
    static func take(_ core: StreamCore) {
        let prefs = core.appPreferences()
        for key in keys where prefs[key] != known?[key] {
            var value = prefs[key].flatMap { try? JSONSerialization.jsonObject(with: Data($0.utf8), options: .fragmentsAllowed) }
            #if os(iOS)
            // OLED Dark is the Mac's; the iPhone's Dark is already black.
            if key == "appearance", value as? String == Appearance.Mode.oledDark.rawValue { value = Appearance.Mode.dark.rawValue }
            #endif
            known?[key] = json(value)
            switch key {
            case "appearance": if let mode = (value as? String).flatMap(Appearance.Mode.init) { Appearance.shared.mode = mode }
            case "accent": if let accent = value as? String { Appearance.shared.accent = accent }
            default: UserDefaults.standard.set(value, forKey: key)
            }
        }
    }

    private static func json(_ value: Any?) -> String? {
        guard let value, let data = try? JSONSerialization.data(withJSONObject: value, options: .fragmentsAllowed) else { return nil }
        return String(decoding: data, as: UTF8.self)
    }
}
