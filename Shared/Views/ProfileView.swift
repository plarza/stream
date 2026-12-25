import StreamBindings
import AzaUI
import SwiftUI

/// Your account, Services (your music, Spotify, SoundCloud and Last.fm, each with its own page,
/// where it's switched off), playback, then Appearance.
struct ProfileView: View {
    @Environment(AppModel.self) private var model
    @State private var clientId = ""
    @State private var lastfmKey = ""
    @State private var lastfmSecret = ""
    @State private var soundCloudSignIn = false
    @State private var path: [SettingsPage] = []
    @Environment(Account.self) private var aza
    @State private var refreshing = false
    #if os(macOS)
    @State private var folders: [String] = []
    @State private var downloadsFolder = ""
    #endif

    var body: some View {
        let settings = Binding(get: { model.preferences }, set: { model.setPreferences($0) })
        NavigationStack(path: $path) {
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    AccountRow().padding(.top, 8)
                    heading("Services")
                    ServicesList()
                    SettingsCard("Playback") {
                        Toggle("Normalize loudness", isOn: settings.normalization)
                        Toggle("Autoplay similar songs", isOn: settings.autoplay)
                            .accessibilityIdentifier("settings.autoplay")
                    }
                    #if os(macOS)
                    downloads
                    #endif
                    heading("Appearance")
                    AppearanceSection()
                }
                .padding(.horizontal, 20)
                .padding(.bottom, 30)
            }
            .onChange(of: model.settingsPage) {
                if let page = model.settingsPage { path = [page]; model.settingsPage = nil }
            }
            .navigationDestination(for: SettingsPage.self) { page in
                ServicePage(page: page) {
                    switch page {
                    case .service(.files): filesPage
                    case .service(.spotify): spotify
                    case .service(.soundCloud): soundCloud
                    case .lastfm: lastfm
                    }
                }
            }
            .sheet(isPresented: $soundCloudSignIn) { SoundCloudSignInSheet() }
            .navigationTitle("Profile")
            #if os(iOS)
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .confirmationAction) {
                    Button("Done", systemImage: "checkmark") { model.showSettings = false }
                }
            }
            #endif
        }
        #if os(macOS)
        // Settings' own switches, not checkboxes, at the end of the row.
        .toggleStyle(TrailingSwitch())
        #endif
        .onAppear {
            if let page = model.settingsPage { path = [page]; model.settingsPage = nil }
            clientId = model.account.spotifyClientId ?? ""
            model.filesChanged()
        }
        #if os(macOS)
        .task {
            let f = await model.core.folders()
            (folders, downloadsFolder) = (f.music, f.downloads)
        }
        #endif
    }

    /// Whether a service is on: off, it stays signed in but leaves search, Library and playback.
    private func use(_ s: Service) -> some View {
        Toggle("Use \(s.title)", isOn: Binding(
            get: { !model.preferences.servicesOff.contains(s) },
            set: { on in
                var p = model.preferences
                p.servicesOff.removeAll { $0 == s }
                if !on { p.servicesOff.append(s) }
                model.setPreferences(p)
            }))
            .accessibilityIdentifier("settings.use.\(s.title)")
    }

    /// Your own music: the Mac's folders, and what your account has of it.
    @ViewBuilder
    private var filesPage: some View {
        #if os(macOS)
        musicFolders
        #endif
        filesSection
    }

    private var soundCloud: some View {
        SettingsCard("Account") {
            use(.soundCloud)
            if let user = model.account.soundcloudUser {
                LabeledContent("Account", value: user)
                    .accessibilityIdentifier("settings.soundcloud.account")
                Button("Sign out", role: .destructive) { model.ask { await $0.soundcloudSignOut() } }
                    .accessibilityIdentifier("settings.soundcloud.signOut")
            } else {
                Button("Sign in to SoundCloud") { soundCloudSignIn = true }
                    .accessibilityIdentifier("settings.soundcloud.signIn")
            }
        }
    }

    /// The same on iPhone and Mac: everything shown comes from the core's sign-in step.
    private var spotify: some View {
        let a = model.account
        let done = a.spotifyWeb && a.spotifyPlayback
        return SettingsCard("Account") {
            if a.spotifyWeb { use(.spotify) }
            if a.spotifyWeb {
                LabeledContent("Account", value: a.spotifyUser ?? "Signed in")
                    .accessibilityIdentifier("settings.spotify.account")
                LabeledContent("Plan", value: a.spotifyPremium ? "Premium" : "Free (playback needs Premium)")
            } else {
                TextField("Client ID", text: $clientId)
                    .autocorrectionDisabled()
                    #if os(iOS)
                    .textInputAutocapitalization(.never)
                    #endif
                    .font(.body.monospaced())
                    .onSubmit { model.ask { await $0.setSpotifyClientId(id: clientId) } }
                    .disabled(model.signingIn)
                    .accessibilityIdentifier("settings.spotify.clientId")
            }
            if !done || model.signingIn {
                signInSteps(a)
                signInButton(a)
            } else {
                LabeledContent("Playback", value: "Connected")
                    .accessibilityIdentifier("settings.spotify.playback")
                Button {
                    refreshing = true
                    Task {
                        await model.refreshSpotify()
                        refreshing = false
                        model.show("Library up to date")
                    }
                } label: {
                    HStack(spacing: 8) {
                        Text("Refresh library")
                        if refreshing { ProgressView().controlSize(.small) }
                    }
                }
                .disabled(refreshing)
                Button("Sign out", role: .destructive) { model.ask { await $0.spotifySignOut() } }
                    .accessibilityIdentifier("settings.spotify.signOut")
            }
        } footer: {
            if !a.spotifyWeb {
                Text("developer.spotify.com app · redirect http://127.0.0.1:8989/login · Web API on · Premium for playback")
            }
        }
    }

    /// Two approvals and a connection, each marked as it goes.
    @ViewBuilder
    private func signInSteps(_ a: AccountState) -> some View {
        let step: Int = switch a.signIn {
        case let .approving(s): Int(s)
        case .connecting: 3
        default: 0
        }
        stepRow("Spotify account", done: a.spotifyWeb, active: step == 1, hint: "Approve in the Spotify sheet")
        stepRow("Playback", done: a.spotifyPlayback, active: step == 2 || step == 3,
                hint: step == 3 ? "Connecting to Spotify" : "Approve in the Spotify sheet")
        if case let .failed(message) = a.signIn {
            Label(message, systemImage: "exclamationmark.triangle.fill")
                .foregroundStyle(.red)
                .font(.callout)
                .accessibilityElement(children: .ignore)
                .accessibilityLabel(message)
                .accessibilityIdentifier("settings.spotify.error")
        }
    }

    private func stepRow(_ title: String, done: Bool, active: Bool, hint: String) -> some View {
        HStack(spacing: 10) {
            ZStack {
                if done {
                    Image(systemName: "checkmark.circle.fill").foregroundStyle(.green)
                } else if active {
                    ProgressView().controlSize(.small)
                } else {
                    Image(systemName: "circle").foregroundStyle(.tertiary)
                }
            }
            .frame(width: 22)
            VStack(alignment: .leading, spacing: 1) {
                Text(title)
                if active && !done {
                    Text(hint).font(.caption).foregroundStyle(.secondary)
                }
            }
            Spacer(minLength: 0)
        }
        .animation(.snappy, value: done)
        .animation(.snappy, value: active)
        .accessibilityElement(children: .combine)
        .accessibilityValue(done ? "done" : active ? hint : "to do")
        .accessibilityIdentifier("settings.spotify.step.\(title)")
    }

    @ViewBuilder
    private func signInButton(_ a: AccountState) -> some View {
        if model.signingIn {
            Button("Cancel", role: .cancel) { model.core.spotifyCancel() }
                .accessibilityIdentifier("settings.spotify.cancel")
        } else {
            let failed = if case .failed = a.signIn { true } else { false }
            Button(failed ? "Try again" : a.spotifyWeb ? "Connect playback" : "Sign in with Spotify") {
                model.signInToSpotify(clientID: a.spotifyWeb ? nil : clientId)
            }
            .disabled(!a.spotifyWeb && clientId.trimmingCharacters(in: .whitespaces).isEmpty)
            .accessibilityIdentifier("settings.spotify.signIn")
        }
    }

    private var lastfm: some View {
        SettingsCard("Account") {
            if let user = model.account.lastfmUser {
                Toggle("Scrobble to Last.fm", isOn: Binding(get: { model.preferences.scrobbling }, set: { on in
                    var p = model.preferences
                    p.scrobbling = on
                    model.setPreferences(p)
                }))
                    .accessibilityIdentifier("settings.lastfm.scrobble")
                LabeledContent("Account", value: user)
                Button("Sign out", role: .destructive) { model.ask { await $0.lastfmSignOut() } }
            } else {
                if !model.account.lastfmKey {
                    TextField("API key", text: $lastfmKey).font(.body.monospaced()).autocorrectionDisabled()
                    SecureField("Shared secret", text: $lastfmSecret).font(.body.monospaced())
                }
                Button("Sign in to Last.fm") {
                    let (key, secret) = (lastfmKey, lastfmSecret)
                    model.ask { core in
                        if !key.isEmpty { await core.setLastfmKey(key: key, secret: secret) }
                        try await core.lastfmSignIn()
                    }
                }
                .disabled(!model.account.lastfmKey && (lastfmKey.isEmpty || lastfmSecret.isEmpty))
            }
        }
    }

    /// Your own music in your account: how much room it takes, what's still going up, and the
    /// songs here from your other devices.
    private var filesSection: some View {
        SettingsCard("In your account") {
            if aza.profile == nil {
                Text("Sign in with aza to have it on all your devices")
                    .foregroundStyle(.secondary)
            } else if let f = model.files {
                LabeledContent("Storage") { Text(Format.bytes(f.used)).monospacedDigit() }
                    .accessibilityIdentifier("node.storage")
                if f.full {
                    VStack(alignment: .leading, spacing: 4) {
                        Label("Your account is full", systemImage: "exclamationmark.icloud").foregroundStyle(.red)
                        Text("\(f.toSend == 1 ? "1 song (\(Format.bytes(f.bytesToSend))) is" : "\(f.toSend) songs (\(Format.bytes(f.bytesToSend))) are") only on this device. Nothing is lost: \(f.toSend == 1 ? "it stays" : "they stay") here and \(f.toSend == 1 ? "plays" : "play") as before.")
                            .font(.footnote).foregroundStyle(.primary.opacity(0.6))
                    }
                    .accessibilityElement(children: .combine)
                    .accessibilityIdentifier("node.full")
                } else if f.toSend > 0 {
                    let bytes = f.used + f.bytesToSend
                    ProgressView(value: Double(f.used), total: Double(max(1, bytes))) {
                        Text("Uploading \(f.toSend) \(f.toSend == 1 ? "song" : "songs")")
                    } currentValueLabel: {
                        Text("\(Format.bytes(f.used)) of \(Format.bytes(bytes))").monospacedDigit()
                    }
                }
                if !f.lost.isEmpty {
                    VStack(alignment: .leading, spacing: 4) {
                        Text(f.lost.count == 1 ? "1 song wasn’t sent: its file is gone" : "\(f.lost.count) songs weren’t sent: their files are gone")
                        Text(f.lost.prefix(8).joined(separator: "\n") + (f.lost.count > 8 ? "\nand \(f.lost.count - 8) more" : ""))
                            .font(.footnote).foregroundStyle(.primary.opacity(0.6))
                    }
                    .accessibilityIdentifier("node.lost")
                }
                if f.songs > 0 {
                    LabeledContent("From your other devices") {
                        Text(f.downloaded > 0 ? "\(f.songs) songs, \(f.downloaded) downloaded" : "\(f.songs) songs")
                            .monospacedDigit()
                    }
                }
                if let p = f.problem { Text(p).font(.footnote).foregroundStyle(.red) }
            } else {
                HStack(spacing: 8) {
                    ProgressView().controlSize(.small)
                    Text("Connecting").foregroundStyle(.secondary)
                }
            }
        }
    }

    #if os(macOS)
    /// Where downloaded Uploads are saved, and a folder picker to move them.
    private var downloads: some View {
        SettingsCard("Downloads") {
            HStack {
                Label((downloadsFolder as NSString).abbreviatingWithTildeInPath, systemImage: "folder")
                    .lineLimit(1)
                    .truncationMode(.middle)
                Spacer()
                Button("Show in Finder") {
                    let url = URL(fileURLWithPath: downloadsFolder, isDirectory: true)
                    try? FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
                    NSWorkspace.shared.activateFileViewerSelecting([url])
                }
            }
            Button("Change Folder…") {
                let panel = NSOpenPanel()
                panel.canChooseDirectories = true
                panel.canChooseFiles = false
                panel.canCreateDirectories = true
                panel.directoryURL = URL(fileURLWithPath: downloadsFolder).deletingLastPathComponent()
                panel.prompt = "Choose"
                if panel.runModal() == .OK, let url = panel.url, url.path != downloadsFolder {
                    downloadsFolder = url.path
                    model.ask { await $0.setDownloadsFolder(folder: url.path) }
                }
            }
            .accessibilityIdentifier("settings.downloadsFolder")
        }
    }

    private func watch(_ folders: [String]) {
        model.ask { await $0.setMusicFolders(folders: folders) }
        FolderWatcher.shared.watch(folders)
    }

    private var musicFolders: some View {
        SettingsCard("Music folders") {
            ForEach(folders, id: \.self) { f in
                HStack {
                    Label(f, systemImage: "folder")
                    Spacer()
                    Button(role: .destructive) {
                        folders.removeAll { $0 == f }
                        watch(folders)
                    } label: { Image(systemName: "minus.circle") }
                        .buttonStyle(.borderless)
                }
            }
            Button("Add Folder…") {
                let panel = NSOpenPanel()
                panel.canChooseDirectories = true
                panel.canChooseFiles = false
                panel.allowsMultipleSelection = true
                if panel.runModal() == .OK {
                    folders.append(contentsOf: panel.urls.map(\.path).filter { !folders.contains($0) })
                    watch(folders)
                }
            }
        }
    }
    #endif

    private func heading(_ text: String) -> some View {
        Text(text)
            .font(.title3.weight(.bold))
            .padding(.leading, 4)
            .padding(.top, 28)
            .padding(.bottom, 8)
            .accessibilityAddTraits(.isHeader)
    }
}

