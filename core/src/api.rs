//! What the apps call. Anything that reads the library is `async`: nothing here holds up the
//! main thread but the player's own few atomics.

use std::sync::{Arc, Weak};

use aza_store::{Query, View, Window};
use aza_store_swift::LiveCore;

use crate::core::{Config, Listener, StreamCore, held, lock, put};
use crate::lists;
use crate::output::{HEARD, stream_render};
use crate::player::Player;
use crate::spotify::librespot::Librespot;
use crate::types::*;

type Answer<T> = Result<T, CoreError>;

/// Rows a list starts with; `LiveCore.window` moves on.
const ROWS: u32 = 256;

#[uniffi::export(async_runtime = "tokio")]
impl StreamCore {
    #[uniffi::constructor]
    pub async fn open(config: Config, listener: Arc<dyn Listener>) -> Answer<Arc<Self>> {
        let connect = Librespot { cache: std::path::Path::new(&config.cache).join("spotify-audio"), most: crate::files::CACHE };
        Ok(Self::with(config, listener, Arc::new(connect)).await?)
    }

    /// After the app has shown itself: accounts, folders, downloads and sync go to work.
    pub async fn start(self: Arc<Self>) {
        self.begin();
    }

    // ---- lists --------------------------------------------------------------------------------

    /// A section of covers: id, kind, source, title, subtitle, art, downloaded, key, and more.
    pub async fn shelf(&self, shelf: Shelf, find: String) -> Arc<LiveCore> {
        LiveCore::of(self.lib.store.live([lists::shelf(shelf, &find, &self.prefs()).view(ROWS)]))
    }

    /// Songs: id, source, title, artist, artist_id, artists (JSON), album, album_id, art, length in
    /// ms, track, disc, quality, downloaded, remote, key.
    pub async fn songs(&self, list: SongList, order: SongOrder) -> Arc<LiveCore> {
        LiveCore::of(self.lib.store.live([lists::songs(&list, &order, &self.prefs()).view(ROWS)]))
    }

    /// Some rows of a list as it's shown, by their places: those picked, to copy, move or play.
    pub async fn rows(&self, list: SongList, order: SongOrder, at: Vec<u32>) -> Vec<SongRow> {
        let all = self.all_songs(list, order);
        at.into_iter().filter_map(|i| all.get(i as usize)).map(|(key, track)| SongRow { key: key.clone(), track: track.clone() }).collect()
    }

    /// Plays on every device, newest first: `songs`' columns, then Unix seconds, device, playable.
    pub async fn history(&self) -> Arc<LiveCore> {
        LiveCore::of(self.lib.store.live([lists::history(&self.device).view(ROWS)]))
    }

    /// The days of [`history`](Self::history), newest first: where each begins.
    pub async fn history_days(&self) -> Vec<HistoryDay> {
        days(&self.lib)
    }

    pub async fn home(self: Arc<Self>) -> Arc<HomeFeed> {
        let me = self.device.clone();
        let live = self.lib.store.live([
            all("SELECT id AS key, position, item, hash FROM pins", vec![], "key"),
            all("SELECT id AS key, item, at FROM recents", vec![], "key"),
            lists::history(&me).view(ROWS),
        ]);
        Arc::new(HomeFeed(Feed::new(&self, live)))
    }

