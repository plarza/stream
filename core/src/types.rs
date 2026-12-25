//! What the core and the apps say to each other.

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, uniffi::Enum, serde::Serialize, serde::Deserialize)]
pub enum ItemKind {
    Track,
    Album,
    Artist,
    Playlist,
    /// A podcast.
    Show,
}

impl ItemKind {
    pub fn as_str(self) -> &'static str {
        match self {
            ItemKind::Track => "track",
            ItemKind::Album => "album",
            ItemKind::Artist => "artist",
            ItemKind::Playlist => "playlist",
            ItemKind::Show => "show",
        }
    }

    pub fn parse(s: &str) -> Self {
        match s {
            "album" => ItemKind::Album,
            "artist" => ItemKind::Artist,
            "playlist" => ItemKind::Playlist,
            "show" => ItemKind::Show,
            _ => ItemKind::Track,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, uniffi::Enum, serde::Serialize, serde::Deserialize)]
pub enum Source {
    Local,
    Spotify,
    SoundCloud,
}

impl Source {
    pub fn number(self) -> i64 {
        match self {
            Source::Local => 0,
            Source::Spotify => 1,
            Source::SoundCloud => 2,
        }
    }

    pub fn numbered(n: i64) -> Self {
        match n {
            0 => Source::Local,
            2 => Source::SoundCloud,
            _ => Source::Spotify,
        }
    }

    /// Whose an ID is: `spotify:album:…`, `soundcloud:track:…`, `local:…`, `stream:playlist:…`.
    pub fn of(id: &str) -> Self {
        match id.split(':').next() {
            Some("spotify") => Source::Spotify,
            Some("soundcloud") => Source::SoundCloud,
            _ => Source::Local,
        }
    }
}

/// Where music comes from.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord, uniffi::Enum, serde::Serialize, serde::Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Service {
    /// Your own music files, on any of your devices.
    Files,
    Spotify,
    SoundCloud,
}

impl Service {
    pub const ALL: [Service; 3] = [Service::Files, Service::Spotify, Service::SoundCloud];

    pub fn of(source: Source) -> Service {
        match source {
            Source::Local => Service::Files,
            Source::Spotify => Service::Spotify,
            Source::SoundCloud => Service::SoundCloud,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Service::Files => "your music",
            Service::Spotify => "Spotify",
            Service::SoundCloud => "SoundCloud",
        }
    }
}

/// Anything a list can hold: a song, album, artist, playlist or podcast. `id` is a URI:
/// `spotify:album:…`, `local:track:42`, `stream:playlist:…`.
#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct Item {
    pub id: String,
    pub kind: ItemKind,
    pub source: Source,
    pub title: String,
    pub subtitle: String,
    /// A web address, or the SHA-256 of a cover on this device (see `Folders`).
    pub art: Option<String>,
    /// Kept on this device to play offline.
    pub downloaded: bool,
}

/// One of a song's credited artists.
#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct ArtistCredit {
    pub id: String,
    pub name: String,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct Track {
    pub id: String,
    pub source: Source,
    pub title: String,
    pub artist: String,
    pub artist_id: Option<String>,
    /// Every credited artist with a page, in credit order (`artist` is their names joined).
    #[serde(default)]
    pub artists: Vec<ArtistCredit>,
    #[serde(default)]
    pub album: String,
    pub album_id: Option<String>,
    pub art: Option<String>,
    pub duration_ms: u32,
    #[serde(default)]
    pub track_number: u32,
    #[serde(default)]
    pub disc_number: u32,
    #[serde(default)]
    pub downloaded: bool,
    /// "FLAC 24/96", "OGG 320", "AAC 256".
    #[serde(default)]
    pub quality: String,
    /// One of your files that's on another of your devices, not this one.
    #[serde(default)]
    pub remote: bool,
}

impl Track {
    pub fn as_item(&self) -> Item {
        Item {
            id: self.id.clone(),
            kind: ItemKind::Track,
            source: self.source,
            title: self.title.clone(),
            subtitle: self.artist.clone(),
            art: self.art.clone(),
            downloaded: self.downloaded,
        }
    }

    pub fn is_episode(&self) -> bool {
        self.id.starts_with("spotify:episode:")
    }
}