/// A titled glass card of settings, with an optional note below.
private struct SettingsCard<Content: View, Footer: View>: View {
    let title: String
    @ViewBuilder let content: Content
    @ViewBuilder let footer: Footer

    init(_ title: String, @ViewBuilder content: () -> Content, @ViewBuilder footer: () -> Footer) {
        self.title = title
        self.content = content()
        self.footer = footer()
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(title)
                .font(.title3.weight(.bold))
                .padding(.leading, 4)
                .padding(.top, 20)
                .accessibilityAddTraits(.isHeader)
            // A row each, divided as Settings' own groups are.
            Group(subviews: content) { rows in
                VStack(alignment: .leading, spacing: 0) {
                    ForEach(rows) { row in
                        if row.id != rows.first?.id {
                            Divider().padding(.leading, 16)
                        }
                        row
                            .padding(.horizontal, 16)
                            .padding(.vertical, 12)
                            .frame(maxWidth: .infinity, minHeight: 48, alignment: .leading)
                    }
                }
            }
            .buttonStyle(.borderless)
            .padding(.vertical, 2)
            .frame(maxWidth: .infinity, alignment: .leading)
            .glassEffect(.regular, in: .rect(cornerRadius: 24))
            footer
                .font(.footnote)
                .foregroundStyle(.secondary)
                .padding(.horizontal, 4)
        }
    }
}

extension SettingsCard where Footer == EmptyView {
    init(_ title: String, @ViewBuilder content: () -> Content) {
        self.init(title, content: content) { EmptyView() }
    }
}

#if os(macOS)
/// A switch at the end of its row, as in System Settings.
private struct TrailingSwitch: ToggleStyle {
    func makeBody(configuration: Configuration) -> some View {
        HStack {
            configuration.label
            Spacer(minLength: 12)
            Toggle("", isOn: configuration.$isOn)
                .labelsHidden()
                .toggleStyle(.switch)
                .controlSize(.small)
        }
    }
}
#endif
