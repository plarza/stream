import StreamBindings
import AzaUI
import SwiftUI

extension Service: Identifiable {
    public var id: Self { self }

    var title: String {
        switch self {
        case .files: "Your music"
        case .spotify: "Spotify"
        case .soundCloud: "SoundCloud"
        }
    }
}

extension Item {
    /// One of your own playlists (kept with aza), rather than a Spotify or SoundCloud one.
    var isOwnPlaylist: Bool { id.hasPrefix("stream:playlist:") }
}

/// What "New Playlist" was asked for with: songs to start it with.
struct NewPlaylistRequest: Identifiable {
    let id = UUID()
    var songs: SongList?
    /// From a Spotify or SoundCloud playlist's link instead of a name.
    var importing = false
}

/// Name it, and pick where else it's kept. It's always kept with aza.
struct NewPlaylistSheet: View {
    let request: NewPlaylistRequest
    @Environment(AppModel.self) private var model
    @Environment(\.dismiss) private var dismiss
    @State private var name = ""
    @State private var link = ""
    @State private var copies: Set<Service> = []
    @State private var working = false
    /// Those it starts with: how many, and the first.
    @State private var starts: (count: Int, first: String)?
    @FocusState private var focused: Bool

    private var ready: Bool {
        !(request.importing ? link : name).trimmingCharacters(in: .whitespaces).isEmpty && !working
    }

    var body: some View {
        NavigationStack {
            ScrollView {
                VStack(spacing: Measure.gap) {
                    Block(note: starts.map { $0.count == 1 ? "Starts with “\($0.first)”" : "Starts with \($0.count.formatted()) songs" }) {
                        Card { field }
                    }
                    Block("Also keep on") {
                        Card { ForEach([Service.spotify, .soundCloud]) { keep(on: $0) } }
                    }
                }
                .padding(.horizontal, Measure.edge).padding(.vertical, Space.x8)
            }
            .background(Color.sheet)
            .navigationTitle(request.importing ? "Import Playlist" : "New Playlist")
            #if os(iOS)
            .navigationBarTitleDisplayMode(.inline)
            #endif
            .toolbar {
                ToolbarItem(placement: .cancellationAction) {
                    Button("Cancel", role: .cancel) { dismiss() }
                }
                ToolbarItem(placement: .confirmationAction) {
                    if working {
                        Working()
                    } else {
                        Button(request.importing ? "Import" : "Create", action: create)
                            .disabled(!ready)
                            .accessibilityIdentifier("newPlaylist.create")
                    }
                }
            }
        }
        #if os(macOS)
        .frame(width: 420, height: 360)
        #endif
        .task {
            guard let list = request.songs else { return }
            let songs = await model.core.rows(list: list, order: .own, at: Array(0..<(1 << 14)))
            starts = songs.first.map { (songs.count, $0.track.title) }
        }
        .onAppear {
            focused = true
            // A link just copied is most likely the one to import.
            if request.importing, let copied = Clipboard.string, copied.contains("spotify") || copied.contains("soundcloud") {
                link = copied.trimmingCharacters(in: .whitespacesAndNewlines)
            }
        }
    }

    private var field: some View {
        TextField(request.importing ? "Spotify or SoundCloud link" : "Playlist name", text: request.importing ? $link : $name)
            .textFieldStyle(.plain)
            .type(.body)
            .focused($focused)
            .autocorrectionDisabled(request.importing)
            #if os(iOS)
            .textInputAutocapitalization(request.importing ? .never : .sentences)
            .keyboardType(request.importing ? .URL : .default)
            #endif
            .onSubmit(create)
            .padding(.horizontal, Measure.inset)
            .frame(minHeight: Measure.row)
            .contentShape(.rect)
            .onTapGesture { focused = true }
            .accessibilityIdentifier(request.importing ? "newPlaylist.link" : "newPlaylist.name")
    }