/// The top of an album's, playlist's, artist's or podcast's page. Its songs are `PageFeed.songs`.
#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct Page {
    pub item: Item,
    /// "2018 · 12 songs · 44 min"
    pub detail: String,
    pub description: Option<String>,
    /// How many songs it has, how many of them can be downloaded, and how many are.
    pub songs: u32,
    pub can_download: u32,
    pub downloaded: u32,
    /// Of those, how many are waiting for their download or on their way, and which one is.
    pub coming: u32,
    pub current: Option<String>,
    /// What they all sound like, when it's the same: "FLAC 24/96".
    pub quality: Option<String>,
    /// Who an album is by, when they have a page.
    pub by: Option<ArtistCredit>,
    /// In your library: an album or podcast saved, an artist followed.
    pub saved: bool,
    pub pinned: bool,
    /// Artists: every release, newest first.
    pub releases: Vec<Release>,
    /// Artists on Spotify: bio, photo and numbers.
    pub artist: Option<ArtistInfo>,
    /// Podcasts: the newest episodes, newest first.
    pub episodes: Vec<Episode>,
    /// Your own playlists: where else each is kept.
    pub copies: Vec<PlaylistCopy>,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct Episode {
    pub track: Track,
    /// "2026-11-03" (or just a year or month, as Spotify gives it).
    pub released: String,
    pub description: String,
    /// Where it was left off; 0 if never started.
    #[serde(default)]
    pub resume_ms: u32,
    #[serde(default)]
    pub played: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, uniffi::Enum, serde::Serialize, serde::Deserialize)]
pub enum ReleaseKind {
    Album,
    Single,
    Ep,
    Compilation,
}

/// One of an artist's releases. `item.subtitle` is "2019 · EP".
#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct Release {
    pub item: Item,
    pub kind: ReleaseKind,
    /// "2019-05-17", or as much of it as is known ("2019").
    pub date: String,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct TopCity {
    pub city: String,
    pub country: String,
    pub listeners: u64,
}

/// What Spotify's own artist page says.
#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct ArtistInfo {
    pub biography: Option<String>,
    /// The wide photo across the top of their page.
    pub header: Option<String>,
    pub monthly_listeners: u64,
    pub followers: u64,
    pub world_rank: Option<u32>,
    pub top_cities: Vec<TopCity>,
}

#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct Home {
    pub pins: Vec<Item>,
    /// What you opened or played from, newest first: albums, artists, playlists, shows.
    pub recents: Vec<Item>,
    /// Artists, albums and songs played lately on any device, newest first.
    pub artists: Vec<Item>,
    pub albums: Vec<Item>,
    pub songs: Vec<Item>,
}

/// A song in History.
#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct Play {
    pub track: Track,
    /// Unix seconds the song started.
    pub played_at: i64,
    /// "iPhone", "Mac".
    pub device: String,
    /// False for a file that's on none of your devices any more.
    pub playable: bool,
}

/// A day of History, by this device's clock, and how many songs it has.
#[derive(Debug, Clone, PartialEq, Eq, uniffi::Record)]
pub struct HistoryDay {
    /// "2026-12-25"
    pub day: String,
    pub plays: u32,
}

/// Library sections of covers. Songs are a `SongList`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, uniffi::Enum)]
pub enum Shelf {
    /// Yours first, then Spotify's and SoundCloud's.
    Playlists,
    /// The artists you follow.
    Artists,
    /// The albums you saved.
    Albums,
    /// The albums your own files make up, and their artists.
    UploadedAlbums,
    UploadedArtists,
    Podcasts,
}

/// Songs in a list, wherever it is: what a page or section shows, and what playing it plays.
#[derive(Debug, Clone, PartialEq, uniffi::Enum)]
pub enum SongList {
    /// Your own files, here or on your other devices.
    Uploads,
    /// Kept on this device to play offline.
    Downloaded,
    /// An album's, playlist's, artist's or podcast's, by its ID.
    Of { id: String },
    /// These, by ID, in this order.
    These { ids: Vec<String> },
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, uniffi::Enum)]
pub enum SongSort {
    /// The list's own order.
    Own,
    Title,
    Artist,
    Album,
    Length,
}

/// The songs around the one playing.
#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct Beside {
    pub before: Option<Track>,
    pub after: Option<Track>,
}

/// A song in a list. `key` tells its row from others: a song can be there twice.
#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct SongRow {
    pub key: String,
    pub track: Track,
}

