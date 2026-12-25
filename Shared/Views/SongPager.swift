#if os(iOS)
import AzaUI
import StreamBindings
import AzaUI
import SwiftUI

/// The song playing, on a page of its own between the one before and the one after. A pull moves all three with the
/// finger; let go, it goes on to the page it was thrown at, and can be caught again on the way. When the song changes
/// by itself or by a button, the pages move the same way.
struct SongPager<Page: View>: View {
    let width: CGFloat
    var pulls = true
    @ViewBuilder let page: (Track?) -> Page
    @Environment(AppModel.self) private var model
    @Environment(\.accessibilityReduceMotion) private var calm
    /// There from the first frame.
    @State private var shown = AppModel.shared.player.track
    @State private var beside = Beside(before: nil, after: nil)
    @State private var at: CGFloat = 0
    @State private var seen = Seen()
    @State private var from: CGFloat = 0
    /// Goes up with every move, so one that was caught doesn't finish.
    @State private var turn = 0
    /// Where a throw is on its way to: the song is told when it's let go, and shown when it arrives.
    @State private var next: Track?

    var body: some View {
        Pages(at: at, width: width, seen: seen, leaves: leaves, page: page)
            .gesture(Pull(leftToo: true, on: pulls && model.player.track != nil, began: began, moved: moved, ended: ended))
            .onAppear {
                shown = model.player.track
                look()
            }
            .onChange(of: model.player.track?.id) { changed() }
            .onChange(of: model.player.queueVersion) { if at == 0 { look() } }
    }

    /// The three pages, by their songs: one that becomes the middle one is the same view, cover and all.
    private var leaves: [Leaf] {
        var out = [Leaf(id: shown?.id ?? "", place: 0, track: shown)]
        if let t = beside.before, t.id != shown?.id { out.append(Leaf(id: t.id, place: -1, track: t)) }
        if let t = beside.after, t.id != shown?.id, t.id != beside.before?.id { out.append(Leaf(id: t.id, place: 1, track: t)) }
        return out
    }

    private func look() { beside = model.core.beside() }

    private func began() {
        turn += 1
        // Caught on its way to another song: that one is under the finger now.
        let now = seen.at
        if let next {
            let side: CGFloat = next.id == beside.after?.id ? 1 : -1
            (shown, self.next) = (next, nil)
            look()
            from = now + side * width
        } else {
            from = now
        }
        at = from
    }

    private func moved(_ x: CGFloat) {
        let to = from + x
        // Past the last song there's nothing: it gives, and less the further it's pulled.
        let end = to > 0 ? beside.before == nil : beside.after == nil
        at = end ? to / (1 + abs(to) / width * 2) : max(-width, min(width, to))
    }

    private func ended(_ x: CGFloat, _ speed: CGFloat) {
        let rest = at + speed * 0.128
        if rest < -width / 2, let song = beside.after { go(song, to: -width, speed) { model.core.next() } }
        else if rest > width / 2, let song = beside.before { go(song, to: width, speed) { model.core.back() } }
        else { withAnimation(Motion.move.released(at: speed, over: -at)) { at = 0 } } // aza: AzaUI's spring, let go
    }

    private func go(_ song: Track, to: CGFloat, _ speed: CGFloat, _ tell: () -> Void) {
        next = song
        Haptic.tick.play()
        tell()
        slide(to: to, speed)
    }

    private func slide(to: CGFloat, _ speed: CGFloat) {
        turn += 1
        let mine = turn
        withAnimation(Motion.move.released(at: speed, over: to - at), completionCriteria: .logicallyComplete) { at = to } completion: { // aza: AzaUI's spring, let go
            guard mine == turn else { return }
            arrive()
        }
    }

    /// The page it went to is the middle one now, in the same place.
    private func arrive() {
        (shown, next, at) = (model.player.track, nil, 0)
        look()
    }

    /// Another song: told by the pull that's on its way, or by itself.
    private func changed() {
        let song = model.player.track
        guard song?.id != shown?.id, song?.id != next?.id else { return }
        guard let song, shown != nil, !calm else {
            turn += 1
            return arrive()
        }
        // One change on top of another: what was coming is here now, and the next one sets off.
        if let next { shown = next }
        at = 0
        beside = model.wentBack ? Beside(before: song, after: nil) : Beside(before: nil, after: song)
        next = song
        slide(to: model.wentBack ? width : -width, 0)
    }
}

private struct Leaf: Identifiable {
    let id: String
    let place: Int
    let track: Track?
}

private struct Pages<Page: View>: View, Animatable {
    var at: CGFloat
    let width: CGFloat
    let seen: Seen
    let leaves: [Leaf]
    let page: (Track?) -> Page

    var animatableData: CGFloat {
        get { at }
        set { at = newValue }
    }

    var body: some View {
        seen.at = at
        return ZStack {
            // All three are there from the start: a page that's pulled in has its cover already.
            ForEach(leaves) { leaf in
                page(leaf.track)
                    .offset(x: at + CGFloat(leaf.place) * width)
                    .accessibilityHidden(leaf.place != 0)
            }
        }
        .contentShape(Rectangle())
    }
}
#endif
