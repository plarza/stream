# Stream — spec

A personal music player for iPhone and Mac. It plays your Spotify account and your
own audio files as one library, with Liquid Glass design, very low memory use, and
fast startup. Built for one user and sideloaded, never shipped to the App Store
(embedding librespot is against Spotify's terms).

- Name: **Stream** (App Store: azaStream)
- Bundle ID: `network.aza.stream`
- Platforms: iOS 27+, macOS 27+ (Liquid Glass APIs only, no fallbacks)
- Appearance: System (default), Light or Dark in Settings; on the Mac also OLED Dark, pure black behind everything (iPhone's dark mode is already black)
- Mockups: `docs/mockups/*.html` (each chosen option is noted below)

## Architecture

```
SwiftUI app (iOS + macOS, one shared codebase)
  │  UniFFI (async, live lists)            │  C function, on the device's own thread
  ▼                                        ▼
Rust core (`core/`)  ── one library with aza-store, aza-sync and AzaKit in it (`swift/`)
  ├─ player     decoder, ring, queue: the only path from any source to the speaker
  ├─ library    aza-store: one SQLite of everything known here, its word index, live lists
  ├─ files      songs that aren't here: arriving while they play, the cache, downloads
  ├─ shared     aza-sync: settings, pins, History, playlists, what's playing, and the files
  ├─ spotify, soundcloud, lastfm, lyrics    services, each behind its own module
  ├─ search, matching, playlists, pages     one answer out of all of them
  └─ import     what the app before 2.0 kept. Goes once every device has moved
```

- **Swift** owns the UI, the AVAudioSession/AVAudioEngine output, MPNowPlayingInfoCenter and
  remote commands, App Intents (Siri/Shortcuts), Handoff (NSUserActivity), the Mac menu bar
  item, and sign-in browser sheets.
- **Rust** owns everything else.
- **Sound.** Every song is decoded by the same decoder into a lock-free ring of 2^19 stereo `f32`
  frames at the device's rate (11 s at 48 kHz). The device's thread takes them out: no lock, no
  allocation, no system call. The decoder sleeps until the ring is half empty, and what watches the
  clock sleeps until the next thing is due, so playing wakes the processor a few times a second and
  a paused player not at all. The next song is decoded right behind the last, on the frame: encoder
  padding is cut by what the file says about it (iTunSMPB, edit lists, LAME, Opus pre-skip).
- **Spotify is one source among others:** something that gives bytes and a gain
  (`spotify::Session`). Your own files need nothing of it, and playing goes on without it.
- **Lists are live windows.** A screen names a list, an order and what to find; the library finds,
  sorts and counts it, and hands over at most 1,024 rows around what's on screen, then only what
  changed. Nothing is read whole, and nothing polls.
- **Pictures** are AzaMedia's: decoded once, to the size they're shown at, in fixed budgets.

## Spotify

Works the way spotifast does:

1. **Web API grant**: OAuth PKCE using your own Spotify developer app's Client ID (you
   register it once). Used for library, playlists, search, playback control, and
   artist info.
2. **Playback grant**: OAuth PKCE with Spotify's desktop client identity, only the
   `streaming` scope, exchanged for librespot's reusable credentials. These are stored in the
   Keychain. Premium is required.
3. **Session reads**: catalogue reads over the librespot session (no per-app quota) for things
   the Web API restricts: Made For You, other people's playlists, related artists, synced lyrics,
   artist pages.

Sign-in is one button, the same on iPhone and Mac (core `signin.rs`): it does only the steps
still missing (approval 1, approval 2, connecting) and Settings draws each step from the core.
Saved playback credentials are tried before asking again; refused ones are dropped. Every
failure ends as a sentence and a "Try again". On iPhone the playback session presents itself
as macOS (vendored librespot-core, one line): with a desktop client's token, a session that
says "iPhone" is turned away by every access point ("Try another access point").

Rules:

- librespot only. Spotify tops out at OGG Vorbis 320 kbps; no Soloist.
- The app is **not** a Spotify Connect receiver.
- Mixed playlists live **on Spotify**, using `spotify:local:` entries that resolve to your files.
- Made For You, Discover Weekly and Daily Mixes are tucked inside Library → Playlists.
- **Offline:** manual "Download" on a song, album or playlist (its page, or a long-press). Uses
  playable Ogg files in a Spotify subfolder for Spotify songs; Uploads keep their original files,
  under the path they have on the device they came from, into the downloads folder (Mac: Music →
  Stream unless another is picked in Settings → Downloads, which moves them; iPhone: the app's
  data). Music folders skip the downloads folder when scanned. Both land in Library →
  **Downloaded**. On the Mac, right-clicking a song with a file here (your own, or a downloaded
  Upload or Spotify song) offers **Show in Finder**. Existing cache-only Spotify downloads are
  converted after the streaming session connects.
- There are no liked songs: the songs you keep go in your playlists. The **+** beside the song
  playing (Now Playing, and the Mac's player bar) adds it to one of them or a new one. An
  album's + saves it to your Spotify library (Library → Albums).

## SoundCloud

Through soundcloud.com's own web player API (api-v2), with no developer app (core `soundcloud.rs`):

- The web player's public client ID is read from soundcloud.com's scripts and found again when
  SoundCloud turns it over (a 401/403). Search and playback need nothing else.
- Signing in (Settings → Services → SoundCloud) opens soundcloud.com in a private web sheet and
  takes the web player's `oauth_token` cookie. It's checked against `/me`, kept in the Keychain and
  synced in `settings`, so other devices are signed in too. It brings your playlists, and lets Stream keep playlists there.
- Audio is HLS: AAC 160 in fragmented MP4 (or MP3), fetched whole into a 1 GB cache and played
  like a file. Songs SoundCloud only offers encrypted (most major-label releases) play from the
  same song found elsewhere (your files or Spotify, by ISRC or tags, the best sounding) instead.

## Services

Settings → Services lists your music (files and Uploads), Spotify, SoundCloud and Last.fm, each
opening its own page. There's no order to set: when a song is on more than one service, it plays
from its best copy. Your files (here or in your account) and Spotify start about as fast, so the
best sounding wins: any lossless file, then by bitrate, Ogg, AAC and Opus counting a quarter more
than MP3 (Spotify is Ogg 320). A SoundCloud song downloads whole before it plays, so it comes
after them. Search shows such a song once, as its best copy: a SoundCloud song Spotify has too is
Spotify's, even when Spotify's own results left it out (a release with an ISRC is looked for on
Spotify by it, once). A switch turns a service off without
signing out: it leaves search, Library, Home and playback, and Spotify drops its playback
connection. The switches are synced `settings` (`servicesOff`). Last.fm's page signs in and turns
scrobbling on and off.

If the connection to Spotify's servers drops (sleep, a network change, the phone in the
background), the song playing picks up where it got to on a new session, and the next time the
app comes back a dead session is replaced rather than kept.

## Your playlists

New Playlist (Library → Playlists +, or Add to Playlist in any long-press menu) makes a playlist
kept with aza: the `playlists/<id>` item, merged three ways like `pins` with each song its own
entry, and written empty when deleted. Each one can also be kept on Spotify and SoundCloud
(core `playlists.rs`, `matching.rs`):

- A song remembers where it was found on each service and a file's hash, so finding it happens
  once, on whichever device gets there first. Found means the same ISRC, or the title, first
  artist and length agreeing, with the same version (a remix, live take or edit is another song).
  A song not found is looked for again after a week.
- Stream writes the whole list to its copy there (private on both). What was added or taken out
  there since Stream last wrote it comes back first. A copy deleted there stops being kept; turning
  a service off for the playlist leaves the copy there as yours.
- **Import from Link** (Library → Playlists +) takes a Spotify playlist or album link
  (`open.spotify.com/…`, `spotify:…`) or a SoundCloud set (`soundcloud.com/…/sets/…`, short
  `on.soundcloud.com` links too) and makes it one of your playlists, with its name and songs.
  `network-aza-stream://newplaylist?import=<link>` does the same.
- **Mac:** a click on a song plays it without picking it; ⇧-click picks a run from it without
  playing, ⌘-click picks one more, ⌘A all. Only picked songs are tinted. Your own playlist takes
  ⌘V as soon as its page is open, even empty. ⌘C copies the picked songs (as Spotify links or "title — artist" elsewhere), ⌘X cuts them out
  of your own playlist, ⌘V pastes copied songs into one, and Delete takes them out. A right-click
  on a picked song acts on all of them. Playlist sort choices show inline in the sort menu, as on iPhone.
- Copies don't show again in Library. The playlist's page shows where it's kept (aza, Spotify
  12/14…) and its … menu renames, deletes, and picks the services.