    private func keep(on s: Service) -> some View {
        let connected = model.connected(s)
        return Button {
            Haptic.tick.play()
            if copies.remove(s) == nil { copies.insert(s) }
        } label: {
            Row(s.title, detail: connected ? nil : s == .soundCloud ? "Not signed in" : "Not connected") {
                Toggle(s.title, isOn: .constant(copies.contains(s))).labelsHidden().toggleStyle(.switch).allowsHitTesting(false)
            }
        }
        .buttonStyle(PressStyle())
        .disabled(!connected)
        .opacity(connected ? 1 : 0.4375)
        .accessibilityIdentifier("newPlaylist.\(s.title)")
    }

    private func create() {
        guard ready else { return }
        if request.importing {
            working = true
            Task {
                do {
                    let item = try await model.core.importFromLink(link: link, copies: Array(copies))
                    Haptic.done.play()
                    dismiss()
                    model.show("Imported “\(item.title)”")
                    model.pendingNavigation = item
                    model.openRequested &+= 1
                } catch {
                    working = false
                    model.show(AppModel.message(error))
                }
            }
            return
        }
        working = true
        Task {
            do {
                let item = try await model.core.createPlaylist(name: name, copies: Array(copies), songs: request.songs)
                Haptic.done.play()
                dismiss()
                model.show("Created “\(item.title)”")
            } catch {
                working = false
                model.show(AppModel.message(error))
            }
        }
    }
}

/// "Add to Playlist": your playlists, newest first, and a new one. Drawn as a menu item
/// unless it's given its own label (the add button beside what's playing).
struct AddToPlaylistMenu<Content: View>: View {
    let songs: () async -> SongList
    let label: Content
    @Environment(AppModel.self) private var model

    init(songs: @escaping () async -> SongList, @ViewBuilder label: () -> Content) {
        self.songs = songs
        self.label = label()
    }

    var body: some View {
        Menu {
            Button { Task { model.newPlaylist = NewPlaylistRequest(songs: await songs()) } } label: {
                Label("New Playlist…", systemImage: "plus")
            }
            .accessibilityIdentifier("menu.newPlaylist")
            let lists = model.playlists.places.compactMap { model.playlists[$0.at] }.filter(\.isOwnPlaylist)
            if !lists.isEmpty {
                Divider()
                ForEach(lists) { p in
                    Button(p.title) {
                        model.ask { core in
                            try await core.addSongs(playlist: p.id, songs: await songs())
                            Haptic.done.play()
                            model.show("Added to “\(p.title)”")
                        }
                    }
                }
            }
        } label: {
            label
        }
    }
}

extension AddToPlaylistMenu where Content == Label<Text, Image> {
    init(songs: @escaping () async -> SongList) {
        self.init(songs: songs) { Label("Add to Playlist", systemImage: "text.badge.plus") }
    }
}

/// Under your playlist's header: where else it's kept, and how much of it each has.
struct PlaylistCopiesRow: View {
    let copies: [PlaylistCopy]

    var body: some View {
        HStack(spacing: 6) {
            chip(symbol: "checkmark.icloud", text: "aza", tint: .primary.opacity(0.7))
            ForEach(copies.filter(\.on), id: \.service) { c in
                let missing = c.found < c.total
                chip(
                    symbol: c.problem != nil ? "exclamationmark.triangle" : c.syncing ? "arrow.triangle.2.circlepath" : missing ? "circle.dashed" : "checkmark",
                    text: missing && c.problem == nil ? "\(c.service.title) \(c.found)/\(c.total)" : c.service.title,
                    tint: c.problem != nil ? Color.red : .primary.opacity(0.7)
                )
                .help(c.problem ?? (missing ? "\(c.total - c.found) songs aren’t on \(c.service.title)" : "The same on \(c.service.title)"))
                .symbolEffect(.rotate, isActive: c.syncing)
            }
        }
        .accessibilityElement(children: .combine)
        .accessibilityIdentifier("playlist.copies")
    }

    private func chip(symbol: String, text: String, tint: Color) -> some View {
        Label(text, systemImage: symbol)
            .type(.note)
            .monospacedDigit()
            .foregroundStyle(tint)
            .padding(.horizontal, 8)
            .padding(.vertical, 4)
            .background(.quaternary.opacity(0.6), in: .capsule)
    }
}

