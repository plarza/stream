# The core

Stream without its screens, in C: the player, the library, search, the services, playlists, downloads, lyrics and what
your devices share. `stream_core.h` is all an app sees of it, and says how it's used.

- `app`: the library, lists and pages as snapshots, search, playlists, downloads, settings, accounts.
- `sound`: files to the ear. Ogg Vorbis, FLAC and MP3 are decoded here, the rest by the system; the queue, the player,
  the resampler, the ring the audio device empties.
- `services`: Spotify's Web API and streaming servers, SoundCloud, Last.fm, LRCLIB.
- `../.deps/protocol/c`: what every app's core stands on: text, JSON, HTTP, threads, the store, sync, the aza account.

Nothing but what macOS and iOS bring: SQLite, zlib, ICU, NSURLSession, Network, AudioToolbox, Security.

## Building

The app compiles these files itself (`project.yml`), and protocol's through the package at `.deps/kit/protocol`, which is
also AzaUI's `AzaKit`. There is nothing to run before it but `deps.sh`.

By itself: `make`, with `../../protocol/c` where that checkout is, else `.deps`. `make -j4 test` runs the tests side by
side, and again with `SAN=address,undefined` and `SAN=thread`; `../scripts/test.sh core` does all three at once. While
several people write, each builds a part for themselves: `make run-services WHO=me PARTS=services AZA_PARTS=`.

## Held against the Rust

`oracle` holds small Rust programs that ask the core before this one for its answers; what they said is kept in `tests`, so
running those needs no Rust. `bench/run.sh <data folder>` runs both under the same scenes, on a copy.