    /// An album's, playlist's, artist's or podcast's page. `refresh` it as it's shown.
    pub async fn page(self: Arc<Self>, id: String) -> Arc<PageFeed> {
        let list = lists::songs(&SongList::Of { id: id.clone() }, &SongOrder::default(), &self.prefs());
        let n = list.values.len() + 1;
        let mut values = list.values;
        values.push(id.clone().into());
        let sums = format!("SELECT ?{n} AS key, count(*) AS c, sum(ms) AS s, sum(downloaded) AS d, sum(coming) AS w FROM ({})", list.sql);
        let bare = id.strip_prefix("stream:playlist:").unwrap_or(&id).to_owned();
        let of = |sql: &str, id: &str| all(sql, vec![id.to_owned().into()], "key");
        let live = self.lib.store.live([
            all(&sums, values, "key"),
            all("SELECT id AS key, item FROM pins", vec![], "key"),
            of("SELECT id AS key, json, at FROM pages WHERE id = ?1", &id),
            of("SELECT id AS key, title, artist, art, year, saved, whole FROM albums WHERE id = ?1", &id),
            of("SELECT id AS key, name, art, saved FROM artists WHERE id = ?1", &id),
            of("SELECT id AS key, title, art, description, saved FROM shows WHERE id = ?1", &id),
            of("SELECT id AS key, name, owner, art, description FROM lists WHERE id = ?1", &id),
            of("SELECT id AS key, name, spotify, soundcloud FROM playlists WHERE id = ?1", &bare),
            of("SELECT e.id AS key, e.ms AS ms, e.played AS played FROM episodes e JOIN tracks t ON t.id = e.id WHERE t.album_id = ?1", &id),
        ]);
        Arc::new(PageFeed { id, feed: Feed::new(&self, live) })
    }

    pub async fn track(&self, id: String) -> Option<Track> {
        self.lib.track(&id)
    }

    /// Any one thing by its ID, as a tile shows it.
    pub async fn item(&self, id: String) -> Option<Item> {
        self.lib.item(&id)
    }

    // ---- search -------------------------------------------------------------------------------

    /// What's stored here, at once.
    pub async fn search_library(&self, query: String, filter: SearchFilter) -> Vec<Item> {
        self.search_here(&query, filter)
    }

    /// Every service that's on. Another search stops this one, which then finds nothing.
    pub async fn search(self: Arc<Self>, query: String, filter: SearchFilter) -> SearchResults {
        let me = self.clone();
        let task = self.rt.spawn(async move { me.search_everywhere(&query, filter).await });
        if let Some(before) = lock(&self.search).replace(task.abort_handle()) {
            before.abort();
        }
        task.await.unwrap_or_default()
    }

    /// What was picked from results lately, newest first.
    pub async fn picked(&self) -> Vec<Item> {
        self.lib.picked()
    }

    pub async fn pick(&self, item: Item) {
        self.lib.add_picked(&item);
    }

    /// One of them, or all.
    pub async fn forget_picked(&self, id: Option<String>) {
        self.lib.forget_picked(id);
    }

    // ---- playing ------------------------------------------------------------------------------

    /// Plays a list as it's shown, from the row with this key. `from`: what it's a list of.
    pub async fn play(self: Arc<Self>, list: SongList, order: SongOrder, key: Option<String>, from: Option<Item>, shuffle: bool) -> Answer<()> {
        let mut songs = self.all_songs(list.clone(), order.clone());
        if songs.is_empty()
            && let SongList::Of { id } = &list
        {
            self.fetch_page(id).await?;
            songs = self.all_songs(list, order);
        }
        if songs.is_empty() {
            return Err(CoreError::NotFound);
        }
        // Shuffled without a song picked, any may be first.
        let start = match key {
            Some(k) => songs.iter().position(|(s, _)| *s == k).unwrap_or(0),
            None if shuffle => rand::random_range(0..songs.len()),
            None => 0,
        };
        if let Some(i) = &from {
            self.lib.add_recent(i);
        }
        let (title, id) = from.map(|i| (i.title, i.id)).unzip();
        self.player().play(songs.into_iter().map(|(_, t)| Arc::new(t)).collect(), start, title, id, shuffle);
        Ok(())
    }