/// How a list is shown.
#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct SongOrder {
    pub sort: SongSort,
    pub reversed: bool,
    /// Only songs with these words in their title, artist or album.
    pub find: String,
}

impl Default for SongOrder {
    fn default() -> Self {
        SongOrder { sort: SongSort::Own, reversed: false, find: String::new() }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, uniffi::Enum)]
pub enum SearchFilter {
    All,
    Songs,
    Albums,
    Artists,
    Playlists,
    Podcasts,
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq, uniffi::Enum)]
pub enum PlaybackStatus {
    #[default]
    Stopped,
    Playing,
    Paused,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct PlayerState {
    pub status: PlaybackStatus,
    pub track: Option<Track>,
    /// Where the song was at `at_ms`, Unix milliseconds. While it plays the place now is
    /// `position_ms` and the time since: nobody has to ask again until this changes.
    pub position_ms: u32,
    pub at_ms: i64,
    /// Playing, but there is nothing to hear yet: the song is still on its way.
    pub waiting: bool,
    pub shuffle: bool,
    /// This song, for good.
    pub repeat: bool,
    /// Changes whenever the queue does.
    pub queue_version: u64,
    /// What's playing from, for "Continue from …", and so its page shows Pause.
    pub context_title: Option<String>,
    pub context_id: Option<String>,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct QueueEntry {
    /// Stable for this queue: to move, remove or jump to it.
    pub key: u64,
    pub track: Track,
}

#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct QueueSnapshot {
    /// Songs added with Play Next and Play Later.
    pub up_next: Vec<QueueEntry>,
    /// The rest of the album or playlist, the next 512 of it.
    pub context: Vec<QueueEntry>,
    /// Songs autoplay added.
    pub autoplay: Vec<QueueEntry>,
    pub context_title: Option<String>,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct LyricWord {
    pub start_ms: u32,
    pub text: String,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct LyricLine {
    pub start_ms: Option<u32>,
    pub text: String,
    /// Empty when only lines are timed.
    pub words: Vec<LyricWord>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, PartialOrd, Ord, uniffi::Enum, serde::Serialize, serde::Deserialize)]
pub enum LyricSync {
    Unsynced,
    Line,
    Word,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record, serde::Serialize, serde::Deserialize)]
pub struct Lyrics {
    pub sync: LyricSync,
    pub lines: Vec<LyricLine>,
    pub source: String,
}

#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct AccountState {
    /// Signed in for the library and search, and for playback.
    pub spotify_web: bool,
    pub spotify_playback: bool,
    pub sign_in: SignInStep,
    pub spotify_user: Option<String>,
    pub spotify_premium: bool,
    pub spotify_client_id: Option<String>,
    pub lastfm_user: Option<String>,
    /// Your own Last.fm key is there.
    pub lastfm_key: bool,
    /// Search and playback work without it.
    pub soundcloud_user: Option<String>,
}

/// A Spotify sign-in takes two approvals in the browser sheet: the account (library and search,
/// through your own Spotify app) and playback (through Spotify's desktop client, the only kind its
/// streaming servers let in).
#[derive(Debug, Clone, Default, PartialEq, uniffi::Enum)]
pub enum SignInStep {
    #[default]
    Idle,
    /// The browser sheet is up for approval `step` of 2.
    Approving {
        step: u8,
    },
    /// Logging in to Spotify's streaming servers.
    Connecting,
    /// What went wrong, in words for people; signing in again retries.
    Failed {
        message: String,
    },
}

/// The switches in Settings, the same on every device.
#[derive(Debug, Clone, PartialEq, serde::Serialize, serde::Deserialize, uniffi::Record)]
#[serde(default)]
pub struct Preferences {
    pub normalization: bool,
    #[serde(rename = "autoplay_similar")]
    pub autoplay: bool,
    pub scrobbling: bool,
    /// Services turned off: still signed in, but out of search, Library and playback.
    #[serde(rename = "servicesOff")]
    pub services_off: Vec<Service>,
}

impl Default for Preferences {
    fn default() -> Self {
        Self { normalization: true, autoplay: true, scrobbling: true, services_off: vec![] }
    }
}

impl Preferences {
    pub fn is_on(&self, service: Service) -> bool {
        !self.services_off.contains(&service)
    }

    pub fn services_on(&self) -> Vec<Service> {
        Service::ALL.into_iter().filter(|s| self.is_on(*s)).collect()
    }
}

