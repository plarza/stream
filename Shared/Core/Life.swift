import AzaKit
import AzaUI
import Foundation
import Network
#if os(iOS)
import UIKit
#endif

/// What follows the app's life: the aza account, the network, coming to the front and being left.
@MainActor
final class Life {
    static let app = AzaApp(name: "Stream", appID: "stream.aza.network", scopes: ["sign-in", "read", "write"])
    /// It has no colour of its own: what is on is white.
    static let accent = "FFFFFF"

    private let model: AppModel
    private let network = NWPathMonitor()
    /// The account the core follows.
    private var connected: String?
    private var connecting: Task<Void, Never>?
    private var costs = false
    private var spares: Bool { costs || ProcessInfo.processInfo.isLowPowerModeEnabled }

    init(_ model: AppModel) {
        self.model = model
        network.pathUpdateHandler = { path in
            let online = path.status == .satisfied, metered = path.isExpensive || path.isConstrained
            Task { @MainActor in
                self.costs = metered
                guard online, let core = self.model.core else { return }
                stream_set_metered(core, self.spares)
                Stage.spare(self.spares)
                self.sayBattery()
                self.awake()
            }
        }
        #if os(iOS)
        UIDevice.current.isBatteryMonitoringEnabled = true
        for (name, away) in [(UIApplication.didEnterBackgroundNotification, true), (UIApplication.willEnterForegroundNotification, false)] {
            NotificationCenter.default.addObserver(forName: name, object: nil, queue: nil) { _ in
                Task { @MainActor in Stage.spare(away || self.spares) }
            }
        }
        NotificationCenter.default.addObserver(forName: UIDevice.batteryStateDidChangeNotification, object: nil, queue: nil) { _ in
            Task { @MainActor in self.sayBattery() }
        }
        #endif
        // To spare the battery, too, nothing is fetched that nobody asked for.
        NotificationCenter.default.addObserver(forName: .NSProcessInfoPowerStateDidChange, object: nil, queue: nil) { _ in
            Task { @MainActor in
                if let core = self.model.core { stream_set_metered(core, self.spares) }
                Stage.spare(self.spares)
            }
        }
        network.start(queue: .global(qos: .utility))
        watchAccount()
    }

    /// To a core that was just opened: it begins knowing nothing of this.
    func tellAll() {
        if let core = model.core { stream_set_metered(core, spares) }
        sayBattery()
    }
    private func sayBattery() {
        #if os(iOS)
        if let core = model.core { stream_set_on_battery(core, UIDevice.current.batteryState != .charging && UIDevice.current.batteryState != .full) }
        #endif
    }

    /// Back in front, or on a network again.
    func awake() {
        if let core = model.core { stream_wake(core) }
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
            guard let core = model.core else { return }
            guard let client = Account.shared.client, let identity = await client.identity() else {
                // Also when that happened while the app was away. Not read from the Keychain yet isn't signed out.
                switch Account.shared.state {
                case .signedOut, .revoked:
                    connected = nil
                    stream_disconnect(core)
                default: break
                }
                return
            }
            guard connected != identity else { return }
            do {
                try await answer(core) { stream_connect(core, client.raw, $0, $1) }
                connected = identity
            } catch let refused as Refused where refused.code == STREAM_OTHER_ACCOUNT {
                // Another account has a library of its own.
                await model.reopen()
                Task { connect() }
            } catch { /* No network: again once there is one. */ }
        }
    }

    #if os(iOS)
    /// Sends what waits. iOS gives the app a little longer, and ends it if it isn't told when that's enough.
    func left() {
        guard let core = model.core else { return }
        let app = UIApplication.shared
        var task = UIBackgroundTaskIdentifier.invalid
        let done = {
            if task != .invalid { app.endBackgroundTask(task) }
            task = .invalid
        }
        task = app.beginBackgroundTask(withName: "sync") { done() }
        Task {
            try? await answer(core) { stream_leave(core, $0, $1) }
            done()
        }
    }
    #endif
}
