<p align="center"><img src="docs/icon.png" width="112" height="112" alt="Stream"></p>

<h1 align="center">Stream</h1>

<p align="center">A music player for iPhone and Mac: your Spotify library and your own files.</p>

<p align="center"><img src="docs/showcase.webp" alt="An album on the Mac, and the library and the player on iPhone"></p>

Spotify, SoundCloud and your own FLAC, ALAC, MP3 and other files play through one pipeline, so a
playlist, an album or a search can mix them. Pin albums, read synced lyrics and find a
song by a line of them, follow artists and see what they bring out, download for offline and pick up on
another device where you left off. Signed in with aza, your settings,
pins, history, playlists and your own files follow you.
Spotify needs Premium and your own Spotify developer app.

## Run

```sh
./deps.sh
xcodegen generate && open Stream.xcodeproj
scripts/deploy.sh                          # this Mac
scripts/testflight.sh                      # iPhone build to TestFlight: only when Aiden asks for it
```

For Spotify, make an app at developer.spotify.com with the redirect URI
`http://127.0.0.1:8989/login` and paste its Client ID in Settings, on Spotify’s page.

## How a song gets to the speaker

1. **Find.** The [core](core/), in C, keeps one library in SQLite: Spotify, SoundCloud and your
   music folders, read in place. A song on several services plays from its best copy.
2. **Decode.** One decoder for every source fills an eleven-second ring that the audio device
   empties: on the beat from one song into the next, gapless on the frame within an album, at the quality the file has, with ReplayGain or Spotify's
   normalization. It wakes the processor a few times a second.
3. **Show.** [`ui/`](ui/) draws both apps in C, on the engine in aza/ui: one Metal layer, and nothing
   runs while nothing moves.
4. **Touch.** Drag through a song and hear what is under the finger; turn its record and it sounds as it is turned. The whole
   song is listened to in some 40 milliseconds, and stands on its line and in the record's grooves.
5. **Sync.** Signed in with aza, settings, pins, history, playlists and the files themselves are
   the same on every device, encrypted, never transcoded.

What Stream leaves out, and why, is in [SPEC.md](SPEC.md).

## Build and test

Needs Xcode 27 and XcodeGen. The whole app builds in seconds, and a changed line in the core in half of one.

```sh
scripts/test.sh quick      # while working: the core, plain, and the interface; seconds
scripts/test.sh            # everything: the core under the sanitizers too, and the app in the simulator
tests/ui/run.sh shots OUT  # every screen on a made-up library, as pictures; also bench, films, window, play N, web
scripts/release-mac.sh  # signed, notarized Mac release
```