## Local files

- **Mac:** watched folders (FSEvents), linked in place and never copied. Formats: FLAC, ALAC,
  AAC/M4A, MP3, Ogg Vorbis, Opus, WAV, AIFF. Tags read with `lofty`. Artwork comes from
  embedded images or `cover.jpg`/`folder.jpg`.
- **iPhone:** has no music folders. It plays the Mac's files from your account (below):
  streamed while they play, or downloaded from an album or playlist to play offline.
- The library is **merged but not deduplicated**: Spotify and local versions show as separate
  items.
- **Uploads** (Library → Uploads) are your own music files, in your account, and the one
  place to find them: its Songs / Albums / Artists pills list them by song, album and artist.
  They're in search, stream when played, and can be downloaded. **Albums** and **Artists** are
  only what you saved and follow on Spotify. **Downloaded** is only what's on this device to
  play offline; the Mac's own folders are Uploads, not downloads.
- Downloads work as Spotify's do. Songs download one at a time from a queue. An album's or
  playlist's download button turns into a ring that fills as its songs arrive (tap to stop),
  with "Downloading 3 of 12 · About 2 min left" under the actions row. Each song row shows a
  filled arrow once it's here, a filling ring while it downloads and a dotted arrow while it
  waits. Library → Downloaded (with a ring beside it while downloading) lists the song
  downloading now and the ones waiting above what's downloaded, and can cancel them.
