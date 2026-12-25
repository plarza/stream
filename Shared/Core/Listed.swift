import class AzaStoreCore.LiveCore
import struct AzaStore.Live
import enum AzaStore.Window
import struct AzaStoreRows.Change
import struct AzaStoreRows.Row
import AzaMedia
import Foundation
import Observation
import StreamBindings
import AzaUI
import SwiftUI

/// A list's rows by their places, read at once: its beginning before the page's first frame, and any row a
/// throw gets to before the part that's held does.
struct Near<Element: Sendable> {
    let count: () -> Int
    let rows: (_ at: Int, _ count: Int) -> [Element?]
    /// Makes a row at the end as quick to read as one at the start.
    let learn: @Sendable () async -> Void
}

/// A list from the library, however long: it knows how many rows there are and holds the part
/// that's near the screen. A row asked for says so (`appear`), and the part moves along.
@MainActor @Observable
final class Listed<Element: Sendable> {
    /// How many rows there are; nil until the library first answered.
    private(set) var total: Int?
    private var start = 0
    private var held: [Element] = []

    @ObservationIgnored private let make: @MainActor (Row) -> Element
    @ObservationIgnored private let key: @MainActor (Element) -> String
    @ObservationIgnored private var live: Live?
    @ObservationIgnored private var following: Task<Void, Never>?
    /// Where the part was asked to move to, until it's there.
    @ObservationIgnored private var asked: Int?
    /// The last row on screen while it couldn't be asked for: one move at a time, or an answer to the one
    /// before would be taken for this one's.
    @ObservationIgnored private var wanted: Int?
    @ObservationIgnored private var animates = false
    @ObservationIgnored private var open: (() -> Near<Element>)?
    @ObservationIgnored private var near: Near<Element>?
    @ObservationIgnored private var learning: Task<Void, Never>?
    /// Rows read by their places, 32 together, by which 32 they are.
    @ObservationIgnored private var chunks: [Int: [Element?]] = [:]

    /// A row's cover and how large it's shown: those the list is moving towards are decoded before they're on screen.
    @ObservationIgnored var cover: ((Element) -> String?)?
    @ObservationIgnored var coverPixels = 144
    @ObservationIgnored private let covers = MediaPipeline.standard.prefetcher()
    @ObservationIgnored private var lookedAt: Int?

    /// Rows held at once.
    private static var size: Int { 512 }
    /// Rows read before a page's first frame: more than any screen shows.
    private static var first: Int { 32 }
    /// The part moves once fewer than this many are left past the row on screen.
    private static var margin: Int { 96 }

    init(key: @escaping @MainActor (Element) -> String, _ make: @escaping @MainActor (Row) -> Element) {
        (self.key, self.make) = (key, make)
    }

    isolated deinit {
        following?.cancel()
        learning?.cancel()
    }

    /// Follows another list. What was shown stays until the new one answers, then changes over
    /// (`animated`: moving, as when it's sorted another way).
    func follow(animated: Bool = false, near: (() -> Near<Element>)? = nil, _ open: @escaping () async -> LiveCore) {
        following?.cancel()
        self.open = near
        renew()
        if let now = self.near {
            let (n, rows) = (now.count(), now.rows(0, Self.first).compactMap(\.self))
            let show = { (self.start, self.held, self.total) = (0, rows, n) }
            if animated, total != nil { move(.move, show) } else { show() }
        }
        following = Task { [weak self] in
            let live = Live(core: await open())
            guard !Task.isCancelled, let first = self else { return }
            // Nothing is asked of it before it first answered: that answer is its beginning.
            (first.live, first.asked, first.wanted, first.animates) = (nil, nil, nil, animated && first.near == nil)
            var updates = live.makeAsyncIterator(), fresh = true
            while !Task.isCancelled, let update = try? await updates.next() {
                guard !Task.isCancelled, let self else { return }
                for change in update.changes { self.take(change, fresh: fresh) }
                if fresh { (self.live, fresh) = (live, false) }
                if self.asked == nil, let row = self.wanted {
                    self.wanted = nil
                    self.appear(row)
                }
            }
        }
    }

    var isEmpty: Bool { total == 0 }

    /// The row at this place, once it's here.
    subscript(i: Int) -> Element? {
        let at = i - start
        return held.indices.contains(at) ? held[at] : read(i)
    }

    /// The list as the library has it now, for reading by place.
    private func renew() {
        chunks = [:]
        learning?.cancel()
        near = open?()
        guard let near else { return }
        learning = Task {
            // Changes come in runs: only what they leave behind is worth reading through.
            try? await Task.sleep(for: .milliseconds(256))
            if !Task.isCancelled { await near.learn() }
        }
    }

    private func read(_ i: Int) -> Element? {
        guard let near, let total, (0..<total).contains(i) else { return nil }
        let c = i / 32
        if chunks[c] == nil {
            if chunks.count >= 64, let far = chunks.keys.max(by: { abs($0 - c) < abs($1 - c) }) { chunks[far] = nil }
            chunks[c] = near.rows(c * 32, 32)
        }
        let rows = chunks[c]!, at = i - c * 32
        return rows.indices.contains(at) ? rows[at] : nil
    }

    /// The row at `i` is on screen.
    func appear(_ i: Int) {
        lookAhead(i)
        guard let live, asked == nil else { return wanted = i }
        guard let total, total > held.count else { return }
        let end = start + held.count
        guard (i < start + Self.margin && start > 0) || (i >= end - Self.margin && end < total) else { return }
        let to = max(0, min(i - Self.size / 2, total - Self.size))
        guard to != start else { return }
        do {
            try live.window(Window.at(to, Self.size))
            asked = to
        } catch {}
    }