    /// Plays a tile: a song, or all of an album, playlist or artist; of a podcast, the newest
    /// episode not heard to its end.
    pub async fn play_item(self: Arc<Self>, id: String, shuffle: bool) -> Answer<()> {
        let kind = id.split(':').nth(1).unwrap_or("").to_owned();
        if matches!(kind.as_str(), "track" | "episode") {
            return self.play(SongList::These { ids: vec![id] }, SongOrder::default(), None, None, false).await;
        }
        let list = SongList::Of { id: id.clone() };
        let songs = self.songs_or_fetch(list.clone()).await?;
        let from = self.lib.item(&id);
        if kind == "show" {
            let next = songs.iter().find(|t| !self.lib.episode(&t.id).is_some_and(|e| e.1)).or(songs.first()).ok_or(CoreError::NotFound)?;
            return self.play(SongList::These { ids: vec![next.id.clone()] }, SongOrder::default(), None, from, false).await;
        }
        self.play(list, SongOrder::default(), None, from, shuffle).await
    }

    pub async fn play_next(self: Arc<Self>, songs: SongList) -> Answer<()> {
        let songs = self.songs_or_fetch(songs).await?;
        self.add(songs, |q, s| q.play_next(s));
        Ok(())
    }

    pub async fn play_later(self: Arc<Self>, songs: SongList) -> Answer<()> {
        let songs = self.songs_or_fetch(songs).await?;
        self.add(songs, |q, s| q.play_later(s));
        Ok(())
    }

    pub fn state(&self) -> PlayerState {
        self.player().state()
    }
    pub fn position_ms(&self) -> u32 {
        self.player().position_ms()
    }
    pub fn toggle(&self) {
        self.player().toggle();
    }
    pub fn pause(&self) {
        self.player().pause();
    }
    pub fn resume(&self) {
        self.player().resume();
    }
    pub fn next(&self) {
        self.player().next();
    }
    /// The songs a swipe goes to.
    pub fn beside(&self) -> Beside {
        let (before, after) = self.player().beside();
        Beside { before: before.map(|t| (*t).clone()), after: after.map(|t| (*t).clone()) }
    }
    /// The song before, wherever this one is.
    pub fn back(&self) {
        self.player().back();
    }
    pub fn previous(&self) {
        self.player().previous();
    }
    pub fn seek(&self, ms: u32) {
        self.player().seek(ms);
    }
    pub fn set_shuffle(&self, on: bool) {
        self.player().edit(|q| q.set_shuffle(on));
    }
    pub fn set_repeat(&self, on: bool) {
        self.player().edit(|q| q.repeat = on);
    }

    pub fn queue(&self) -> QueueSnapshot {
        self.player().queue(|q| q.snapshot())
    }
    pub fn queue_remove(&self, keys: Vec<u64>) {
        self.player().edit(|q| q.remove(&keys));
    }
    /// To before another, or to the end.
    pub fn queue_move(&self, key: u64, before: Option<u64>) {
        self.player().edit(|q| q.move_to(key, before));
    }
    /// Clears the songs added.
    pub fn queue_clear(&self) {
        self.player().edit(|q| q.clear_added());
    }
    pub fn queue_jump(&self, key: u64) {
        self.player().jump(key);
    }

    /// A Spotify song carried on from another device.
    pub async fn hand_off(self: Arc<Self>, track: String, ms: u32, context: Option<String>) -> Answer<()> {
        self.hand_over(&track, ms, context).await
    }

    pub async fn lyrics(&self, track: Track) -> Option<Lyrics> {
        self.find_lyrics(track).await
    }

    // ---- the device ---------------------------------------------------------------------------

    /// What the audio device pulls from. Keep it as long as the device may.
    pub fn sound(&self) -> Arc<Sound> {
        Arc::new(Sound(self.player().clone()))
    }

    // ---- library ------------------------------------------------------------------------------

    pub async fn refresh_library(self: Arc<Self>, force: bool) -> Answer<()> {
        self.fetch_library(force).await
    }

    /// Saves an album or podcast, or follows an artist.
    pub async fn set_saved(&self, id: String, saved: bool) -> Answer<()> {
        self.save(&id, saved).await
    }

