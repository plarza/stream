//! The core itself: what the apps open, and what ties the rest together.

use std::collections::{HashMap, HashSet};
use std::os::unix::fs::FileExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, RwLock, Weak};
use std::time::Duration;

use serde_json::Value;
use tokio::runtime::Handle;
use tokio::sync::Notify;

use crate::downloads;
use crate::files::Files;
use crate::lastfm::{self, LastFm};
use crate::library::{Library, SONG, track};
use crate::lists;
use crate::lyrics;
use crate::player::{Event, Opened, Player, Supply, Unreachable};
use crate::playlists;
use crate::queue::Saved;
use crate::soundcloud::SoundCloud;
use crate::spotify::api::WebApi;
use crate::spotify::{Connect, Session, auth};
use crate::tone::Gain;
use crate::types::*;

/// What the core tells the app, and asks of it. Called on the core's threads.
#[uniffi::export(with_foreign)]
pub trait Listener: Send + Sync {
    fn player_changed(&self, state: PlayerState);
    fn account_changed(&self, state: AccountState);
    fn downloads_changed(&self, status: DownloadStatus);
    /// Files scanned, sent or arrived: `files_status` says how it stands.
    fn files_changed(&self);
    /// The account turned this device away for good: it was signed out from the aza app.
    fn signed_out(&self);
    /// `preferences` or `app_preferences` changed, here or on another device.
    fn settings_changed(&self);
    /// Something to say, in words for people.
    fn message(&self, text: String);
    /// Show a sign-in page.
    fn open_url(&self, url: String);
    fn secret(&self, key: String) -> Option<String>;
    fn set_secret(&self, key: String, value: Option<String>);
}

#[derive(Clone, Default, uniffi::Record)]
pub struct Config {
    /// Application Support, and Caches.
    pub data: String,
    pub cache: String,
    /// Where downloads go until another folder is chosen; none: in `data`.
    pub downloads: Option<String>,
    /// iPhone: where the Mac's files were put before there was a node.
    pub old_music: Option<String>,
    pub phone: bool,
    /// For tests: stand-ins for services, by name (`spotify-accounts`, `spotify`, `soundcloud`,
    /// `soundcloud-api`, `lyrics`, `lastfm`, `old-node`).
    pub instead: HashMap<String, String>,
}

pub(crate) const SPOTIFY_WEB: &str = "spotify.web";
pub(crate) const SPOTIFY_PLAYBACK: &str = "spotify.playback";

#[derive(uniffi::Object)]
pub struct StreamCore {
    pub(crate) config: Config,
    pub(crate) listener: Arc<dyn Listener>,
    pub(crate) rt: Handle,
    pub(crate) http: reqwest::Client,
    pub(crate) lib: Arc<Library>,
    pub(crate) files: Arc<Files>,
    pub(crate) player: OnceLock<Arc<Player>>,
    pub(crate) soundcloud: Arc<SoundCloud>,
    pub(crate) web: RwLock<Option<Arc<WebApi>>>,
    pub(crate) session: RwLock<Option<Arc<dyn Session>>>,
    pub(crate) connect: Arc<dyn Connect>,
    pub(crate) endpoints: auth::Endpoints,
    pub(crate) lastfm: RwLock<Option<Arc<LastFm>>>,
    pub(crate) account: Mutex<AccountState>,
    /// The `settings` records as last taken up.
    pub(crate) settings: Mutex<HashMap<String, Value>>,
    pub(crate) prefs: RwLock<Preferences>,
    pub(crate) device: String,
    pub(crate) downloads: Mutex<downloads::Queue>,
    pub(crate) download_added: Notify,
    pub(crate) copies: Mutex<playlists::Copies>,
    /// Something a page shows that isn't in the library: a copy's progress, a service switched.
    pub(crate) pages_moved: tokio::sync::watch::Sender<u64>,
    pub(crate) spotify_misses: Mutex<HashSet<String>>,
    pub(crate) search: Mutex<Option<tokio::task::AbortHandle>>,
    pub(crate) sign_in: Mutex<Option<tokio::task::AbortHandle>>,
    pub(crate) reconnecting: AtomicBool,
    pub(crate) refreshed: Mutex<Option<std::time::Instant>>,
    pub(crate) scan: Scan,
    pub(crate) sending: Notify,
    /// Files the engine hasn't been pointed at yet, and their bytes.
    pub(crate) to_give: Mutex<(u32, u64)>,
    /// How many files were still to be sent when the account said it's full; one fewer, and it has room again.
    pub(crate) full_at: Mutex<Option<u64>>,
    /// The network costs money or is meant to be spared.
    pub(crate) metered: std::sync::atomic::AtomicBool,
    /// Pages are being fetched before they're opened.
    pub(crate) ahead: std::sync::atomic::AtomicBool,
    pub(crate) syncing: Mutex<Option<tokio::task::JoinHandle<()>>>,
    pub(crate) files_problem: Mutex<Option<String>>,
    /// The song autoplay last looked for others after.
    autoplay_after: AtomicU64,
    place: std::fs::File,
    lyrics: PathBuf,
}

