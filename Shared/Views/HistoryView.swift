import StreamBindings
import AzaUI
import SwiftUI

/// Every song played, on every device signed in to your aza account, newest first and
/// grouped by day, each with the time it started and where.
struct HistoryView: View {
    @Environment(AppModel.self) private var model
    @State private var plays = Listed<Play>(key: { "\($0.playedAt) \($0.device) \($0.track.id)" }, Play.init)
    @State private var days: [Day] = []

    /// A day with music in it, and where it is among all plays.
    private struct Day: Identifiable {
        let id: String
        let date: Date
        let rows: Range<Int>
    }

    var body: some View {
        content
            .navigationTitle("History")
            .overlay {
                if plays.isEmpty {
                    ContentUnavailableView("Nothing played yet", systemImage: "clock")
                }
            }
            .onAppear {
                // Once: coming back to it, it's as it was left.
                guard plays.total == nil else { return }
                let core = model.core!
                days = Self.days(model.historyDays ?? core.daysNow())
                plays.follow(near: { Near(core.placedPlays()) }) { await core.history() }
            }
            .task(id: plays.total) { if let n = plays.total, n != days.last?.rows.upperBound ?? 0 { let now = await model.core.historyDays()
                (model.historyDays, days) = (now, Self.days(now))
            } }
    }

    #if os(macOS)
    private var content: some View {
        ScrollView {
            LazyVStack(alignment: .leading, spacing: 2) {
                PageTitle(text: "History").padding(.horizontal, 10)
                ForEach(days) { day in
                    Text(Self.title(day.date))
                        .type(.strong)
                        .padding(.horizontal, 10)
                        .padding(.top, 18)
                        .padding(.bottom, 6)
                    ForEach(day.rows, id: \.self) { i in
                        Group {
                            if let p = plays[i] {
                                Button { model.play(p.track.item) } label: { HistoryRow(play: p) }
                                    .buttonStyle(HoverRowStyle())
                                    .disabled(!p.playable)
                                    .trackMenu(p.track)
                                    .accessibilityIdentifier("history.\(p.track.title)")
                            } else {
                                Color.clear.frame(height: 62)
                            }
                        }
                        .onAppear { plays.appear(i) }
                    }
                }
            }
            .padding(.leading, Metrics.page - 10)
            .padding(.trailing, Metrics.pageTrailing - 10)
            .padding(.bottom, 120)
        }
    }
    #else
    private var content: some View {
        List {
            ForEach(days) { day in
                Section(Self.title(day.date)) {
                    ForEach(day.rows, id: \.self) { i in
                        Group {
                            if let p = plays[i] {
                                SwipeRow { model.playNext(.these(ids: [p.track.id])) } row: {
                                    Button { model.play(p.track.item) } label: { HistoryRow(play: p) }
                                        .buttonStyle(.plain)
                                        .disabled(!p.playable)
                                        .trackMenu(p.track)
                                        .accessibilityIdentifier("history.\(p.track.title)")
                                }
                            } else {
                                Color.clear.frame(height: 48)
                            }
                        }
                        .onAppear { plays.appear(i) }
                        .listRowSeparator(.hidden)
                        .listRowInsets(EdgeInsets(top: 6, leading: 0, bottom: 6, trailing: 0))
                        .listRowBackground(Color.clear)
                    }
                }
            }
        }
        .listStyle(.plain)
    }
    #endif

    /// "Today", "Yesterday", then "Monday 3 November" (with the year once it's not this one).
    static func title(_ day: Date) -> String {
        let calendar = Calendar.current
        if calendar.isDateInToday(day) { return "Today" }
        if calendar.isDateInYesterday(day) { return "Yesterday" }
        if calendar.isDate(day, equalTo: .now, toGranularity: .year) {
            return day.formatted(.dateTime.weekday(.wide).day().month(.wide))
        }
        return day.formatted(.dateTime.weekday(.wide).day().month(.wide).year())
    }

    private static func days(_ counts: [HistoryDay]) -> [Day] {
        let f = DateFormatter()
        f.locale = Locale(identifier: "en_US_POSIX")
        f.dateFormat = "yyyy-MM-dd"
        var at = 0
        return counts.map { c in
            defer { at += Int(c.plays) }
            return Day(id: c.day, date: f.date(from: c.day) ?? .distantPast, rows: at..<at + Int(c.plays))
        }
    }
}

/// A played song: art, title, artist and where, and the time it started.
struct HistoryRow: View {
    let play: Play

    var body: some View {
        HStack(spacing: Metrics.artGap) {
            ArtworkView(url: play.track.art, size: 48)
            VStack(alignment: .leading, spacing: 2) {
                SongTitle(id: play.track.id, title: play.track.title)
                Text("\(play.track.artist) · \(play.device)")
                    .type(.detail)
                    .foregroundStyle(.primary.opacity(0.6))
                    .lineLimit(1)
            }
            Spacer(minLength: 0)
            Text(Date(timeIntervalSince1970: TimeInterval(play.playedAt)), format: .dateTime.hour().minute())
                .type(.detail).monospacedDigit()
                .foregroundStyle(.primary.opacity(0.55))
        }
        .opacity(play.playable ? 1 : 0.45)
        .contentShape(Rectangle())
    }
}
