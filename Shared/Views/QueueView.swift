import StreamBindings
import SwiftUI

/// "Playing Next" (songs you queued) above "Continue from …" (the rest of the
/// album or playlist), then "Autoplay" (what Spotify plays once that runs out).
/// Drag the handle (or hold a song) to reorder, swipe to remove, tap to jump.
struct QueueView: View {
    @Environment(AppModel.self) private var model
    @State private var snapshot = QueueSnapshot(upNext: [], context: [], autoplay: [], contextTitle: nil)

    var body: some View {
        List {
            if !snapshot.upNext.isEmpty {
                // Headers are plain rows so they share the rows' left edge.
                HStack {
                    Text("Added by You")
                    amount(snapshot.upNext)
                    Spacer()
                    Button("Clear") {
                        model.core.queueClear()
                    }
                    .buttonStyle(.plain)
                    .font(.subheadline)
                    .foregroundStyle(.white.opacity(0.7))
                    .accessibilityIdentifier("queue.clear")
                }
                .sectionHeader()
                ForEach(snapshot.upNext, id: \.key) { e in row(e) }
                    .onMove { from, to in move(in: snapshot.upNext, from: from, to: to, end: (snapshot.context.first ?? snapshot.autoplay.first)?.key) }
                    .onDelete { idx in model.core.queueRemove(keys: idx.map { snapshot.upNext[$0].key }) }
            }
            if !snapshot.context.isEmpty {
                Button { model.openContext() } label: {
                    HStack(spacing: 4) {
                        Text(snapshot.contextTitle.map { "From \($0)" } ?? "Up Next").lineLimit(1)
                        amount(snapshot.context)
                        if model.player.contextId != nil { Image(systemName: "chevron.forward").font(.footnote.weight(.semibold)).opacity(0.7) }
                    }
                }
                .buttonStyle(.plain)
                .disabled(model.player.contextId == nil)
                .accessibilityIdentifier("queue.context")
                .sectionHeader()
                ForEach(snapshot.context, id: \.key) { e in row(e) }
                    .onMove { from, to in move(in: snapshot.context, from: from, to: to, end: snapshot.autoplay.first?.key) }
                    .onDelete { idx in model.core.queueRemove(keys: idx.map { snapshot.context[$0].key }) }
            }
            if !snapshot.autoplay.isEmpty {
                Text("Autoplay")
                    .sectionHeader()
                    .accessibilityIdentifier("queue.autoplay")
                ForEach(snapshot.autoplay, id: \.key) { e in row(e) }
                    .onMove { from, to in move(in: snapshot.autoplay, from: from, to: to, end: nil) }
                    .onDelete { idx in model.core.queueRemove(keys: idx.map { snapshot.autoplay[$0].key }) }
            }
            if snapshot.upNext.isEmpty && snapshot.context.isEmpty && snapshot.autoplay.isEmpty {
                Text("Nothing up next").foregroundStyle(.white.opacity(0.5)).listRowBackground(Color.clear)
            }
        }
        .listStyle(.plain)
        .scrollContentBackground(.hidden)
        .environment(\.defaultMinListRowHeight, 52)
        .task(id: model.player.queueVersion) {
            withAnimation(.smooth) { snapshot = model.core.queue() }
        }
    }

    /// "7 songs · 30 min"
    private func amount(_ songs: [QueueEntry]) -> some View {
        let minutes = songs.reduce(0) { $0 + Int($1.track.durationMs) } / 60_000
        return Text("\(songs.count) \(songs.count == 1 ? "song" : "songs")\(minutes > 0 ? " · \(minutes) min" : "")")
            .font(.footnote).foregroundStyle(.white.opacity(0.7)).monospacedDigit().lineLimit(1).layoutPriority(1)
    }