#[derive(Default)]
pub(crate) struct Scan {
    pub running: AtomicBool,
    pub again: AtomicBool,
    pub done: AtomicU32,
    pub total: AtomicU32,
}

pub(crate) fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

pub(crate) fn held<T: Clone>(m: &RwLock<T>) -> T {
    m.read().unwrap_or_else(|e| e.into_inner()).clone()
}

pub(crate) fn put<T>(m: &RwLock<T>, v: T) -> T {
    std::mem::replace(&mut *m.write().unwrap_or_else(|e| e.into_inner()), v)
}

/// Where the player gets songs. Weak: the player is the core's.
struct Shelves(Weak<StreamCore>);

impl Supply for Shelves {
    fn open(&self, track: &Track, still: &dyn Fn() -> bool) -> anyhow::Result<Opened> {
        self.0.upgrade().ok_or_else(|| anyhow::anyhow!("closing"))?.open_song(track, still, true)
    }

    fn prepare(&self, track: Arc<Track>) {
        if let Some(core) = self.0.upgrade() {
            core.prepare(&track);
        }
    }

    fn starts_at(&self, track: &Track) -> u32 {
        if !track.is_episode() {
            return 0;
        }
        match self.0.upgrade().and_then(|c| c.lib.episode(&track.id)) {
            Some((ms, false)) if ms + NEARLY < track.duration_ms => ms,
            _ => 0,
        }
    }
}

/// An episode with less than this left counts as heard.
const NEARLY: u32 = 15_000;