- Every list of songs (albums, playlists, an artist's popular songs, Uploads,
  Downloaded) sorts from the same ⇅ menu: the list's own order, title, artist, album or length,
  and reversed. The choice is kept per kind of list.
- Artist info comes from Spotify only. An artist that exists only locally gets a plain page.

## aza: what your devices share

Stream signs in with aza (app ID `stream.aza.network`, scopes `sign-in`, `read`, `write`). The
iPhone approves in the aza app on the same phone; the Mac shows a QR code that the aza app scans.

Everything below is a collection of aza-sync's, in the account's own journal, encrypted on your aza
node. Two devices' changes merge by the record and by the field: both stay unless they changed the
same field, and then the later one does.

- `settings` holds the Spotify client ID, the Last.fm API key and sign-in, SoundCloud's token, the
  playback switches and the apps' own preferences (theme, accent, the Now Playing visualizer, how
  playlists sort), so you set them once. One is there only when it isn't the default. Spotify's own
  sign-in stays per device: its tokens rotate and are tied to the device that asked. So do volume,
  the Mac's zoom and its music folders.
- `songs`: one per music file, by its SHA-256: its tags, path, size, ReplayGain, its cover and the
  file itself. The device that has the file writes it. Deleting the file, or taking its folder off the
  list, deletes it everywhere; a disk that's only unplugged doesn't.
- `plays` is **History**. A song counts once it's 10 seconds in (past halfway, for a song shorter
  than 10 seconds). Files are matched across devices by their hash.
- `pins`, in order. A pinned song that's a file goes by its hash.
- `playlists` and `entries`: your playlists, and each song in them with its place.
- `playing`: the song, its position, when that was, and whether it was playing. Each device writes
  it when it changes song, plays, pauses or seeks. A device that isn't playing takes up a newer one,
  paused where the other device is (or would be by now).
- **The files** go into the account too, read from your folders and not kept twice where a hard link
  will do. **Playing a song that isn't here** streams it: it arrives into the cache and plays as it
  arrives, and the last 2 GB streamed stay. **Download** keeps an album's or playlist's songs on the
  device. A device's own file always wins over the same song from the account.
- **The node before.** Until every Mac has sent its files, a song the account doesn't have is read
  from the old Stream node (`old_node.rs`), which nothing writes to any more.
- Settings → Your music shows what the account holds, what’s still to be sent and how many songs came
  from other devices.

## The app before 2.0

`import.rs` reads its database once, the first time 2.0 opens: settings, pins, recents, History,
playlists, the queue, episodes and what was downloaded, whose files stay where they are. Old synced
items come over with aza-sync's importer. The old files are left alone, and what can't be read is
said and tried again. This, `old_node.rs` and `aza-sync-import` are the only old code there is.

