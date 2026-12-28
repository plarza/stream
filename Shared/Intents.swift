import AppIntents

/// Siri and Shortcuts, which may start the app for it: they wait until the library is open.
private extension AppModel {
    static func core() async throws -> Core {
        await shared.opened()
        guard let core = shared.core else { throw Refused(message: shared.cannotOpen ?? "Stream couldn’t open its library") }
        return core
    }

    static func pins() async throws -> [PinEntity] {
        look(stream_home(try await core())) { home in
            (0..<Int(home.pins.count)).map { home.pins.items![$0] }.map { PinEntity(id: String(cString: stream_text($0.id)), title: String(cString: $0.title)) }
        } ?? []
    }
}

struct PlayPauseIntent: AudioPlaybackIntent {
    static let title: LocalizedStringResource = "Play or Pause"
    @MainActor func perform() async throws -> some IntentResult {
        _ = try await AppModel.core()
        AppModel.shared.toggle()
        return .result()
    }
}

/// Two, not one that does the other: Siri has paused the song already by the time it asks for either.
struct PauseIntent: AudioPlaybackIntent {
    static let title: LocalizedStringResource = "Pause"
    @MainActor func perform() async throws -> some IntentResult {
        _ = try await AppModel.core()
        AppModel.shared.pause()
        return .result()
    }
}

struct ResumeIntent: AudioPlaybackIntent {
    static let title: LocalizedStringResource = "Resume"
    @MainActor func perform() async throws -> some IntentResult {
        _ = try await AppModel.core()
        AppModel.shared.resume()
        return .result()
    }
}

struct NextTrackIntent: AppIntent {
    static let title: LocalizedStringResource = "Next Song"
    @MainActor func perform() async throws -> some IntentResult {
        stream_next(try await AppModel.core())
        return .result()
    }
}

struct PreviousTrackIntent: AppIntent {
    static let title: LocalizedStringResource = "Previous Song"
    @MainActor func perform() async throws -> some IntentResult {
        stream_previous(try await AppModel.core())
        return .result()
    }
}

/// Pinned albums, artists, playlists and songs, for "Play <pin>".
struct PinEntity: AppEntity {
    static let typeDisplayRepresentation: TypeDisplayRepresentation = "Pinned Item"
    static let defaultQuery = PinQuery()
    let id: String
    let title: String
    var displayRepresentation: DisplayRepresentation { DisplayRepresentation(title: "\(title)") }
}

struct PinQuery: EntityStringQuery {
    @MainActor func entities(for identifiers: [String]) async throws -> [PinEntity] {
        try await AppModel.pins().filter { identifiers.contains($0.id) }
    }

    @MainActor func entities(matching string: String) async throws -> [PinEntity] {
        try await AppModel.pins().filter { $0.title.localizedCaseInsensitiveContains(string) }
    }

    @MainActor func suggestedEntities() async throws -> [PinEntity] {
        try await AppModel.pins()
    }
}

struct PlayPinIntent: AudioPlaybackIntent {
    static let title: LocalizedStringResource = "Play Pinned Item"
    @Parameter(title: "Item") var pin: PinEntity

    @MainActor func perform() async throws -> some IntentResult {
        let core = try await AppModel.core()
        try await answer(core) { stream_play_item(core, stream_id(pin.id), false, $0, $1) }
        return .result()
    }
}

struct StreamShortcuts: AppShortcutsProvider {
    static var appShortcuts: [AppShortcut] {
        AppShortcut(intent: PlayPinIntent(), phrases: ["Play \(\.$pin) in \(.applicationName)"], shortTitle: "Play Pinned", systemImageName: "pin.fill")
        AppShortcut(intent: PauseIntent(), phrases: ["Pause \(.applicationName)"], shortTitle: "Pause", systemImageName: "pause.fill")
        AppShortcut(intent: ResumeIntent(), phrases: ["Resume \(.applicationName)"], shortTitle: "Resume", systemImageName: "play.fill")
        AppShortcut(intent: NextTrackIntent(), phrases: ["Skip song in \(.applicationName)"], shortTitle: "Next Song", systemImageName: "forward.fill")
    }
}
