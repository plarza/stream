<p align="center"><img src="docs/icon.png" width="112" height="112" alt="Stream"></p>

<h1 align="center">Stream</h1>

<p align="center">A music player for iPhone and Mac: your Spotify library and your own files.</p>

<p align="center"><img src="docs/showcase.webp" alt="An album on the Mac, and Home and Now Playing on iPhone"></p>

Spotify, SoundCloud and your own FLAC, ALAC, MP3 and other files play through one pipeline, so a
playlist, an album or a search can mix them. Pin albums to Home, read synced lyrics, download for
offline and pick up on another device where you left off. Signed in with aza, your settings,
pins, history and playlists follow you, and your own files stream from the Stream node.
Spotify needs Premium and your own Spotify developer app.

## Run

```sh
scripts/build-core.sh
xcodegen generate && open Stream.xcodeproj
scripts/deploy.sh                          # this Mac
scripts/testflight.sh                      # iPhone build to TestFlight
python3 -I scripts/demo.py --screenshots   # the screenshots above
```

For Spotify, make an app at developer.spotify.com with the redirect URI
`http://127.0.0.1:8989/login` and paste its Client ID in Profile.

## How a song gets to the speaker

1. **Find.** The [Rust core](core/) keeps one library in SQLite: Spotify, SoundCloud and your
   music folders, read in place. A song on several services plays from its best copy.
2. **Decode.** Every source decodes in Rust into a ring buffer that an `AVAudioSourceNode` pulls
   from, gapless, with ReplayGain or Spotify's normalization.
3. **Show.** [`Shared/`](Shared/) is SwiftUI for both apps. The core's UniFFI bindings
   (`StreamBindings`) run off the main actor.
4. **Sync.** Signed in with aza, settings, pins, history and playlists sync as
   `stream.aza.network`. Files go by hash to the [Stream node](node/), never transcoded.

What Stream leaves out, and why, is in [SPEC.md](SPEC.md).

## Build and test

Needs Xcode 27, Rust, uv, XcodeGen and CMake.

```sh
scripts/test.sh core    # the core, in about a second: put most tests here
scripts/test.sh         # the core, then UI smoke tests against a fake Spotify
scripts/bench.sh out.json   # the Mac app's idle and playing CPU, about three minutes
scripts/release-mac.sh  # signed, notarized Mac release
```