## Playback

- Gapless, always. Pausing, seeking and skipping fade over 512 frames, so nothing clicks.
- Loudness normalization is one toggle, on by default: ReplayGain tags for local files,
  Spotify's normalization data for Spotify tracks.
- What the file has is what's played: nothing is changed but its rate, when the device's is another
  (sinc, kept running from song to song), its gain, and a limiter that only works above full scale.
- **Mac:** the device takes 4,096 frames at a time, a dozen times a second rather than a hundred.
- A call or Siri pauses, and it goes on after if it was playing. Unplugged headphones pause. A new
  device, another rate and the system's audio starting afresh go on where it was.
- No EQ.
- **Queue:** Play Next / Play Later above the remaining context (album or playlist).
  Shuffle sits left of the transport and repeat right of it; repeat only loops the current
  song forever. Toggles and saves change on screen at once and roll back if the
  core or Spotify refuses. Autoplay is a setting, on by default.
- **Handoff:** Spotify tracks only (track, position, context URI).

## Lyrics

- Sources: Spotify synced lyrics (word-level where available), embedded lyrics (USLT/SYLT,
  Vorbis `LYRICS`, enhanced LRC), and LRCLIB. **Best sync wins:** word-level beats line-level,
  which beats plain text. Results are cached on disk.
- Shown only inside the app. There's no lyrics widget, menu bar text, or overlay.

## Scrobbling

- Last.fm, **Spotify and local files alike**. Spotify's own Last.fm link only scrobbles plays
  Spotify hears about, and librespot never reports any.
- Standard rules: a track scrobbles once it's past 50% or 4 minutes, and only if it's longer
  than 30 s. "Now playing" updates are sent. Scrobbles queue offline and go out in batches of
  50.
- No Last.fm love/unlove.

## Screens (chosen mockups)

**iPhone**: tabs **Home · Library · Search**, with the mini player as the tab bar's glass
bottom accessory.

