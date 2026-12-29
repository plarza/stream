# Stream — spec

A personal music player for iPhone and Mac. It plays your Spotify account and your
own audio files as one library. Built for one user and sideloaded, never shipped to the App Store
(speaking to Spotify's own servers is against its terms).

- Name: **Stream** (App Store: azaStream)
- Bundle ID: `network.aza.stream`
- Platforms: iOS 27+, macOS 27+
- Appearance: black and white, with no accent colour: what is on, what plays and how far it is are white, and what is off is dimmer. The only colours are the covers' and records' own, and red for what removes

## Architecture

```
The interface, in C (`ui/`) on aza's engine (aza/ui, `engine/`), on a thread of its own
  │  looks at the core every frame: snapshots that never change, and generations that say when there is another
  ▼
The core, in C (`core/`, all of it seen through `stream_core.h`), on aza's base, store, sync and account in C (aza/protocol, `c/`)
  ├─ sound      its own decoders, ring, queue: the only path from any source to the speaker
  ├─ services   Spotify (its access points, keys and catalogue), SoundCloud, Last.fm, lyrics
  └─ app        one SQLite of everything known here, lists, pages, search, playlists, downloads, your files, sync,
                and what the apps before kept
  ▲  C function, on the audio device's own thread
Shared/, iOS/, macOS/   Swift: what only the system has
```

- **C** owns everything on screen and everything known: one Metal layer, and nothing the main thread is busy with can hold up a frame.
- **Swift** owns what only the system has: the window (AppKit on the Mac, there within a tenth of a second or so), the keyboard, the AVAudioSession/AVAudioEngine output, MPNowPlayingInfoCenter and
  remote commands, App Intents (Siri/Shortcuts), Handoff (NSUserActivity), the Mac menu bar
  item, and sign-in browser sheets.
- **Sound.** Every song is decoded by the same decoder into a lock-free ring of 2^19 stereo `f32`
  frames at the device's rate (11 s at 48 kHz). The device's thread takes them out: no lock, no
  allocation, no system call. The decoder sleeps until the ring is half empty, and what watches the
  clock sleeps until the next thing is due, so playing wakes the processor a few times a second and
  a paused player not at all. The next song is decoded right behind the last, on the frame: encoder
  padding is cut by what the file says about it (iTunSMPB, edit lists, LAME, Opus pre-skip).
- **One song goes into the next on the beat** (`core/sound/mix.c`; Settings → Mix songs together, on until turned off). The last
  40 s of a song are kept back while the first 40 s of the next are decoded; both are heard for their tempo, their beat to a
  thousandth of a second, their bars and their keys. The first song's tempo is bent to the second's over eight beats (9 % at most),
  never through a drum; the second is untouched from its first sample. The bass changes hands in the middle. What comes of it is
  listened to before it is played: where the beats don't meet it is moved once, and else let go of. Without a beat to go by the next
  begins while the last dies away. Never within an album that plays in order, a podcast, or a song shorter than 90 s, and only when
  both songs are on this device whole. A queue changed at the last moment takes the mix back.
- **What follows fits.** A song played by itself, or the end of a list, goes on with what fits it best. Spotify is asked where it can be;
  else, and for your own files, `core/app/alike.c` answers from your own lists: songs that stand near it in playlists and albums, by
  how near, its artist's others, less what was heard lately, and no artist twice within four songs. A few milliseconds, without a network.
- **Every line you have heard is kept** (`core/verses/`), so that a song is found by a line of its words, also misheard or half typed.
  A word is a code of one to four bytes, a repeated line only a number, a time a few bits: about 0.8 kB a song, searched as it lies there without
  unpacking (a thousandth of a second or so for a few thousand songs). The words of your library are looked up slowly in the background: never on a network that costs.
- **A song in the hand is heard** (`core/sound/hand.c`). Moved through along its line, what is under the finger sounds at once and goes on from there while the finger
  rests; a record that is turned sounds as fast as it is turned, on or back. A second decoder keeps twenty seconds round the finger, and the device's thread takes its sound from
  there. The player, History, Last.fm and your other devices hear nothing of it until it is let go of, and then it goes on without a gap. Only a song that is here whole.
- **A song is seen whole** (`core/app/shape.c`): eight parts of it are decoded at the same time, four minutes in 26 to 48 ms on an M5, and how loud, deep and high it is
  kept in 3 kB. It stands on its own line in the player and on the bar under the mouse, and is cut into the record: its loud parts are the bright rings.
- **What may be played next is opened before it's asked for:** the song after this one, and one the mouse rests on.
- **Spotify is one source among others:** something that gives bytes and a gain
  (`spotify::Session`). Your own files need nothing of it, and playing goes on without it.
- **Lists are whole snapshots.** Counted references to memory that never changes: a screen that looks at one costs an atomic load, at any length.
- **Pictures** are the engine's: 2048, 1024 and 512 pixels, by how large they are seen, on the GPU, from the sharpest copy there is (Spotify's 2000 pixel originals, a playlist's four covers each on their own) and kept on disk as the GPU reads them (ASTC 4 × 4): seen before, they are on the first frame. A window nobody sees gives its memory back.

## Spotify

Works the way spotifast does:

1. **Web API grant**: OAuth PKCE using your own Spotify developer app's Client ID (you
   register it once). Used for library, playlists, search, playback control, and
   artist info.