impl StreamCore {
    /// Opens the library and brings in what the app before this one left. `connect` makes
    /// Spotify's streaming sessions.
    pub async fn with(config: Config, listener: Arc<dyn Listener>, connect: Arc<dyn Connect>) -> anyhow::Result<Arc<StreamCore>> {
        let _ = rustls::crypto::aws_lc_rs::default_provider().install_default();
        let (data, cache) = (PathBuf::from(&config.data), PathBuf::from(&config.cache));
        for d in [&data, &cache, &cache.join("lyrics")] {
            std::fs::create_dir_all(d)?;
        }
        let rt = Handle::current();
        let http = reqwest::Client::builder().user_agent("Stream/2.0").connect_timeout(Duration::from_secs(8)).build()?;
        let (db, own) = crate::accounts::place(&data);
        let lib = Library::open(db, own);
        lib.sync.ready().await?;
        crate::accounts::begin(&data, &lib);
        crate::import::run(&lib, &config, &*listener).await?;

        let instead = |k: &str| config.instead.get(k).cloned();
        let device = match lib.get("device.id") {
            Some(d) => d,
            None => {
                let d = format!("{:016x}", rand::random::<u64>());
                lib.set("device.id", &d);
                d
            }
        };
        let own = auth::Endpoints::default();
        let endpoints = auth::Endpoints { accounts: instead("spotify-accounts").unwrap_or(own.accounts), api: instead("spotify").unwrap_or(own.api) };
        let downloads = lib.get("downloads.folder").or(config.downloads.clone()).map_or_else(|| data.join("Downloads"), PathBuf::from);
        let files = Files::new(lib.clone(), rt.clone(), downloads, cache.join("stream"));
        let soundcloud =
            Arc::new(SoundCloud::new(http.clone(), lib.clone(), instead("soundcloud"), instead("soundcloud-api"), cache.join("soundcloud-audio")));
        let place = std::fs::File::options().create(true).truncate(false).read(true).write(true).open(data.join("place"))?;
        let core = Arc::new(StreamCore {
            files,
            soundcloud,
            endpoints,
            connect,
            device,
            place,
            lyrics: cache.join("lyrics"),
            player: OnceLock::new(),
            web: RwLock::default(),
            session: RwLock::default(),
            lastfm: RwLock::default(),
            account: Mutex::default(),
            settings: Mutex::default(),
            prefs: RwLock::default(),
            downloads: Mutex::default(),
            download_added: Notify::new(),
            copies: Mutex::default(),
            pages_moved: Default::default(),
            spotify_misses: Mutex::default(),
            search: Mutex::default(),
            sign_in: Mutex::default(),
            reconnecting: false.into(),
            refreshed: Mutex::default(),
            scan: Scan::default(),
            sending: Notify::new(),
            to_give: Mutex::default(),
            full_at: Mutex::default(),
            metered: Default::default(),
            ahead: Default::default(),
            syncing: Mutex::default(),
            files_problem: Mutex::default(),
            autoplay_after: AtomicU64::new(0),
            rt,
            http,
            lib,
            listener,
            config,
        });
        let weak = Arc::downgrade(&core);
        let heard = weak.clone();
        let player = Player::new(
            Arc::new(Shelves(weak)),
            Arc::new(move |e| {
                if let Some(core) = heard.upgrade() {
                    core.on(e);
                }
            }),
        );
        core.restore(&player);
        let _ = core.player.set(player);
        core.take_settings(false);
        Ok(core)
    }

    /// Starts what goes on by itself: watching what other devices change, the accounts, the music
    /// folders and downloads left over.
    pub fn begin(self: &Arc<Self>) {
        self.date_old_playlists();
        self.watch();
        self.restore_accounts();
        self.clone().rescan();
        self.resume_downloads();
    }

    pub(crate) fn player(&self) -> &Arc<Player> {
        self.player.get().expect("set when it was opened")
    }

    pub(crate) fn prefs(&self) -> Preferences {
        held(&self.prefs)
    }

    pub(crate) fn say(&self, text: impl Into<String>) {
        self.listener.message(text.into());
    }

    pub(crate) fn pages_moved(&self) {
        self.pages_moved.send_modify(|n| *n += 1);
    }

    // ---- where it was left --------------------------------------------------------------------

    /// The queue is in the library. The place in it changes every few seconds while music plays:
    /// it's 16 bytes in a file of its own, which outlive the app and cost the disk nothing until
    /// the system writes them.
    fn restore(&self, player: &Player) {
        let Some(saved) = self.lib.get("queue").and_then(|q| serde_json::from_str::<Saved>(&q).ok()) else { return };
        let mut b = [0; 8];
        let _ = self.place.read_exact_at(&mut b, 0);
        let n = |i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
        let songs: HashMap<String, Arc<Track>> = self.lib.tracks(saved.ids.clone()).into_iter().map(|t| (t.id.clone(), Arc::new(t))).collect();
        player.restore(saved, n(0) as usize, n(4), |id| songs.get(id).cloned());
    }

    pub(crate) fn set_place(&self, index: u32, ms: u32) {
        let (i, m) = (index.to_le_bytes(), ms.to_le_bytes());
        let _ = self.place.write_all_at(&[i, m].concat(), 0);
    }

    // ---- the player ---------------------------------------------------------------------------