    pub async fn set_pinned(&self, item: Item, pinned: bool) {
        self.unpin(&item.id);
        if pinned {
            self.pin(item);
        }
    }

    // ---- playlists ----------------------------------------------------------------------------

    pub async fn create_playlist(self: Arc<Self>, name: String, copies: Vec<Service>, songs: Option<SongList>) -> Answer<Item> {
        let songs = match songs {
            Some(s) => self.songs_or_fetch(s).await?,
            None => vec![],
        };
        Ok(self.new_playlist(&name, &copies, &songs))
    }
    pub async fn import_from_link(self: Arc<Self>, link: String, copies: Vec<Service>) -> Answer<Item> {
        self.import_playlist(&link, copies).await
    }
    pub async fn rename(self: Arc<Self>, playlist: String, name: String) {
        self.rename_playlist(&playlist, &name);
    }
    pub async fn delete(&self, playlist: String) {
        self.delete_playlist(&playlist);
    }
    pub async fn add_songs(self: Arc<Self>, playlist: String, songs: SongList) -> Answer<()> {
        let songs = self.songs_or_fetch(songs).await?;
        self.add_to_playlist(&playlist, &songs);
        Ok(())
    }
    /// By the keys of their rows in the playlist's `songs`.
    pub async fn remove_songs(self: Arc<Self>, playlist: String, keys: Vec<String>) {
        self.remove_from_playlist(&playlist, keys);
    }
    pub async fn move_song(self: Arc<Self>, playlist: String, key: String, before: Option<String>) {
        self.move_in_playlist(&playlist, key, before);
    }
    /// Keeps it on a service too, or stops; the copy there stays, as yours.
    pub async fn set_copy_on(self: Arc<Self>, playlist: String, service: Service, on: bool) {
        self.keep_copy(&playlist, service, on);
    }

    // ---- downloads and files ------------------------------------------------------------------

    pub async fn download(self: Arc<Self>, songs: SongList) -> Answer<()> {
        let songs = self.songs_or_fetch(songs).await?;
        self.download_songs(songs.into_iter().map(|t| t.id).collect())
    }
    pub async fn remove_download(&self, songs: SongList) {
        self.remove_downloads(self.songs_of(songs).into_iter().map(|t| t.id).collect());
    }
    pub async fn stop_downloads(&self) {
        self.cancel_downloads();
    }
    pub fn download_status(&self) -> DownloadStatus {
        lock(&self.downloads).status()
    }

    /// A song's file here, for Show in Finder.
    pub async fn file_path(&self, track: String) -> Option<String> {
        let p = self.lib.place(&track)?;
        let path = p.path.map(Into::into).or_else(|| self.files.kept(p.kept.as_deref()))?;
        path.exists().then(|| path.display().to_string())
    }

    pub async fn folders(&self) -> Folders {
        Folders { covers: self.lib.files.display().to_string(), downloads: self.files.downloads().display().to_string(), music: self.music_folders() }
    }
    pub async fn set_music_folders(self: Arc<Self>, folders: Vec<String>) {
        self.lib.set("folders", &serde_json::to_string(&folders).unwrap_or_default());
        self.rescan();
    }
    /// Files changed in them.
    pub async fn scan(self: Arc<Self>) {
        self.rescan();
    }
    /// Moves what's downloaded there, and keeps new downloads there.
    pub async fn set_downloads_folder(self: Arc<Self>, folder: String) {
        self.lib.set("downloads.folder", &folder);
        let me = self.clone();
        let _ = tokio::task::spawn_blocking(move || {
            me.files.move_downloads(folder.into());
            // Songs in the old one may be inside a music folder, and the new one may be.
            me.rescan();
        })
        .await;
    }
    pub async fn files_status(&self) -> FilesStatus {
        self.files_state().await
    }

    // ---- accounts and settings ----------------------------------------------------------------