    private func row(_ e: QueueEntry) -> some View {
        HStack(spacing: 0) {
            Button { model.core.queueJump(key: e.key) } label: { song(e) }
                .buttonStyle(.plain)
            #if os(iOS)
            ReorderHandle().frame(width: 40, height: 44).padding(.trailing, -10).accessibilityHidden(true)
            #else
            Image(systemName: "line.3.horizontal").foregroundStyle(.white.opacity(0.6)).frame(width: 28).accessibilityHidden(true)
            #endif
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("queue.\(e.track.title)")
        .listRowBackground(Color.clear)
        .listRowInsets(EdgeInsets(top: 4, leading: 0, bottom: 4, trailing: 0))
        .listRowSeparator(.hidden)
    }

    private func song(_ e: QueueEntry) -> some View {
        HStack(spacing: Metrics.artGap) {
            ArtworkView(url: e.track.art, size: 48)
            VStack(alignment: .leading, spacing: 2) {
                Text(e.track.title).lineLimit(1)
                Text(e.track.artist).font(.subheadline).foregroundStyle(.white.opacity(0.8)).lineLimit(1)
            }
            Spacer(minLength: 8)
            Text(Format.time(Double(e.track.durationMs) / 1000))
                .font(.subheadline.monospacedDigit()).foregroundStyle(.white.opacity(0.7))
        }
        .contentShape(Rectangle())
    }

    private func move(in list: [QueueEntry], from: IndexSet, to: Int, end: UInt64?) {
        guard let f = from.first else { return }
        let key = list[f].key
        let before = to < list.count ? list[to].key : end
        Haptics.tap()
        model.core.queueMove(key: key, before: before == key ? nil : before)
    }
}

private extension View {
    func sectionHeader() -> some View {
        self.font(.headline).foregroundStyle(.white).textCase(nil)
            .padding(.top, 14)
            .padding(.bottom, 2)
            .listRowInsets(EdgeInsets())
            .listRowBackground(Color.clear)
            .listRowSeparator(.hidden)
            .moveDisabled(true)
            .deleteDisabled(true)
    }
}

#if os(iOS)
/// The three lines at the end of a row: a song comes along at once, where holding the row takes a moment. The
/// list does the moving itself (its edges scroll, the others make room), and ends up in `onMove`.
private struct ReorderHandle: UIViewRepresentable {
    func makeUIView(context: Context) -> Handle { Handle() }
    func updateUIView(_ view: Handle, context: Context) {}

    final class Handle: UIImageView {
        private weak var list: UICollectionView?

        init() {
            super.init(image: UIImage(systemName: "line.3.horizontal", withConfiguration: UIImage.SymbolConfiguration(textStyle: .body)))
            tintColor = .white.withAlphaComponent(0.6)
            contentMode = .center
            isUserInteractionEnabled = true
            let press = UILongPressGestureRecognizer(target: self, action: #selector(moved))
            press.minimumPressDuration = 0
            addGestureRecognizer(press)
        }

        required init?(coder: NSCoder) { nil }

        @objc private func moved(_ g: UILongPressGestureRecognizer) {
            switch g.state {
            case .began:
                var up: UIView? = self, cell: UICollectionViewCell?
                while let v = up, list == nil {
                    cell = cell ?? v as? UICollectionViewCell
                    list = v as? UICollectionView
                    up = v.superview
                }
                guard let list, let cell, let path = list.indexPath(for: cell), list.beginInteractiveMovementForItem(at: path) else { return }
                ownTouch(g)
                Haptics.tap()
            case .changed: if let list { list.updateInteractiveMovementTargetPosition(CGPoint(x: list.bounds.midX, y: g.location(in: list).y)) }
            case .ended: list?.endInteractiveMovement(); list = nil
            default: list?.cancelInteractiveMovement(); list = nil
            }
        }

        /// What else drags here (the list, the player that would come down) lets go of this touch.
        private func ownTouch(_ mine: UIGestureRecognizer) {
            var up: UIView? = self
            while let v = up {
                for g in v.gestureRecognizers ?? [] where g !== mine && g is UIPanGestureRecognizer && g.isEnabled {
                    g.isEnabled = false
                    g.isEnabled = true
                }
                up = v.superview
            }
        }
    }
}
#endif
