import ImageIO
import MediaPlayer

#if os(iOS)
import UIKit
#else
import AppKit
#endif

/// Lock screen, Control Center, media keys, AirPlay and headphone buttons.
@MainActor
final class NowPlayingCenter {
    private var artworkFor: StreamId = 0

    func attach(model: AppModel) {
        let c = MPRemoteCommandCenter.shared()
        let on = { (command: MPRemoteCommand, does: @escaping @MainActor (Core, MPRemoteCommandEvent) -> Void) in
            _ = command.addTarget { event in
                nonisolated(unsafe) let event = event
                return MainActor.assumeIsolated {
                    guard let core = model.core else { return .noActionableNowPlayingItem }
                    does(core, event)
                    return .success
                }
            }
        }
        on(c.playCommand) { core, _ in stream_resume(core) }
        on(c.pauseCommand) { core, _ in stream_pause(core) }
        on(c.togglePlayPauseCommand) { core, _ in stream_toggle(core) }
        on(c.nextTrackCommand) { core, _ in stream_next(core) }
        on(c.previousTrackCommand) { core, _ in stream_previous(core) }
        on(c.changePlaybackPositionCommand) { core, event in
            if let e = event as? MPChangePlaybackPositionCommandEvent { stream_seek(core, UInt32(max(0, e.positionTime) * 1000)) }
        }
    }

    func update(_ now: Playing) {
        let center = MPNowPlayingInfoCenter.default()
        guard now.id != 0 else {
            artworkFor = 0
            center.nowPlayingInfo = nil
            #if os(macOS)
            center.playbackState = .stopped
            #endif
            return
        }
        var info = center.nowPlayingInfo ?? [:]
        info[MPMediaItemPropertyTitle] = now.title
        info[MPMediaItemPropertyArtist] = now.artist
        info[MPMediaItemPropertyAlbumTitle] = now.album
        info[MPMediaItemPropertyPlaybackDuration] = now.seconds
        info[MPNowPlayingInfoPropertyElapsedPlaybackTime] = now.at
        info[MPNowPlayingInfoPropertyPlaybackRate] = now.isPlaying ? 1.0 : 0.0
        if artworkFor != now.id {
            artworkFor = now.id
            info[MPMediaItemPropertyArtwork] = nil
            show(now)
        }
        center.nowPlayingInfo = info
        // The Mac's only: iOS takes play/pause from the audio session and the playback rate, and logs an entitlement
        // error when an app sets this.
        #if os(macOS)
        center.playbackState = now.isPlaying ? .playing : .paused
        #endif
    }

    private func show(_ now: Playing) {
        Task {
            guard let cover = await Self.cover(now.art), artworkFor == now.id else { return }
            MPNowPlayingInfoCenter.default().nowPlayingInfo?[MPMediaItemPropertyArtwork] = Self.artwork(cover)
        }
    }

    /// What is on a song's cover, wherever that is.
    static func cover(_ art: String?) async -> CGImage? {
        guard let art, let core = AppModel.shared.core else { return nil }
        let folder = look(stream_folders(core)) { String(cString: $0.covers) } ?? ""
        guard let place = art.hasPrefix("http") ? URL(string: art) : URL(filePath: folder).appending(path: art) else { return nil }
        return await cover(place)
    }

    /// Decoded at the size the lock screen shows it.
    @concurrent nonisolated private static func cover(_ place: URL) async -> CGImage? {
        let data = place.isFileURL ? try? Data(contentsOf: place) : try? await URLSession.shared.data(from: place).0
        guard let data, let source = CGImageSourceCreateWithData(data as CFData, nil) else { return nil }
        let how = [kCGImageSourceCreateThumbnailFromImageAlways: true, kCGImageSourceThumbnailMaxPixelSize: 1024, kCGImageSourceShouldCacheImmediately: true] as [CFString: Any]
        return CGImageSourceCreateThumbnailAtIndex(source, 0, how as CFDictionary)
    }

    /// MediaPlayer calls the image closure on its own queue, so it can't be made on the main actor.
    nonisolated private static func artwork(_ cover: CGImage) -> MPMediaItemArtwork {
        #if os(iOS)
        let image = UIImage(cgImage: cover)
        #else
        let image = NSImage(cgImage: cover, size: NSSize(width: cover.width, height: cover.height))
        #endif
        return MPMediaItemArtwork(boundsSize: image.size) { _ in image }
    }
}