    /// Signed in with aza: keeps this device and the account the same. `client`: an `AzaClient`'s
    /// `uniffiCloneHandle()`, which this takes over.
    pub async fn connect(self: Arc<Self>, client: u64) -> Answer<()> {
        // SAFETY: a handle is `Arc::into_raw` of the one library both are in.
        let client = unsafe { Arc::from_raw(client as *const aza_kit::AzaClient) };
        let identity = client.identity().await.ok_or_else(|| failed("not signed in"))?;
        if !self.is_for(&identity)? {
            return Err(CoreError::OtherAccount);
        }
        let journal = client.journal().await.map_err(failed)?;
        self.bring_back();
        self.use_old_node(client);
        self.follow(identity, journal);
        Ok(())
    }
    /// Signed out: this device keeps its own files, and stops following the account.
    pub async fn disconnect(&self) {
        self.unfollow();
        self.put_away();
        put(&self.files.old, None);
    }
    /// The app came forward, or the network is back.
    pub fn wake(self: Arc<Self>) {
        self.lib.sync.wake();
        self.download_added.notify_one();
        let me = self.clone();
        self.rt.spawn(async move { drop(me.fetch_library(false).await) });
    }
    /// Whether the network costs money or is meant to be spared.
    pub fn set_metered(&self, on: bool) {
        self.metered.store(on, std::sync::atomic::Ordering::Relaxed);
    }
    /// The app is being left: sends what's waiting, and lets go of the library's files.
    pub async fn leave(&self) {
        // With no account to send to, a flush would wait for one.
        if lock(&self.syncing).is_some() {
            let _ = tokio::time::timeout(std::time::Duration::from_secs(8), self.lib.sync.flush()).await;
        }
        if self.player().status() != PlaybackStatus::Playing {
            let _ = self.lib.store.release().await;
        }
    }

    pub fn account(&self) -> AccountState {
        lock(&self.account).clone()
    }
    pub async fn set_spotify_client_id(self: Arc<Self>, id: String) {
        let id = id.trim().to_owned();
        self.change_settings(vec![("spotifyClientId".into(), (!id.is_empty()).then(|| id.into()))]);
    }
    /// Does the steps still missing, each shown in `account().sign_in`.
    pub async fn spotify_sign_in(self: Arc<Self>) -> Answer<()> {
        self.sign_in_spotify().await
    }
    pub fn spotify_cancel(&self) {
        self.cancel_spotify();
    }
    pub async fn spotify_sign_out(&self) {
        self.sign_out_spotify();
    }
    pub async fn soundcloud_sign_in(self: Arc<Self>, token: String) -> Answer<()> {
        self.sign_in_soundcloud(token).await
    }
    pub async fn soundcloud_sign_out(self: Arc<Self>) {
        self.change_settings(vec![("soundcloud".into(), None)]);
    }
    pub async fn set_lastfm_key(self: Arc<Self>, key: String, secret: String) {
        self.change_settings(vec![("lastfmApi".into(), Some(Self::lastfm_settings(&key, &secret)))]);
    }
    /// Opens Last.fm's approval page, and waits for it.
    pub async fn lastfm_sign_in(self: Arc<Self>) -> Answer<()> {
        self.sign_in_lastfm().await
    }
    pub async fn lastfm_sign_out(self: Arc<Self>) {
        self.change_settings(vec![("lastfm".into(), None)]);
    }

    pub fn preferences(&self) -> Preferences {
        self.prefs()
    }
    pub async fn set_preferences(self: Arc<Self>, p: Preferences) {
        self.set_prefs(&p);
    }
    /// The app's own preferences that follow you, each a JSON value.
    pub fn app_preferences(&self) -> std::collections::HashMap<String, String> {
        self.app_prefs()
    }
    pub async fn set_app_preference(self: Arc<Self>, key: String, json: Option<String>) {
        let v = json.and_then(|j| serde_json::from_str(&j).ok());
        self.change_settings(vec![(format!("app.{key}"), v)]);
    }
}

