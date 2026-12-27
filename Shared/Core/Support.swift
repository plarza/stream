import AzaUI
import StreamBindings
import SwiftUI

enum Format {
    static func time(_ seconds: Double) -> String {
        let s = max(0, Int(seconds.rounded(.down)))
        return s >= 3600 ? String(format: "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60) : String(format: "%d:%02d", s / 60, s % 60)
    }

    static func bytes(_ n: UInt64) -> String {
        ByteCountFormatter.string(fromByteCount: Int64(n), countStyle: .file)
    }
}

/// An album's, playlist's or artist's page as the core gives it, not AzaUI's view of that name.
typealias Page = StreamBindings.Page

extension Item: Identifiable {}
extension Track: Identifiable {}

extension Item {
    var isCollection: Bool { kind != .track }
    var symbol: String {
        switch kind {
        case .track: "music.note"
        case .album: "square.stack"
        case .artist: "music.mic"
        case .playlist: "music.note.list"
        case .show: Self.showSymbol
        }
    }

    static let showSymbol = "antenna.radiowaves.left.and.right"

    /// It, or the songs in it.
    var songs: SongList { kind == .track ? .these(ids: [id]) : .of(id: id) }
}

extension Track {
    /// Spotify songs and Uploads from the Stream node can be downloaded; a device's own files are already here.
    var downloadable: Bool { source == .spotify || remote }

    var item: Item {
        Item(id: id, kind: .track, source: source, title: title, subtitle: artist, art: art, downloaded: downloaded)
    }
}

extension SongOrder {
    /// The list's own order, all of it.
    static let own = SongOrder(sort: .own, reversed: false, find: "")
}