#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct SearchResults {
    pub items: Vec<Item>,
    /// A service that couldn't answer, and why, in words for people.
    pub problems: Vec<ServiceProblem>,
}

#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct ServiceProblem {
    pub service: Service,
    pub message: String,
}

/// One of your playlists' copies on another service.
#[derive(Debug, Clone, PartialEq, uniffi::Record)]
pub struct PlaylistCopy {
    pub service: Service,
    pub on: bool,
    /// The copy there, once it's made.
    pub id: Option<String>,
    /// Songs found there, of `total`.
    pub found: u32,
    pub total: u32,
    pub syncing: bool,
    /// Why the last sync failed, in words for people.
    pub problem: Option<String>,
}

/// Your own files between your devices.
#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct FilesStatus {
    /// Looking through the music folders: files read, of how many.
    pub scanning: bool,
    pub scanned: u32,
    pub to_scan: u32,
    /// Files still to be sent to your account, and their bytes.
    pub to_send: u32,
    pub bytes_to_send: u64,
    /// Your music in the account, in bytes.
    pub used: u64,
    /// Songs from your other devices, and how many of them are downloaded here.
    pub songs: u32,
    pub downloaded: u32,
    /// Files that went or changed before they were sent, by name: the account hasn't got them.
    pub lost: Vec<String>,
    /// The account has no room for them: they stay where they are, play here, and go once there is room.
    pub full: bool,
    pub problem: Option<String>,
}

#[derive(Debug, Clone, Default, PartialEq, uniffi::Record)]
pub struct DownloadStatus {
    /// The song downloading now, and how much of it is here, 0–1.
    pub current: Option<String>,
    pub progress: f32,
    /// Songs waiting their turn, in order.
    pub queued: Vec<String>,
    /// Songs this run has finished, of `total`. Both go back to 0 once the queue is empty.
    pub done: u32,
    pub total: u32,
    /// For the whole run, once there's enough to go on.
    pub seconds_left: Option<u32>,
}

/// Where covers are: a cover's name in `covers` is its SHA-256.
#[derive(Debug, Clone, uniffi::Record)]
pub struct Folders {
    pub covers: String,
    pub downloads: String,
    pub music: Vec<String>,
}

#[derive(Debug, Clone, thiserror::Error, uniffi::Error)]
#[uniffi::export(Display)]
pub enum CoreError {
    #[error("{message}")]
    Failed { message: String },
    #[error("Not signed in to Spotify")]
    NotSignedIn,
    #[error("Not found")]
    NotFound,
    /// Signed in with another account than this library's: open the core again, and it has that account's own.
    #[error("Another account")]
    OtherAccount,
}

impl From<anyhow::Error> for CoreError {
    fn from(e: anyhow::Error) -> Self {
        match e.downcast::<CoreError>() {
            Ok(e) => e,
            // What the network library says of it is for the log, with its addresses.
            Err(e) if e.chain().any(|c| c.downcast_ref::<reqwest::Error>().is_some_and(|r| r.is_connect() || r.is_timeout() || r.is_request())) => {
                CoreError::Failed { message: "No connection".into() }
            }
            Err(e) => CoreError::Failed { message: format!("{e:#}") },
        }
    }
}

pub fn failed(e: impl std::fmt::Display) -> CoreError {
    CoreError::Failed { message: e.to_string() }
}

/// A song as a streaming service describes it.
#[derive(Clone, Debug, Default)]
pub struct Streamed {
    pub id: String,
    pub title: String,
    pub artist: String,
    pub artist_id: Option<String>,
    pub artists: Vec<ArtistCredit>,
    pub album: String,
    pub album_id: Option<String>,
    pub art: Option<String>,
    pub duration_ms: u32,
    pub track_no: u32,
    pub disc_no: u32,
    /// The recording's ISRC, when the service gave one.
    pub isrc: Option<String>,
}

pub fn now() -> i64 {
    now_ms() / 1000
}

pub fn now_ms() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64)
}

/// The lowercase hex of some bytes.
pub fn hex(bytes: &[u8]) -> String {
    bytes.iter().fold(String::with_capacity(bytes.len() * 2), |mut s, b| {
        let _ = std::fmt::Write::write_fmt(&mut s, format_args!("{b:02x}"));
        s
    })
}