    fn on(self: &Arc<Self>, e: Event) {
        match e {
            Event::Changed => {
                let state = self.player().state();
                self.share_playing(&state);
                self.listener.player_changed(state);
            }
            Event::Queue(q) => self.lib.set_soon("queue", serde_json::to_string(&q).unwrap_or_default()),
            Event::Place { index, ms, track } => {
                self.set_place(index, ms);
                if track.is_episode() && ms > 0 {
                    self.lib.set_episode(&track.id, ms, ms + NEARLY >= track.duration_ms);
                }
            }
            Event::Began(track) => {
                self.autoplay_if_last();
                self.now_playing(&track);
            }
            Event::Counted { track, began } => self.add_play(&track, began),
            Event::Heard { track, began } => {
                if self.prefs().scrobbling {
                    self.lib.queue_scrobble(&track, began);
                    self.scrobble();
                }
            }
            Event::Finished(track) => {
                if track.is_episode() {
                    self.lib.set_episode(&track.id, 0, true);
                }
            }
            Event::Failed(why) => self.say(why),
        }
    }

    /// A song's sound, wherever it is. `elsewhere`: another copy of it will do.
    fn open_song(self: &Arc<Self>, t: &Track, still: &dyn Fn() -> bool, elsewhere: bool) -> anyhow::Result<Opened> {
        let loudness = self.prefs().normalization;
        let place = self.lib.place(&t.id).unwrap_or_default();
        let kept = self.files.kept(place.kept.as_deref());
        let ended = |p: &std::path::Path| p.extension().and_then(|e| e.to_str()).map(str::to_owned);
        match t.source {
            Source::Local => {
                let gain = if loudness { Gain::replay(place.gain, place.peak) } else { Gain::NONE };
                if let Some(path) = place.path.map(PathBuf::from).or(kept) {
                    let file = std::fs::File::open(&path).map_err(|_| anyhow::anyhow!("the file of “{}” isn't there", t.title))?;
                    return Ok(Opened { source: Box::new(file), ext: ended(&path), gain });
                }
                let hash = place.hash.ok_or_else(|| anyhow::anyhow!("the file of “{}” is missing", t.title))?;
                let rel = place.rel.unwrap_or_default();
                Ok(Opened { source: self.files.open(&hash, &rel, place.size)?, ext: ended(rel.as_ref()), gain })
            }
            Source::Spotify => {
                if let Some(path) = kept {
                    let gain = match (loudness, place.gain) {
                        (true, Some(db)) => Gain::spotify(db, place.peak.unwrap_or(1.0)),
                        _ => Gain::NONE,
                    };
                    return Ok(Opened { source: Box::new(std::fs::File::open(&path)?), ext: ended(&path), gain });
                }
                let session = self.session_soon(still)?.ok_or_else(|| anyhow::anyhow!("sign in to Spotify to play “{}”", t.title))?;
                session.open(&t.id, loudness, still)
            }
            Source::SoundCloud => {
                let (sc, id) = (self.soundcloud.clone(), t.id.clone());
                let got = crate::files::wait(&self.rt, async move { sc.audio(&id).await }, still);
                match got.ok_or_else(|| Unreachable("SoundCloud doesn't answer".into()))? {
                    Ok((path, ext)) => {
                        Ok(Opened { source: Box::new(crate::files::open_used(&path)?), ext: Some(ext.into()), gain: Gain::NONE })
                    }
                    Err(e) if e.is::<crate::soundcloud::Encrypted>() && elsewhere => {
                        let (me, t2) = (self.clone(), t.clone());
                        let other = crate::files::wait(&self.rt, async move { me.elsewhere(&t2).await }, still).flatten();
                        self.open_song(&other.ok_or_else(|| anyhow::anyhow!("SoundCloud only has “{}” encrypted", t.title))?, still, false)
                    }
                    Err(e) if e.chain().any(|c| c.is::<reqwest::Error>()) => Err(Unreachable("no connection to SoundCloud".into()).into()),
                    Err(e) => Err(e),
                }
            }
        }
    }

