import AzaMedia
import Foundation
import StreamBindings

/// A blurred likeness of every cover in the library, about 25 bytes each and always in memory: however hard a list is
/// thrown, a row has its cover's colours in its first frame, and the cover itself comes over them.
enum Glimpse {
    private static var known: [String: Data] = [:]
    private static var file: URL?

    static func of(_ art: String?) -> Preview? { art.flatMap { known[$0] }.map { .thumbHash($0) } }

    /// What was learned before, read ahead of the first screen.
    static func open(beside covers: URL) async {
        let file = covers.deletingLastPathComponent().appending(path: "glimpses")
        self.file = file
        known = await read(file)
    }

    /// Looks at every cover it hasn't seen yet, one after another and behind everything else. `online`: also at those
    /// that are only on the web, which from then on are on this device.
    static func learn(_ core: StreamCore, online: Bool) async {
        var new = 0
        for shelf in [Shelf.albums, .uploadedAlbums, .playlists, .artists, .uploadedArtists, .podcasts] {
            let items = core.placedItems(shelf: shelf, find: ""), count = items.count()
            for at in stride(from: 0, to: count, by: 32) {
                for art in await arts(items, at) where known[art] == nil && (online || !art.hasPrefix("http")) {
                    guard !Task.isCancelled else { return }
                    guard let hash = await look(art) else { continue }
                    known[art] = hash
                    new += 1
                }
            }
        }
        if new > 0, let file { await write(known, to: file) }
    }

    private static func look(_ art: String) async -> Data? {
        guard let item = Cover.item(art, pixels: 48) else { return nil }
        return await hash(item, Cover.target(48))
    }

    @concurrent nonisolated private static func hash(_ item: MediaItem, _ target: Target) async -> Data? {
        guard let picture = try? await MediaPipeline.standard.picture(item, target, .prefetch),
              case let .thumbHash(hash)? = Preview.make(from: picture) else { return nil }
        return hash
    }

    @concurrent nonisolated private static func arts(_ items: PlacedItems, _ at: UInt32) async -> [String] {
        items.rows(at: at, count: 32).compactMap { $0?.art }.filter { !$0.isEmpty }
    }

    @concurrent nonisolated private static func read(_ file: URL) async -> [String: Data] {
        (try? PropertyListDecoder().decode([String: Data].self, from: Data(contentsOf: file))) ?? [:]
    }

    @concurrent nonisolated private static func write(_ known: [String: Data], to file: URL) async {
        let encoder = PropertyListEncoder()
        encoder.outputFormat = .binary
        try? encoder.encode(known).write(to: file, options: .atomic)
    }
}