impl StreamCore {
    /// Where your files were before the account had them, until every device was updated.
    pub fn use_old_node(&self, who: Arc<dyn crate::old_node::Proves>) {
        let base = self.config.instead.get("old-node").cloned().unwrap_or_else(|| crate::old_node::URL.into());
        put(&self.files.old, Some(Arc::new(crate::old_node::OldNode::new(self.http.clone(), base, who))));
    }

    fn add(&self, songs: Vec<Track>, f: impl FnOnce(&mut crate::queue::Queue, Vec<Arc<Track>>)) {
        let songs: Vec<Arc<Track>> = songs.into_iter().map(Arc::new).collect();
        if songs.is_empty() {
            return;
        }
        if self.player().queue(|q| q.entries.is_empty()) {
            return self.player().play(songs, 0, None, None, false);
        }
        self.player().edit(|q| f(q, songs));
    }
}

/// The core's end of the audio device.
#[derive(uniffi::Object)]
pub struct Sound(Arc<Player>);

#[uniffi::export]
impl Sound {
    /// `uint32_t (*)(const void *sound, float *left, float *right, uint32_t frames)`: fills both
    /// channels and answers how many frames were real. For the device's own thread.
    pub fn render(&self) -> u64 {
        stream_render as *const () as usize as u64
    }
    /// Its first argument. Good while this object is.
    pub fn address(&self) -> u64 {
        Arc::as_ptr(&self.0.out) as usize as u64
    }
    /// The device's rate, and how long its sound takes to the ear.
    pub fn set_device(&self, rate: u32, latency_ms: u32) {
        self.0.set_device(rate, latency_ms);
    }
    /// 0 to 1, for a device whose own volume isn't used.
    pub fn set_volume(&self, volume: f32) {
        self.0.out.set_volume(volume);
    }
    /// Keeps the last frames heard, while something on screen moves with them.
    pub fn watch(&self, on: bool) {
        self.0.out.watch(on);
    }
    /// The last 4,096 frames heard as one channel, before the volume, oldest first: `Float`s.
    pub fn heard(&self) -> Vec<u8> {
        let mut out = vec![0f32; HEARD];
        self.0.out.recent(&mut out);
        out.iter().flat_map(|f| f.to_le_bytes()).collect()
    }
    /// Frames that were silent because a song hadn't come: for tests and the log.
    pub fn missed(&self) -> u64 {
        self.0.out.missed()
    }
}

pub(crate) fn days(lib: &crate::library::Library) -> Vec<HistoryDay> {
    let sql = "SELECT date(at, 'unixepoch', 'localtime') AS day, count(*) FROM plays GROUP BY day ORDER BY day DESC";
    lib.read(|db| db.query(sql, (), |r| Ok(HistoryDay { day: r.get(0)?, plays: r.get(1)? })))
}

fn all(sql: &str, values: Vec<aza_store::rusqlite::types::Value>, key: &str) -> View {
    View::new(Query::new(sql, values).key(key).oldest(key), Window::At { offset: 0, limit: 1024 })
}

/// Something worked out from several tables, again whenever one of them changed.
struct Feed<T> {
    core: Weak<StreamCore>,
    live: tokio::sync::Mutex<(aza_store::Live, tokio::sync::watch::Receiver<u64>)>,
    last: std::sync::Mutex<Option<T>>,
}

impl<T: Clone + PartialEq> Feed<T> {
    fn new(core: &Arc<StreamCore>, live: aza_store::Live) -> Feed<T> {
        Feed { core: Arc::downgrade(core), live: tokio::sync::Mutex::new((live, core.pages_moved.subscribe())), last: Default::default() }
    }