    fn prepare(self: &Arc<Self>, t: &Track) {
        let place = self.lib.place(&t.id).unwrap_or_default();
        if place.path.is_some() || self.files.kept(place.kept.as_deref()).is_some() {
            return;
        }
        match t.source {
            Source::Local => {
                if let Some(hash) = place.hash {
                    self.files.prepare(&hash, &place.rel.unwrap_or_default(), place.size);
                }
            }
            Source::Spotify => {
                if let Some(s) = held(&self.session) {
                    s.prepare(&t.id);
                }
            }
            Source::SoundCloud => {
                let (sc, id) = (self.soundcloud.clone(), t.id.clone());
                self.rt.spawn(async move { drop(sc.audio(&id).await) });
            }
        }
    }

    /// Spotify's session, waiting a while for one that's connecting. One whose connection broke is
    /// let go and another made: until then the way to the song is broken.
    fn session_soon(self: &Arc<Self>, still: &dyn Fn() -> bool) -> anyhow::Result<Option<Arc<dyn Session>>> {
        if self.listener.secret(SPOTIFY_PLAYBACK.into()).is_none() && held(&self.session).is_none() {
            return Ok(None);
        }
        self.reconnect();
        for _ in 0..128 {
            if let Some(s) = held(&self.session).filter(|s| s.is_live()) {
                return Ok(Some(s));
            }
            if !still() || !self.reconnecting.load(Ordering::Acquire) {
                break;
            }
            std::thread::sleep(Duration::from_millis(64));
        }
        match held(&self.session).filter(|s| s.is_live()) {
            Some(s) => Ok(Some(s)),
            None if self.listener.secret(SPOTIFY_PLAYBACK.into()).is_none() => Ok(None),
            None => Err(Unreachable("no connection to Spotify".into()).into()),
        }
    }

    /// On the queue's last song: asks Spotify what follows on, as its own apps do.
    fn autoplay_if_last(self: &Arc<Self>) {
        if !self.prefs().autoplay {
            return;
        }
        let found = self.player().queue(|q| {
            let now = q.current()?;
            // A podcast ends where it ends.
            if q.repeat || q.remaining() > 0 || now.track.is_episode() {
                return None;
            }
            let songs = q.entries[..=q.current].iter().rev().filter(|e| e.track.source == Source::Spotify);
            let recent: Vec<String> = songs.take(20).map(|e| e.track.id.clone()).collect();
            let context = q.context_id.clone().filter(|c| c.starts_with("spotify:") && !now.autoplay).or_else(|| recent.first().cloned())?;
            Some((now.key, context, recent))
        });
        let (Some((key, context, recent)), Some(session)) = (found, held(&self.session)) else { return };
        if self.autoplay_after.swap(key, Ordering::AcqRel) == key {
            return;
        }
        let me = self.clone();
        self.rt.spawn(async move {
            let Ok(rows) = session.follow_on(context, recent).await else { return };
            me.lib.streamed(&rows);
            let songs: Vec<Arc<Track>> = me.lib.tracks(rows.into_iter().map(|r| r.id).collect()).into_iter().map(Arc::new).collect();
            if !songs.is_empty() && me.player().queue(|q| q.current().is_some_and(|e| e.key == key) && q.remaining() == 0) {
                me.player().edit(|q| q.add_autoplay(songs));
            }
        });
    }

    // ---- Last.fm ------------------------------------------------------------------------------

    fn lastfm_session(&self) -> Option<(Arc<LastFm>, String)> {
        let key = lock(&self.settings).get("lastfm")?["key"].as_str()?.to_owned();
        Some((held(&self.lastfm)?, key))
    }

    fn now_playing(&self, t: &Arc<Track>) {
        let (Some((lf, key)), true) = (self.lastfm_session(), self.prefs().scrobbling) else { return };
        let t = t.clone();
        self.rt.spawn(async move { drop(lf.now_playing(&key, &t.artist, &t.title, &t.album, t.duration_ms / 1000).await) });
    }