| Screen | Choice |
|---|---|
| Now Playing | `01` **A Immersive**: blurred full-bleed art, big art, format/quality chip (e.g. FLAC 24/96, OGG 320). Behind it, Aurora: a 4×4 mesh of the cover's colours, each row lit by its part of the spectrum (bass at the bottom) and pushed outward on beats. The bottom row is Lyrics, AirPlay, Visualizer (waveform, accent when on, slashed when off; saved per device) and Queue |
| Home | `02` **D Pinned grid + recents**, without the floating search pill. You can pin albums, songs, artists and playlists |
| Library | Category list: Playlists, Podcasts, Artists, Albums, Uploads, Downloaded, History |
| Podcasts | Library → Podcasts: the shows you follow on Spotify as a grid. A show's page lists its episodes newest first with the date, description, length or time left, and Played. Play starts the newest episode you haven't finished; an episode resumes where you left it, and counts as played within 15 seconds of the end |
| History | Library → History (not a tab): every song played on any of your devices, newest first, by day, with the time and device |
| Lyrics | `04` **A**: left-aligned, word fill on the active line, distance blur on the others, tap a line to seek |
| Album / Playlist / Artist | `05` **C**: compact header (art + metadata), art-tinted page, actions row (play, shuffle, save, pin). Their songs sort from the ⇅ menu in the actions row (the list's own order, title, artist, album, length, reversed), the same for every playlist, every album and every artist. Artists add their header photo, the whole discography newest first with Albums / Singles / EPs pills, and About (bio, monthly listeners, followers, rank, top cities) |
| Queue | `06` **A** without the toggle row: "Playing Next" + "Continue from …" |
| Settings → Services | `09` **A** One Services list: a row per service and Last.fm with its status, each opening its own page |
| Search | `07` **C**: one list across library, Spotify and SoundCloud, each song once. Spotify's results are its apps' own search over the playback session (ranked by what people play; the Web API's search when there's no session), and each service's order stands: your library, then Spotify, then SoundCloud, a result going ahead of a more trusted service's only when it has more of what you typed than all of them after it, type chips (All, Songs, Albums, Artists, Playlists); the empty state shows recent searches: the songs, albums, artists and playlists you played or opened from results (not what you typed), newest first, each with × to remove |

**Mac**

| Element | Choice |
|---|---|
| Shell | Glass sidebar floating at the top left, only as tall as its contents, holding the traffic lights; one search field at the top center that stays put across root pages (Home and Search search everything, library sections filter themselves); a floating glass player capsule, centered with a max width, over the content |
| Library sections | Playlists, albums and artists (circles) as grids of covers with names below; songs as lists without separators |
| Artists | An artist's name opens their page everywhere it appears; artist pages come from Spotify's own artist query over the playback session (top songs, monthly listeners, releases) |
| Now Playing | Clicking the art (which lifts under the pointer) opens a full-window immersive Now Playing (same design as iPhone A); a chevron at the top center or Esc returns |
| Menu bar | `08` **A** compact card. Closing the window keeps music playing in the menu bar and hides the Dock icon; launching opens the window again where and as big as it was |
| Keyboard | Shortcuts for every view and transport action, plus a ⌘K command palette (search, play, navigate) |

**Color:** the accent is always Apple Music red (#FA2D48, #FA586A in dark mode), and so is
the app icon. Backgrounds such as Now Playing and album pages are always tinted from the
artwork; each album's palette is computed once and cached.

## Motion

Everything should feel like Apple's own apps:

- The mini player expands into Now Playing through a matched geometry transition (the art
  flies and resizes). Interactive swipe-down to dismiss, which follows your finger and settles
  with a spring.
- Glass elements morph with `glassEffectID` + `GlassEffectContainer` (play button, chips, the
  tab bar ↔ mini player).
- Spring-based (`.smooth`/`.snappy`) state changes. Art scales down on pause and back up on
  play (Apple Music style). Lyrics scroll on a spring, and the word fill is interpolated per
  frame with `TimelineView`.
- Scroll transitions on grids and lists (subtle scale/opacity). Album art crossfades between
  tracks, and the background tint animates its color change.
- Haptics on play/pause, skip, pin, save and queue reorder (iPhone).
- Respects Reduce Motion (transitions become crossfades).

## System integration

- iOS: lock screen and Control Center through the system Now Playing card (no Live Activity,
  no widgets), AirPlay, Siri + Shortcuts via App Intents (play / pause / skip, "play album X",
  "play pinned X").
- macOS: media keys, Now Playing, menu bar mini player, and a keep-running-when-closed
  lifecycle.

## Testing

- `scripts/test.sh core`: the core through what the apps call, with invented Spotify, SoundCloud,
  Last.fm and lyrics servers, a real aza node, and real files in every format. Sound is compared
  sample by sample. Most tests belong here.
- `scripts/test.sh ui`: the app in the **iOS Simulator** (`tests/AppTests`: calls, headphones,
  memory, long lists; `tests/iOSUITests`: every screen), on a simulator of its own. The Mac app is
  never driven by XCUITest, which takes the real cursor.
- Under `-uiTesting YES` the app has a library of its own in a temporary folder, keeps nothing,
  reaches no service and is silent; on a Mac it opens no audio device and leaves the media keys and
  Now Playing alone. `tests/make-fixtures.sh` makes the music.
- `scripts/bench.sh`: the core against the one before it, under the same scenes.

## Out of scope

App Store, CarPlay, Apple Watch, widgets, Live Activities, EQ, smart playlists, tag editor,
stats, world map, Wikipedia, ListenBrainz, Discord, Soloist / lossless Spotify, acting as a
Connect receiver, Handoff for local tracks, transcoding, lyrics outside the app.

## Repo layout

```
SPEC.md
project.yml           XcodeGen project: Stream-iOS, Stream-macOS and the tests
Shared/               SwiftUI views and app model used by both apps
iOS/, macOS/          each app's entry point and platform extras
core/                 the Rust core (stream-core, UniFFI)
swift/, xtask/        the one library the apps link, and `cargo xtask apple`, which makes Apple/
bench/                the core's costs; bench/before runs the core of the app before under them
vendor/               librespot-core, with an iPhone that says it's a Mac and one TLS
tests/                the core's tests, the app's, UI tests and fixture music
scripts/, deps.sh     build, test, demo and release; our own libraries at the commits in deps.lock
docs/                 screenshots for the README, design mockups
```