    private func lookAhead(_ i: Int) {
        guard let cover, let total, lookedAt.map({ abs($0 - i) >= 8 }) ?? true else { return }
        let down = i >= lookedAt ?? 0
        lookedAt = i
        let next = down ? Array(i..<max(i, min(total, i + 64))) : Array((max(0, i - 64)...i).reversed())
        let target = Cover.target(coverPixels)
        covers.want(next.compactMap { self[$0].flatMap(cover) }.compactMap { Cover.item($0, pixels: coverPixels) }.map { ($0, target) })
    }

    private func take(_ change: Change, fresh: Bool) {
        var new = fresh ? [] : held
        if !change.edits.isEmpty { new.apply(change, make) }
        let moving = asked != nil, to = fresh ? 0 : place(of: new)
        // Not only the part moved: something in the library did.
        if !fresh, !change.edits.isEmpty, !(moving && asked == nil) { renew() }
        let show = {
            (self.start, self.held) = (to, new)
            if self.total != change.total { self.total = change.total }
        }
        if fresh, animates, total != nil { move(.move, show) } else { show() }
        // Fewer rows than there were: the part may be past the end.
        if new.isEmpty, let total, total > 0 { appear(total - 1) }
    }

    /// Where the rows now held begin. The library doesn't say whether it looked before or after it
    /// was asked to move, but a row held both times tells.
    private func place(of new: [Element]) -> Int {
        guard let to = asked else { return start }
        let now = Dictionary(new.enumerated().map { (key($1), $0) }) { a, _ in a }
        for (i, old) in held.enumerated() {
            guard let j = now[key(old)] else { continue }
            guard abs(start + i - j - to) <= abs(i - j) else { return start }
            break
        }
        asked = nil
        return to
    }

    /// One place in the list. A list that's here whole goes by its rows, so they move when they
    /// move; a longer one by number, which costs nothing however long it is.
    nonisolated enum Place: Hashable {
        case row(String), number(Int)
    }

    nonisolated struct Places: RandomAccessCollection {
        let count: Int
        let keys: [String]?
        var startIndex: Int { 0 }
        var endIndex: Int { count }
        subscript(i: Int) -> Spot { Spot(at: i, id: keys.map { .row($0[i]) } ?? .number(i)) }
    }

    nonisolated struct Spot: Identifiable {
        let at: Int
        let id: Place
    }

    /// For `ForEach`.
    var places: Places { places(upTo: .max) }

    func places(upTo most: Int) -> Places {
        let n = min(total ?? 0, most)
        let whole = start == 0 && held.count == total
        return Places(count: n, keys: whole ? held.prefix(n).map(key) : nil)
    }
}

extension Item {
    /// A row of `StreamCore.shelf`.
    init(_ r: Row) {
        self.init(id: r.string(0), kind: Self.kinds[r.string(1)] ?? .track, source: Source(number: r.int(2)), title: r.string(3),
                  subtitle: r.string(4), art: r.optionalString(5), downloaded: r.bool(6))
    }

    private static let kinds: [String: ItemKind] = ["album": .album, "artist": .artist, "playlist": .playlist, "show": .show]
}

extension Source {
    init(number: Int) { self = number == 0 ? .local : number == 2 ? .soundCloud : .spotify }
}

extension SongRow {
    /// A row of `StreamCore.songs`.
    init(_ r: Row) { self.init(key: r.string(15), track: Track(r)) }
}

extension Track {
    private struct Credit: Decodable { var id: String, name: String }

    init(_ r: Row) {
        let artist = r.string(3), artistID = r.optionalString(4)
        let credits = r.optionalString(5).flatMap { try? JSONDecoder().decode([Credit].self, from: Data($0.utf8)) }
        let artists = credits?.map { ArtistCredit(id: $0.id, name: $0.name) } ?? artistID.map { [ArtistCredit(id: $0, name: artist)] } ?? []
        self.init(id: r.string(0), source: Source(number: r.int(1)), title: r.string(2), artist: artist, artistId: artistID, artists: artists,
                  album: r.string(6), albumId: r.optionalString(7), art: r.optionalString(8), durationMs: UInt32(clamping: r.int(9)),
                  trackNumber: UInt32(clamping: r.int(10)), discNumber: UInt32(clamping: r.int(11)), downloaded: r.bool(13), quality: r.string(12),
                  remote: r.bool(14))
    }
}

extension Play {
    /// A row of `StreamCore.history`.
    init(_ r: Row) { self.init(track: Track(r), playedAt: Int64(r.int(16)), device: r.string(17), playable: r.bool(18)) }
}

extension Listed where Element == SongRow {
    convenience init() { self.init(key: \.key, SongRow.init); cover = { $0.track.art } }
}

extension Listed where Element == Item {
    convenience init() { self.init(key: \.id, Item.init); cover = { $0.art } }
}

extension Near where Element == SongRow {
    init(_ p: PlacedSongs) { self.init(count: { Int(p.count()) }, rows: { p.rows(at: UInt32($0), count: UInt32($1)) }, learn: { await p.learn() }) }
}

extension Near where Element == Item {
    init(_ p: PlacedItems) { self.init(count: { Int(p.count()) }, rows: { p.rows(at: UInt32($0), count: UInt32($1)) }, learn: { await p.learn() }) }
}

extension Near where Element == Play {
    init(_ p: PlacedPlays) { self.init(count: { Int(p.count()) }, rows: { p.rows(at: UInt32($0), count: UInt32($1)) }, learn: { await p.learn() }) }
}