    /// Sends what's waiting. Offline it waits for the next song.
    pub(crate) fn scrobble(self: &Arc<Self>) {
        let Some((lf, key)) = self.lastfm_session() else { return };
        let me = self.clone();
        self.rt.spawn(async move {
            loop {
                let some = me.lib.scrobbles();
                if some.is_empty() || lf.scrobble(&key, &some).await.is_err() {
                    break;
                }
                me.lib.scrobbled(some.iter().map(|s| s.n).collect());
            }
        });
    }

    pub(crate) fn lastfm_api(&self) -> String {
        self.config.instead.get("lastfm").cloned().unwrap_or_else(|| lastfm::API.into())
    }

    // ---- lyrics -------------------------------------------------------------------------------

    pub(crate) async fn find_lyrics(&self, t: Track) -> Option<Lyrics> {
        let path = lyrics::cache_path(&self.lyrics, &t.id);
        if let Some(known) = lyrics::read_cache(&path) {
            return known;
        }
        let place = self.lib.place(&t.id).unwrap_or_default();
        let file = place.path.map(PathBuf::from).or_else(|| self.files.kept(place.kept.as_deref())).filter(|_| t.source == Source::Local);
        let own = match file {
            Some(f) => tokio::task::spawn_blocking(move || lyrics::embedded(&f)).await.ok().flatten(),
            None => None,
        };
        // Nothing beats words timed in the file itself.
        if own.as_ref().is_some_and(|l| l.sync == LyricSync::Word) {
            lyrics::write_cache(&path, &own);
            return own;
        }
        let session = held(&self.session).filter(|_| t.source == Source::Spotify);
        let base = self.config.instead.get("lyrics").cloned().unwrap_or_else(|| lyrics::LRCLIB.into());
        let (spotify, lrclib) = tokio::join!(
            async { lyrics::from_spotify(&session?.lyrics(t.id.clone()).await?) },
            lyrics::lrclib(&self.http, &base, &t.artist, &t.title, &t.album, t.duration_ms)
        );
        // "None" is only worth remembering when LRCLIB said so.
        let sure = lrclib.is_ok();
        let best = lyrics::best([spotify, own, lrclib.ok().flatten()]);
        if sure || best.is_some() {
            lyrics::write_cache(&path, &best);
        }
        best
    }

    // ---- songs of a list ----------------------------------------------------------------------

    pub(crate) fn all_songs(&self, list: SongList, order: SongOrder) -> Vec<(String, Track)> {
        let l = lists::songs(&list, &order, &self.prefs());
        self.lib.read(move |db| l.all(db))
    }

    pub(crate) fn songs_of(&self, list: SongList) -> Vec<Track> {
        if let SongList::These { ids } = list {
            // Nothing to join, and the same song may be there twice.
            return self.lib.tracks(ids);
        }
        self.all_songs(list, SongOrder::default()).into_iter().map(|(_, t)| t).collect()
    }

    /// The songs of a list that isn't here yet are fetched first.
    pub(crate) async fn songs_or_fetch(self: &Arc<Self>, list: SongList) -> Result<Vec<Track>, CoreError> {
        let songs = self.songs_of(list.clone());
        match list {
            SongList::Of { id } if songs.is_empty() || !self.is_whole(&id) => {
                self.fetch_page(&id).await?;
                Ok(self.songs_of(SongList::Of { id }))
            }
            _ => Ok(songs),
        }
    }

    pub(crate) fn song_with_hash_or_id(&self, hash: Option<&str>, id: &str) -> Option<Track> {
        let (hash, id) = (hash.map(str::to_owned), id.to_owned());
        self.lib.read(move |db| {
            db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.hash = ?1 OR (?1 IS NULL AND t.id = ?2) ORDER BY t.path IS NULL LIMIT 1"), aza_store::rusqlite::params![hash, id], track)
        })
    }
}

impl Drop for StreamCore {
    fn drop(&mut self) {
        for t in [lock(&self.search).take(), lock(&self.sign_in).take()].into_iter().flatten() {
            t.abort();
        }
        if let Some(t) = lock(&self.syncing).take() {
            t.abort();
        }
    }
}
