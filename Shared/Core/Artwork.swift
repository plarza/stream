import AzaMedia
import StreamBindings
import AzaUI
import Foundation

/// A cover, by what the library calls it: a web address, or the SHA-256 of a file here.
enum Cover {
    /// Where the files are, once the library is open.
    static var folder: URL?

    static func item(_ art: String?, pixels: Int) -> MediaItem? {
        guard let art, !art.isEmpty else { return nil }
        if art.hasPrefix("http") { return URL(string: sized(art, pixels: pixels)).map { .url($0) } }
        return folder.map { .file($0.appending(path: art), version: art) }
    }

    /// Decoded to a square of so many pixels.
    static func picture(_ art: String?, pixels: Int) async -> AzaMedia.Picture? {
        guard let item = item(art, pixels: pixels) else { return nil }
        return try? await MediaPipeline.standard.picture(item, target(pixels))
    }

    /// The same, if it's there already.
    static func ready(_ art: String?, pixels: Int) -> AzaMedia.Picture? {
        item(art, pixels: pixels).flatMap { MediaPipeline.standard.cached($0, target(pixels)) }
    }

    /// At whatever size it was last shown.
    static func ready(_ art: String?) -> AzaMedia.Picture? {
        sizes.lazy.compactMap { ready(art, pixels: $0) }.first
    }

    /// The sizes covers were shown at, the latest first.
    private(set) static var sizes: [Int] = [144]
    static func shown(_ pixels: Int) {
        guard sizes.first != pixels else { return }
        sizes.removeAll { $0 == pixels }
        sizes.insert(pixels, at: 0)
        if sizes.count > 16 { sizes.removeLast() }
    }

    static func target(_ pixels: Int) -> Target { Target(CGSize(width: pixels, height: pixels), scale: 1) }

    /// Spotify's CDN serves every cover at 640, 300 and 64 px (artists at 640, 320 and
    /// 160) under the same id; thumbnails fetch the 300 px file, a fifth of the bytes.
    static func sized(_ url: String, pixels: Int) -> String {
        guard pixels <= 320, url.hasPrefix("https://i.scdn.co/image/") else { return url }
        let swaps = [("ab67616d0000b273", "ab67616d00001e02"), ("ab6761610000e5eb", "ab67616100005174")]
        for (big, small) in swaps where url.contains(big) {
            return url.replacingOccurrences(of: big, with: small)
        }
        return url
    }
}