2. **Playback grant**: OAuth PKCE with Spotify's desktop client identity, only the
   `streaming` scope, exchanged for reusable credentials. These are stored in the
   Keychain. Premium is required.
3. **Session reads**: catalogue reads over the same connection as playback (no per-app quota) for things
   the Web API restricts: Made For You, other people's playlists, related artists, synced lyrics,
   artist pages.

Sign-in is one button, the same on iPhone and Mac (core `signin.rs`): it does only the steps
still missing (approval 1, approval 2, connecting) and Settings draws each step from the core.
Saved playback credentials are tried before asking again; refused ones are dropped. Every
failure ends as a sentence and a "Try again". On iPhone the playback session presents itself
as macOS: with a desktop client's token, a session that
says "iPhone" is turned away by every access point ("Try another access point").

Rules:

- Spotify tops out at OGG Vorbis 320 kbps; no Soloist.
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

## For whoever needs it

- **Reduce Motion** (iPhone and Mac): screens fade through black instead of flying, the record stands still, the colours don't move and the light doesn't follow the phone.
- **Text size** on the iPhone makes everything larger or smaller together, up to where a screen is as narrow as the smallest phone's.

## In the window

- A click counts where it is let go of; two mean one. Songs are dragged to another place in a playlist of yours, into the open queue, or (records too)
  onto a playlist on the wall; music folders come in from the Finder.
- Everything can be reached by the keys: arrows, with ⇧ to pick, Return, Page Up and Down, Home, End, Esc back, any letter to search; menus and settings too.
  Two fingers to the right, or the thumb's button, go back. VoiceOver is told what is on, how far and how loud.

## New releases

**Follow** on an artist's page follows them on Spotify. What they brought out in the last 32 days stands at the front of the wall after
the pins, with a round **New** sticker, until it is opened or saved; the newest also stands over the songs on their page. Their pages are asked for news once a day, one after another.

## Your playlists

The last 64 edits (songs added, removed or moved, a playlist deleted or renamed) can be taken back: ⌘Z, or **Undo** in the line that says what was done.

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
  embedded images or `cover.jpg`/`folder.jpg`. A song without one, and an upload that shows only who put it
  there, gets the cover of the same song from Deezer, iTunes or SoundCloud (no key, no account), only where
  title, artist and length are the song's. A file's is kept with it and goes to your other devices.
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
- **Mac:** the device takes 4,096 frames at a time, a dozen times a second rather than a hundred; 512 while a song is in the hand.
- A call or Siri pauses, and it goes on after if it was playing. Unplugged headphones pause, on the Mac too. “Pause” and “Resume” said to Siri do that and nothing else. Quitting the Mac app pauses first and tells the other devices, for two seconds at most. A new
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
  Spotify hears about, and Stream never reports any.
- Standard rules: a track scrobbles once it's past 50% or 4 minutes, and only if it's longer
  than 30 s. "Now playing" updates are sent. Scrobbles queue offline and go out in batches of
  50.
