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

By itself: `make`, with `../../protocol/c` where that checkout is, else `.deps`. `make -j4 test` runs the tests,
and again with `SAN=address,undefined` and `SAN=thread`; `../scripts/test.sh core` runs each test of all three as a process
of its own, as many at once as there is room for (`tests/run.c`). While
several people write, each builds a part for themselves: `make run-services WHO=me PARTS=services AZA_PARTS=`.

## Held against the Rust

This replaced a core in Rust, and was held against it until the end: codecs to the sample, crypto and protocol to the byte, sync merges on random histories, and devices of both kinds on one account at a real node. What the Rust answered is kept in `tests`. The programs that asked it are in git, before the commit that took the Rust out.

## What it costs

On an M5, 28 December 2026, against the Rust core. `bench/run.sh <data folder>` on a copy of a library of 4,193 songs, playing FLAC; the
builds with 8 jobs.

| | Rust | C |
|---|---|---|
| Open | 13 ms | 9.5 ms |
| To the first screen | 15.4 ms | 9.5 ms |
| A list not read before | 0.02 ms | 0.02 ms |
| Search, a key, of what is saved | 0.058 ms | 0.053 ms |
| Search, a key, of every song in a list (worst) | not there | 0.27 ms (2.7) |
| Processor while playing | 0.37–0.48% | 0.22–0.33% |
| Memory while playing | 10.5 MB | 12.7 MB |
| Full build | 43 s | 2.8 s |
| After one line changed | 11.3 s | 0.44 s |

With 100,000 songs a key of a search takes 1.5 ms (1.8 at worst) and its index 14 MB; the whole list is there in 96 ms.
Of the sound: FLAC, MP3 and Vorbis decode 1.1 to 1.8 times as fast as before, Opus at 0.6 and AAC at 0.9 of it.
