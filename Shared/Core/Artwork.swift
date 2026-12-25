import AzaMedia
import StreamBindings
import AzaUI
import SwiftUI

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

enum Display {
    /// Pixels per point of the main screen (artwork is decoded at its shown size).
    #if os(iOS)
    static let scale: CGFloat = 3
    #else
    static let scale: CGFloat = 2
    #endif
}

/// A square cover that fades in once decoded.
struct ArtworkView: View {
    let url: String?
    var size: CGFloat
    /// Defaults to the shared radius for this size.
    var cornerRadius: CGFloat? = nil
    var circle = false

    var body: some View {
        let shape = circle ? AnyShape(Circle()) : AnyShape(RoundedRectangle(cornerRadius: cornerRadius ?? Metrics.radius(for: size), style: .continuous))
        let pixels = Int(size * Display.scale)
        ZStack {
            Rectangle().fill(.quaternary)
            // Only for what has no cover: on its way, a cover isn't a note first.
            if url?.isEmpty != false {
                Image(systemName: "music.note")
                    .font(.system(size: max(10, size * 0.28), weight: .medium)) // aza: as big as its cover
                    .foregroundStyle(.tertiary)
            } else if Cover.ready(url, pixels: pixels) == nil, let other = Cover.ready(url) {
                // As it was shown somewhere else, until this size is here.
                Image(decorative: other.image, scale: 1).resizable().aspectRatio(contentMode: .fill)
            }
            MediaImage(Cover.item(url, pixels: pixels), preview: Glimpse.of(url))
                #if os(macOS)
                // At a zoom that puts its edge between two pixels, a row of the picture escaped the rounded top.
                .padding(.top, 0.5)
                #endif
        }
        .frame(width: size, height: size)
        .clipShape(shape)
        .onAppear { Cover.shown(pixels) }
        .overlay { shape.stroke(.primary.opacity(0.08), lineWidth: 0.5) }
    }
}

/// A cover that fills whatever space it is given (Now Playing, headers).
struct FillArtwork: View {
    let url: String?
    /// As the player shows it.
    static let pixels = 1400
    var pixels: Int = FillArtwork.pixels
    @State private var picture: AzaMedia.Picture?

    init(url: String?, pixels: Int = FillArtwork.pixels) {
        self.url = url
        self.pixels = pixels
        // A smaller copy already in memory stands in until the full size is decoded.
        _picture = State(initialValue: Cover.ready(url, pixels: pixels) ?? Cover.ready(url))
    }

    var body: some View {
        // Color.clear takes exactly the offered size; the image fills it and is clipped,
        // so a cover never widens its container.
        Color.clear
            .overlay {
                ZStack {
                    Rectangle().fill(.quaternary)
                    if url?.isEmpty != false { Image(systemName: "music.note").font(.system(size: 64, weight: .medium)).foregroundStyle(.tertiary) } // aza: as big as its cover
                    if let picture {
                        Image(decorative: picture.image, scale: 1).resizable().aspectRatio(contentMode: .fill)
                            .transition(.opacity.animation(Motion.quick.animation))
                            .id(url)
                    }
                }
            }
            .clipped()
            .task(id: url) {
                if let hit = Cover.ready(url, pixels: pixels) { picture = hit; return }
                let stand = picture != nil
                let loaded = await Cover.picture(url, pixels: pixels)
                guard !Task.isCancelled else { return }
                if stand { picture = loaded ?? picture } else { move(.quick) { picture = loaded } }
            }
    }
}