- No Last.fm love/unlove.

## Screens

No tabs, sidebars or menus of sections. No text that only explains or fills a gap.

**iPhone**

| | |
|---|---|
| Library | Albums and playlists as 3D covers in a black room: pins, then what was played last, then the rest. Pinch from one across to six |
| Playlist | A stack: its cover, and behind it the covers of the three albums added last |
| Search | The field on top. A list with 3D covers: what's here at once, then Spotify and SoundCloud. Pulling the library down opens it |
| You | The picture beside the search opens the settings, the engine's menu (`Shared/StageSettings.swift` has the rows) |
| Bar | The bottom of the page, edge to edge: cover, play, next, and the playback line, which can be dragged |
| Page | The cover flies up, the songs under it. Its record is out of it only while it plays |
| Player | The same, larger: the sleeve in the middle, and as it plays it makes room for its record. Lyrics and the queue take the cover's place |
| Away | Everything opened is a card: it comes out of what was touched, goes with the finger that pulls it down, and back into where it came from, while what is under it steps back. There are no back buttons, and no handles: nothing says that it can be pulled, since all of it can. In settings a page pushes the one before aside: a swipe to the right goes back to it, one down closes all |
| Aside | A song pulled right plays next, left is taken out of your playlist or the queue. The bar and the player's cover pull to the next song or the one before. The wall pulled down asks Spotify what is new |
| Hold | A song, a cover or the bar: play next, queue, playlist, album, artist, download. A song in the queue, or in a playlist that is being edited, comes off the list instead, to be carried to another place |

**Mac**

| | |
|---|---|
| Library | The same wall as on iPhone. The cover under the mouse comes forward, leans after it, says its name and can be played, here and wherever else covers stand: an artist's records and the albums of your files are the same wall (`ui/grid.c`); a pinch, or the window's width, sets how many there are |
| Page | Its cover on the left, its songs on the right, Esc goes back. Nothing is dragged down. ⇧ and ⌘ pick songs, to copy, cut, paste, delete or right-click together |
| Player | The cover and its record on a polished floor that shows them as they are; with Moving colours, in the cover's own colours, and the music goes out from behind them to both sides as strands: four voices from the bass up, each as wide as it was loud then |
| Beside | Lyrics or the queue next to any page, from the bar |
| Bar | Also volume, AirPlay and the artists' names |
| Menu bar | What plays, its place and its buttons; closing the window keeps music playing |
| Settings | The whole window, on glass over the library; a page opens beside the one it came from |
| Keys | Arrows and Return on the wall, Space pauses, Esc or ⌘[ goes back, ⌘F ⌘K search, ⌘, ⌘N ⌘I ⌘R ⌘L ⌘U, ⌘arrows skip and set the volume, ⌘+ ⌘- ⌘0 zoom |

Glass only where something floats over the page: the search field, the bar, menus and settings, always dark enough to read on (`az_panel`). Whatever is long and low is a capsule: the engine sees to it.

Records are records: a jacket of folded card with the disc between its two sheets, which comes out of it on a page and in the player only while its music plays, and goes back in when that stops. They are lit, shaded and worn like photographs of real ones: the engine has how (`engine/README.md`, The light). How the most played ones were really pressed, and photographs of their labels, are in `ui/pressings.h` and `Shared/Pressings`; the rest are black with a printed label. Artists are flat circles.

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
- `ui/test.sh OUT`: every screen drawn on a made-up library, no window. `ui/test.sh --play N`: N random
  gestures under the address and undefined-behaviour checks.
- `scripts/test.sh ui`: the app in the **iOS Simulator** (`iOS/Checks.swift`: calls, headphones, memory,
  links), on a simulator of its own; the app runs them itself.
- `scripts/test.sh quick` is for while working. What hasn't changed since it passed isn't run again.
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
ui/                   the interface, in C, and its tests
Shared/               the app model, and what joins it to the interface
iOS/, macOS/          each app's entry point and platform extras
core/                 the core, in C, with its tests and bench
tests/                the interface's tests, the app's and fixture music
scripts/, deps.sh     build, test, demo and release; our own libraries at the commits in deps.lock
docs/                 screenshots for the README, design mockups
```