    /// Waits until `f` answers something it didn't last time. `None` once the core is gone.
    async fn next(&self, f: impl Fn(&StreamCore) -> Option<T>) -> Option<T> {
        let mut g = self.live.lock().await;
        let (live, moved) = &mut *g;
        loop {
            tokio::select! {
                u = live.next() => drop(u?.ok()?),
                m = moved.changed() => m.ok()?,
            }
            let new = f(&*self.core.upgrade()?);
            let mut last = lock(&self.last);
            if new.is_some() && *last != new {
                last.clone_from(&new);
                return new;
            }
        }
    }
}

#[derive(uniffi::Object)]
pub struct HomeFeed(Feed<Home>);

#[uniffi::export(async_runtime = "tokio")]
impl HomeFeed {
    /// Home as it is, then each time it changed. It never fails: only a call that can is let go of
    /// when the Swift task that waits for it is cancelled.
    pub async fn next(&self) -> Answer<Option<Home>> {
        let home = |c: &StreamCore| {
            let (me, prefs) = (c.device.clone(), c.prefs());
            Some(c.lib.read(move |db| lists::home(db, &me, &prefs)))
        };
        Ok(self.0.next(home).await)
    }
}

#[derive(uniffi::Object)]
pub struct PageFeed {
    id: String,
    feed: Feed<Page>,
}

#[uniffi::export(async_runtime = "tokio")]
impl PageFeed {
    /// The page as it's known here, then each time it changed. It waits while nothing is known.
    pub async fn next(&self) -> Answer<Option<Page>> {
        Ok(self.feed.next(|c| PageFeed::read(c, &self.id)).await)
    }

    /// Asks its service for it. An error only matters while there's no page.
    pub async fn refresh(&self) -> Answer<()> {
        let core = self.feed.core.upgrade().ok_or(CoreError::NotFound)?;
        core.fetch_page(&self.id).await?;
        // Nobody to ask for your own music: what isn't here isn't coming.
        let (id, prefs) = (self.id.clone(), core.prefs());
        if id.starts_with("local:") && core.lib.read(move |db| lists::page(db, &id, &prefs)).is_none() {
            return Err(CoreError::NotFound);
        }
        Ok(())
    }
}

impl PageFeed {
    pub(crate) fn read(c: &StreamCore, id: &str) -> Option<Page> {
        let (of, prefs) = (id.to_owned(), c.prefs());
        let mut p = c.lib.read(move |db| lists::page(db, &of, &prefs))?;
        p.current = lock(&c.downloads).status().current.filter(|_| p.coming > 0);
        if id.starts_with(crate::playlists::PREFIX) {
            p.copies = c.copies_of(id);
        }
        Some(p)
    }
}

/// The same lists without a window, for tests.
#[doc(hidden)]
impl StreamCore {
    /// Whether every song's file is here or known to be in the account.
    pub async fn all_sent(&self) -> bool {
        for hash in self.lib.read(|db| db.query("SELECT id FROM songs", (), |r| r.get::<_, String>(0))) {
            if !matches!(self.lib.sync.file(&hash).await, Ok(aza_sync::FileState::Here(_) | aza_sync::FileState::Remote { .. })) {
                return false;
            }
        }
        true
    }

    pub fn is_connected(&self) -> bool {
        held(&self.session).is_some()
    }

    pub fn listed(&self, list: SongList, order: SongOrder) -> Vec<(String, Track)> {
        self.all_songs(list, order)
    }

    pub fn covers(&self, shelf: Shelf, find: &str) -> Vec<Item> {
        let l = lists::shelf(shelf, find, &self.prefs());
        self.lib.read(move |db| db.query(&l.ordered(), aza_store::rusqlite::params_from_iter(&l.values), crate::library::item))
    }

    pub fn plays(&self) -> Vec<Play> {
        let l = lists::history(&self.device);
        self.lib.read(move |db| db.query(&l.ordered(), aza_store::rusqlite::params_from_iter(&l.values), lists::play))
    }
}