/// Your playlist's "…": rename, where else it's kept, delete.
struct OwnPlaylistMenu: View {
    let item: Item
    let copies: [PlaylistCopy]
    var deleted: () -> Void
    @Environment(AppModel.self) private var model
    @State private var renaming = false
    @State private var confirmDelete = false

    var body: some View {
        Menu {
            Button { renaming = true } label: { Label("Rename", systemImage: "pencil") }
            Section("Also keep on") {
                ForEach(copies, id: \.service) { c in
                    let connected = model.connected(c.service)
                    Toggle(isOn: Binding(get: { c.on }, set: { on in model.ask { await $0.setCopyOn(playlist: item.id, service: c.service, on: on) } })) {
                        Text(c.service.title)
                        if !connected { Text(c.service == .soundCloud ? "Not signed in" : "Not connected") }
                        else if c.on, c.found < c.total { Text("\(c.found) of \(c.total) songs found") }
                    }
                    .disabled(!c.on && !connected)
                }
            }
            Divider()
            Button(role: .destructive) { confirmDelete = true } label: { Label("Delete Playlist", systemImage: "trash") }
        } label: {
            #if os(iOS)
            Image(systemName: "ellipsis")
            #else
            Image(systemName: "ellipsis").type(.body).imageScale(.large).cell(.trailing)
            #endif
        }
        .menuIndicator(.hidden)
        #if os(macOS)
        .buttonStyle(.plain)
        #endif
        .accessibilityLabel("More")
        .accessibilityIdentifier("playlist.more")
        .sheet(isPresented: $renaming) { RenameSheet(name: item.title) { name in model.ask { await $0.rename(playlist: item.id, name: name) } } }
        .asks($confirmDelete, Setting.Question("Delete “\(item.title)”?", "Copies on Spotify and SoundCloud stay.", yes: "Delete playlist")) {
            model.ask { await $0.delete(playlist: item.id) }
            deleted()
        }
    }
}

/// Another name for a playlist.
private struct RenameSheet: View {
    @State var name: String
    let rename: (String) -> Void
    @Environment(\.dismiss) private var dismiss
    @FocusState private var typing: Bool

    private var ready: Bool { !name.trimmingCharacters(in: .whitespaces).isEmpty }

    var body: some View {
        VStack(spacing: Measure.gap) {
            Card { Field("Name", text: $name).focused($typing).onSubmit(done).accessibilityIdentifier("rename.name") }
            Press("Rename", action: done).disabled(!ready).accessibilityIdentifier("rename.done")
        }
        .padding(Measure.edge)
        .padding(.top, Space.x8)
        .frame(maxWidth: Measure.page)
        .background(Color.sheet)
        #if os(iOS)
        .presentationDetents([.height(240)])
        #else
        .frame(width: 420)
        #endif
        .onAppear { typing = true }
    }

    private func done() {
        guard ready else { return }
        rename(name)
        dismiss()
    }
}

extension AppModel {
    /// Signed in to `service`, so a playlist can be kept there.
    func connected(_ service: Service) -> Bool {
        switch service {
        case .files: true
        case .spotify: account.spotifyWeb
        case .soundCloud: account.soundcloudUser != nil
        }
    }
}

/// The system clipboard's text, on either platform.
enum Clipboard {
    static var string: String? {
        #if os(macOS)
        NSPasteboard.general.string(forType: .string)
        #else
        UIPasteboard.general.hasStrings ? UIPasteboard.general.string : nil
        #endif
    }
}

/// Library → Playlists' +: a new playlist, or one from a link.
struct NewPlaylistMenu: View {
    @Environment(AppModel.self) private var model

    var body: some View {
        Menu {
            Button("New Playlist…", systemImage: "plus") { model.newPlaylist = NewPlaylistRequest() }
                .accessibilityIdentifier("library.newPlaylist.blank")
            Button("Import from Link…", systemImage: "link") { model.newPlaylist = NewPlaylistRequest(importing: true) }
                .accessibilityIdentifier("library.newPlaylist.import")
        } label: {
            Label("New Playlist", systemImage: "plus")
        }
        .accessibilityIdentifier("library.newPlaylist")
    }
}
