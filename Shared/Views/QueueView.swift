import StreamBindings
import SwiftUI

/// "Playing Next" (songs you queued) above "Continue from …" (the rest of the
/// album or playlist), then "Autoplay" (what Spotify plays once that runs out).
/// Drag to reorder, swipe to remove, tap to jump.
struct QueueView: View {
    @Environment(AppModel.self) private var model
    @State private var snapshot = QueueSnapshot(upNext: [], context: [], autoplay: [], contextTitle: nil)

    var body: some View {
        List {
            if !snapshot.upNext.isEmpty {
                // Headers are plain rows so they share the rows' left edge.
                HStack {
                    Text("Playing Next")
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
        Button { model.core.queueJump(key: e.key) } label: {
            HStack(spacing: Metrics.artGap) {
                ArtworkView(url: e.track.art, size: 48)
                VStack(alignment: .leading, spacing: 2) {
                    Text(e.track.title).lineLimit(1)
                    Text(e.track.artist).font(.subheadline).foregroundStyle(.white.opacity(0.8)).lineLimit(1)
                }
                Spacer(minLength: 8)
                Text(Format.time(Double(e.track.durationMs) / 1000))
                    .font(.subheadline.monospacedDigit()).foregroundStyle(.white.opacity(0.7))
                Image(systemName: "line.3.horizontal").font(.body).foregroundStyle(.white.opacity(0.6)).accessibilityHidden(true)
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityIdentifier("queue.\(e.track.title)")
        .listRowBackground(Color.clear)
        .listRowInsets(EdgeInsets(top: 4, leading: 0, bottom: 4, trailing: 0))
        .listRowSeparator(.hidden)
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
