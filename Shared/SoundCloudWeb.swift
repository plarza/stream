import AzaUI
import StreamBindings
import SwiftUI
import WebKit

#if os(iOS)
private typealias Representable = UIViewRepresentable
#else
private typealias Representable = NSViewRepresentable
#endif

/// soundcloud.com's sign-in page, watching its cookies for the web player's `oauth_token`.
struct SoundCloudWeb: Representable {
    let signedIn: (String) -> Void

    func makeCoordinator() -> Watcher { Watcher(signedIn: signedIn) }

    private func make(_ context: Context) -> WKWebView {
        let config = WKWebViewConfiguration()
        // Its own cookies, gone with the sheet: the token is what's kept, in the Keychain.
        config.websiteDataStore = .nonPersistent()
        let web = WKWebView(frame: .zero, configuration: config)
        config.websiteDataStore.httpCookieStore.add(context.coordinator)
        context.coordinator.store = config.websiteDataStore.httpCookieStore
        web.load(URLRequest(url: URL(string: "https://soundcloud.com/signin")!))
        return web
    }

    #if os(iOS)
    func makeUIView(context: Context) -> WKWebView { make(context) }
    func updateUIView(_ view: WKWebView, context: Context) {}
    #else
    func makeNSView(context: Context) -> WKWebView { make(context) }
    func updateNSView(_ view: WKWebView, context: Context) {}
    #endif

    final class Watcher: NSObject, WKHTTPCookieStoreObserver {
        let signedIn: (String) -> Void
        weak var store: WKHTTPCookieStore?

        init(signedIn: @escaping (String) -> Void) { self.signedIn = signedIn }

        func cookiesDidChange(in cookieStore: WKHTTPCookieStore) {
            cookieStore.getAllCookies { cookies in
                guard let token = cookies.first(where: { $0.name == "oauth_token" && $0.domain.hasSuffix("soundcloud.com") })?.value,
                      !token.isEmpty else { return }
                Task { @MainActor in self.signedIn(token) }
            }
        }
    }
}
