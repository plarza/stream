//! What stays the same on every device signed in to one aza account: settings, pins, plays,
//! what's playing, and your files.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::time::Duration;

use aza_store::{Query, View, Window};
use aza_sync::Order;
use aza_sync::log::Log;
use serde_json::{Value, json};

use crate::core::{StreamCore, held, lock, put};
use crate::files::hash_file;
use crate::lastfm::LastFm;
use crate::library::{FileSong, Moves, remote_id};
use crate::scan;
use crate::types::*;

/// What's playing, as other devices read it.
#[derive(Clone, Debug, serde::Serialize, serde::Deserialize)]
struct NowPlaying {
    track: Track,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    hash: Option<String>,
    position_ms: u32,
    /// Unix milliseconds the position was taken.
    at_ms: i64,
    playing: bool,
    device: String,
}

impl StreamCore {
    /// Follows what changes in the library, whichever device changed it.
    pub(crate) fn watch(self: &Arc<Self>) {
        let one = |sql: &str, key: &str, limit| View::new(Query::new(sql, []).key(key).oldest(key), Window::At { offset: 0, limit });
        let mut live = self.lib.store.live([
            one("SELECT id, value FROM settings", "id", 1024),
            one("SELECT id, state FROM playing", "id", 1),
            one("SELECT hash FROM arrived", "hash", 1),
        ]);
        let weak = Arc::downgrade(self);
        self.rt.spawn(async move {
            while let Some(Ok(u)) = live.next().await {
                let Some(me) = weak.upgrade() else { return };
                let _ = tokio::task::spawn_blocking(move || {
                    for c in u.changes {
                        match c.view {
                            0 => me.take_settings(true),
                            1 => me.take_playing(),
                            _ => me.take_songs(),
                        }
                    }
                })
                .await;
            }
        });
    }

    // ---- settings -----------------------------------------------------------------------------

    fn read_settings(&self) -> HashMap<String, Value> {
        let rows = self.lib.read(|db| db.query("SELECT id, value FROM settings", (), |r| Ok((r.get::<_, String>(0)?, r.get::<_, Option<String>>(1)?))));
        rows.into_iter().filter_map(|(k, v)| Some((k, serde_json::from_str(&v?).ok()?))).collect()
    }

    /// Takes up the settings as they are now. `tell`: the app hears of it.
    pub(crate) fn take_settings(self: &Arc<Self>, tell: bool) {
        let new = self.read_settings();
        let old = std::mem::replace(&mut *lock(&self.settings), new.clone());
        if tell && new == old {
            return;
        }
        // A switch is there only when it isn't at its default.
        let switches: serde_json::Map<String, Value> = new.iter().filter(|(k, _)| !k.contains('.')).map(|(k, v)| (k.clone(), v.clone())).collect();
        let prefs: Preferences = serde_json::from_value(Value::Object(switches)).unwrap_or_default();
        let services = self.prefs().services_off != prefs.services_off;
        put(&self.prefs, prefs.clone());
        if services {
            if !prefs.is_on(Service::Spotify) {
                put(&self.session, None);
                lock(&self.account).spotify_playback = false;
            } else {
                self.reconnect();
            }
            self.pages_moved();
        }
        let text = |k: &str, f: &str| new.get(k).and_then(|v| v[f].as_str()).map(str::to_owned);
        let api = text("lastfmApi", "key").zip(text("lastfmApi", "secret"));
        if new.get("lastfmApi") != old.get("lastfmApi") || held(&self.lastfm).is_none() {
            put(&self.lastfm, api.map(|(k, s)| Arc::new(LastFm::new(self.http.clone(), self.lastfm_api(), k, s))));
        }
        let sc = text("soundcloud", "token");
        let gone = sc.is_none() && old.contains_key("soundcloud");
        self.soundcloud.set_token(sc.clone());
        if gone {
            self.lib.save_lists("soundcloud:", vec![]);
        }
        {
            let mut a = lock(&self.account);
            a.spotify_client_id = new.get("spotifyClientId").and_then(Value::as_str).filter(|s| !s.is_empty()).map(str::to_owned);
            a.lastfm_user = text("lastfm", "name").filter(|_| new.contains_key("lastfm"));
            a.lastfm_key = new.contains_key("lastfmApi");
            a.soundcloud_user = sc.map(|_| text("soundcloud", "name").unwrap_or_else(|| "SoundCloud".into()));
        }
        if tell {
            self.tell_account();
            self.listener.settings_changed();
        }
    }

    /// Changes settings, by key; `None` puts one back to its default.
    pub(crate) fn change_settings(self: &Arc<Self>, changes: Vec<(String, Option<Value>)>) {
        self.lib.share(move |tx| {
            for (k, v) in &changes {
                match v {
                    Some(v) => drop(tx.insert("settings", k, [("value", v.to_string().into())])?),
                    None => drop(tx.erase("settings", k)?),
                }
            }
            Ok(())
        });
        self.take_settings(true);
    }

    pub(crate) fn set_prefs(self: &Arc<Self>, p: &Preferences) {
        let as_map = |p: &Preferences| match serde_json::to_value(p) {
            Ok(Value::Object(m)) => m,
            _ => Default::default(),
        };
        let (now, new, default) = (as_map(&self.prefs()), as_map(p), as_map(&Preferences::default()));
        let changed = new.into_iter().filter(|(k, v)| now.get(k) != Some(v));
        let changes = changed.map(|(k, v)| if default.get(&k) == Some(&v) { (k, None) } else { (k, Some(v)) }).collect();
        self.change_settings(changes);
    }

    /// The app's own preferences that follow you: `app.<key>`, each a JSON value.
    pub(crate) fn app_prefs(&self) -> HashMap<String, String> {
        lock(&self.settings).iter().filter_map(|(k, v)| Some((k.strip_prefix("app.")?.to_owned(), v.to_string()))).collect()
    }

    // ---- pins ---------------------------------------------------------------------------------

    /// A pin goes by a file's hash, since its ID is another on each device.
    pub(crate) fn pin(&self, mut item: Item) {
        let hash = (item.kind == ItemKind::Track && item.source == Source::Local).then(|| self.hash_now(&item.id)).flatten();
        if let Some(h) = &hash {
            item.id = remote_id(h);
        }
        item.art = item.art.filter(|a| a.starts_with("http"));
        item.downloaded = false;
        let id = item.id.replace('/', "%2F");
        let json = serde_json::to_string(&item).unwrap_or_default();
        self.lib.share(move |tx| {
            let last = tx.store()?.one("SELECT max(position) FROM pins", (), |r| r.get::<_, Option<String>>(0))?.flatten();
            let place = Order::between(last.as_deref(), None);
            tx.insert("pins", &id, [("position", place.into()), ("item", json.into()), ("hash", hash.into())])
        });
    }

    pub(crate) fn unpin(&self, id: &str) {
        let (id, hash) = (id.to_owned(), self.lib.hash_of(id));
        self.lib.share(move |tx| {
            let all = tx.store()?.query("SELECT id, item ->> 'id', hash FROM pins", (), |r| {
                Ok((r.get::<_, String>(0)?, r.get::<_, Option<String>>(1)?, r.get::<_, Option<String>>(2)?))
            })?;
            for (row, item, h) in all {
                if item.as_deref() == Some(&id) || hash.is_some() && h == hash {
                    tx.erase("pins", &row)?;
                }
            }
            Ok(())
        });
    }

    /// Pins of albums and artists that go by another ID now follow them.
    fn repin(&self, moves: Moves) {
        if moves.is_empty() {
            return;
        }
        self.lib.share(move |tx| {
            for (old, new) in &moves {
                let was = tx.store()?.one("SELECT position, item FROM pins WHERE id = ?1", [old], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)))?;
                let Some((position, item)) = was else { continue };
                let mut item: Value = serde_json::from_str(&item).unwrap_or_default();
                item["id"] = new.as_str().into();
                tx.erase("pins", old)?;
                tx.insert("pins", new, [("position", position.into()), ("item", item.to_string().into())])?;
            }
            Ok(())
        });
    }

    // ---- plays, and what's playing ------------------------------------------------------------

    fn device_name(&self) -> &'static str {
        if self.config.phone { "iPhone" } else { "Mac" }
    }

    pub(crate) fn add_play(&self, t: &Track, began: i64) {
        let hash = (t.source == Source::Local).then(|| self.lib.hash_of(&t.id)).flatten();
        let (id, name) = (format!("{}/{began}", self.device), self.device_name());
        let json = serde_json::to_string(t).unwrap_or_default();
        self.lib.share(move |tx| {
            tx.insert("plays", &id, [("device", name.into()), ("at", began.into()), ("track", json.into()), ("hash", hash.into())])
        });
    }

    fn last_playing(&self) -> Option<NowPlaying> {
        serde_json::from_str(&self.lib.get("playing.last")?).ok()
    }

    /// Tells other devices of another song, a pause, or a jump.
    pub(crate) fn share_playing(&self, s: &PlayerState) {
        let Some(track) = s.track.clone() else { return };
        let playing = s.status == PlaybackStatus::Playing;
        if let Some(l) = self.last_playing() {
            let expected = i64::from(l.position_ms) + if l.playing { s.at_ms - l.at_ms } else { 0 };
            if l.track.id == track.id && l.playing == playing && (expected - i64::from(s.position_ms)).abs() <= 4000 {
                return;
            }
        }
        let hash = (track.source == Source::Local).then(|| self.lib.hash_of(&track.id)).flatten();
        let now = NowPlaying { track, hash, position_ms: s.position_ms, at_ms: s.at_ms, playing, device: self.device.clone() };
        let json = serde_json::to_string(&now).unwrap_or_default();
        self.lib.sync.write(move |tx| {
            crate::library::set(tx.store()?, "playing.last", &json)?;
            tx.insert("playing", "now", [("state", json.into())])
        })
        .forget();
    }

    /// Another device's song is put up here, paused where that device is, unless this one plays.
    fn take_playing(self: &Arc<Self>) {
        let state = self.lib.read(|db| Ok(db.one("SELECT state FROM playing WHERE id = 'now'", (), |r| r.get::<_, Option<String>>(0))?.flatten()));
        let Some(theirs) = state.and_then(|s| serde_json::from_str::<NowPlaying>(&s).ok()) else { return };
        let since = self.last_playing().map_or(0, |l| l.at_ms);
        if theirs.device == self.device || theirs.at_ms <= since || self.player().status() == PlaybackStatus::Playing {
            return;
        }
        let track = match theirs.track.source {
            Source::Local => match self.song_with_hash_or_id(theirs.hash.as_deref(), "") {
                Some(t) => t,
                None => return,
            },
            _ => self.lib.track(&theirs.track.id).unwrap_or_else(|| {
                self.lib.streamed(&[streamed(&theirs.track)]);
                theirs.track.clone()
            }),
        };
        let gone = if theirs.playing { (now_ms() - theirs.at_ms).clamp(0, i64::from(u32::MAX / 2)) as u32 } else { 0 };
        let ms = theirs.position_ms.saturating_add(gone).min(track.duration_ms.saturating_sub(1000));
        // Taken up, it's what this device last had: there's nothing to tell. With the time it was said, not
        // now: what they said next may be older than this moment and is newer all the same.
        let taken = NowPlaying { track: track.clone(), position_ms: ms, at_ms: theirs.at_ms, playing: false, device: self.device.clone(), ..theirs };
        self.lib.set("playing.last", &serde_json::to_string(&taken).unwrap_or_default());
        self.player().cue(Arc::new(track), ms);
    }

    // ---- your files ---------------------------------------------------------------------------

    fn music(&self) -> Vec<PathBuf> {
        let list: Vec<String> = self.lib.get("folders").and_then(|f| serde_json::from_str(&f).ok()).unwrap_or_default();
        list.into_iter().map(PathBuf::from).collect()
    }

    pub(crate) fn music_folders(&self) -> Vec<String> {
        self.music().iter().map(|p| p.display().to_string()).collect()
    }

    /// Looks through the music folders on a thread of its own; asked again meanwhile, once more.
    pub(crate) fn rescan(self: Arc<Self>) {
        self.scan.again.store(true, Ordering::Release);
        if self.scan.running.swap(true, Ordering::AcqRel) {
            return;
        }
        let me = self.clone();
        let run = move || {
            while me.scan.again.swap(false, Ordering::AcqRel) {
                me.scan_once();
            }
            me.scan.running.store(false, Ordering::Release);
            me.listener.files_changed();
            // Asked between the last look and now.
            if me.scan.again.load(Ordering::Acquire) {
                me.rescan();
            }
        };
        let _ = std::thread::Builder::new().name("stream-scan".into()).spawn(run);
    }

    fn scan_once(self: &Arc<Self>) {
        let folders = self.music();
        let mut known = self.lib.seen();
        if folders.is_empty() && known.is_empty() {
            return;
        }
        if self.lib.get("scan.version").as_deref() != Some(scan::VERSION) {
            known.values_mut().for_each(|v| *v = (-1, -1));
        }
        let (new, gone) = scan::look(&folders, &self.files.downloads(), &known);
        self.scan.total.store(new.len() as u32, Ordering::Relaxed);
        self.scan.done.store(0, Ordering::Relaxed);
        if !new.is_empty() {
            self.listener.files_changed();
        }
        let sync = self.lib.sync.clone();
        let rt = self.rt.clone();
        let keep = move |bytes: Vec<u8>| crate::files::wait(&rt, { let sync = sync.clone(); async move { sync.add_bytes(bytes).await.ok() } }, &|| true).flatten();
        let mut covers = scan::FolderCovers::new();
        for some in new.chunks(256) {
            let songs: Vec<FileSong> = some.iter().filter_map(|n| scan::read(n, &mut covers, &keep).ok()).collect();
            self.repin(self.lib.found(songs));
            self.scan.done.fetch_add(some.len() as u32, Ordering::Relaxed);
            self.listener.files_changed();
        }
        self.lib.set("scan.version", scan::VERSION);
        if !gone.is_empty() {
            self.withdraw(self.lib.lost(gone));
        }
        for (id, path) in self.lib.unhashed() {
            if let Ok(h) = hash_file(path.as_ref()) {
                self.lib.hashed(&id, &h);
            }
        }
        self.publish();
        self.sending.notify_one();
    }

    /// A file's hash, worked out now if the scan hasn't got to it.
    pub(crate) fn hash_now(&self, id: &str) -> Option<String> {
        let p = self.lib.place(id)?;
        p.hash.or_else(|| {
            let h = hash_file(p.path?.as_ref()).ok()?;
            self.lib.hashed(id, &h);
            Some(h)
        })
    }

    /// Writes a record for each file here that has none or another: other devices show it at once.
    pub(crate) fn publish(&self) {
        self.lib.share(|tx| {
            let mine = tx.store()?.query(
                "SELECT t.hash, t.rel, t.size, t.title, t.artist, ifnull((SELECT artist FROM albums WHERE id = t.album_id), ''), t.album, t.track_no,
                    t.disc_no, t.year, t.ms, t.quality, t.gain, t.peak, t.art
                 FROM tracks t LEFT JOIN songs s ON s.id = t.hash
                 WHERE t.path IS NOT NULL AND t.hash IS NOT NULL AND (s.id IS NULL OR (s.title, s.artist, s.album, s.track, s.disc, s.durationMs, s.quality, s.art)
                    IS NOT (t.title, t.artist, t.album, t.track_no, t.disc_no, t.ms, t.quality, t.art))",
                (),
                |r| (0..15).map(|i| r.get::<_, aza_sync::Value>(i)).collect::<Result<Vec<_>, _>>(),
            )?;
            const FIELDS: [&str; 14] =
                ["path", "size", "title", "artist", "albumArtist", "album", "track", "disc", "year", "durationMs", "quality", "gain", "peak", "art"];
            for mut row in mine {
                let hash = row.remove(0);
                let Some(id) = hash.as_text().map(str::to_owned) else { continue };
                tx.insert("songs", &id, FIELDS.into_iter().zip(row).chain([("file", hash)]))?;
                tx.store()?.run("INSERT OR IGNORE INTO given (hash) VALUES (?1)", [&id])?;
            }
            Ok(())
        });
    }

    /// Files that are gone from here: their songs go from the account if this device put them
    /// there. They can be brought back for 64 days.
    fn withdraw(&self, hashes: Vec<String>) {
        self.lib.share(move |tx| {
            for h in &hashes {
                let store = tx.store()?;
                let mine = store.run("DELETE FROM given WHERE hash = ?1", [h])? > 0;
                let still = store.one("SELECT 1 FROM tracks WHERE hash = ?1 AND path IS NOT NULL", [h], |_| Ok(()))?.is_some();
                if mine && !still {
                    tx.delete("songs", h)?;
                } else {
                    // Another of your devices has the song still.
                    store.run("INSERT OR IGNORE INTO arrived SELECT id FROM songs WHERE id = ?1", [h])?;
                }
            }
            Ok(())
        });
    }

    /// Takes up songs other devices added, changed or removed.
    fn take_songs(self: &Arc<Self>) {
        loop {
            let (more, gone, moves) = self.lib.take_arrived();
            gone.iter().for_each(|name| self.files.drop_kept(name));
            self.repin(moves);
            if !more {
                break;
            }
        }
        self.adopt_old_files();
        self.listener.files_changed();
    }

    // ---- the account --------------------------------------------------------------------------

    /// Keeps this device and an account the same from now on.
    pub fn follow<L: Log>(self: &Arc<Self>, identity: String, log: L) {
        let (sync, weak) = (self.lib.sync.clone(), Arc::downgrade(self));
        // Until it's known which of them the account has.
        let yours = self.yours();
        *lock(&self.to_give) = (yours.len() as u32, yours.iter().map(|s| s.2).sum());
        let run = self.rt.spawn(async move {
            let going = sync.run(&identity, log);
            let send = async {
                // What the account has is known once its changes are in: until then everything would look unsent.
                for _ in 0..256 {
                    match weak.upgrade().map(|me| me.lib.sync.status().state) {
                        Some(aza_sync::State::Idle | aza_sync::State::Full) | None => break,
                        _ => tokio::time::sleep(Duration::from_millis(256)).await,
                    }
                }
                loop {
                    let Some(me) = weak.upgrade() else { break };
                    me.send_files().await;
                    me.bring_over().await;
                    me.listener.files_changed();
                    // Again after a scan, and now and then for what the account turned out to have lost.
                    let _ = tokio::time::timeout(Duration::from_secs(4096), me.sending.notified()).await;
                }
                std::future::pending::<()>().await
            };
            let end = tokio::select! {
                e = going => e,
                () = send => return,
            };
            if let Some(me) = weak.upgrade() {
                // Only when the account's home turned this device away for good.
                if me.lib.sync.status().state == aza_sync::State::SignedOut {
                    me.listener.signed_out();
                }
                *lock(&me.files_problem) = Some(end.to_string());
                me.listener.files_changed();
            }
        });
        if let Some(old) = lock(&self.syncing).replace(run) {
            old.abort();
        }
    }

    pub fn unfollow(&self) {
        if let Some(t) = lock(&self.syncing).take() {
            t.abort();
        }
    }

    /// Files of yours here that belong in the account.
    fn yours(&self) -> Vec<(String, String, u64)> {
        self.lib.read(|db| {
            db.query(
                "SELECT t.hash, t.path, ifnull(t.size, 0) FROM tracks t JOIN songs s ON s.id = t.hash WHERE t.path IS NOT NULL ORDER BY t.album_id, t.disc_no, t.track_no",
                (),
                |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, i64>(2)? as u64)),
            )
        })
    }

    /// Points the engine at the files the account hasn't got, where they are: it sends them from there and never touches
    /// them. One that moved is given again from its new place, one that changed has another hash and is another song.
    async fn send_files(&self) {
        let mut some = vec![];
        for (hash, path, size) in self.yours() {
            match self.lib.sync.file(&hash).await {
                Ok(aza_sync::FileState::Waiting) => some.push((path, size)),
                Ok(_) => {}
                Err(_) => return,
            }
        }
        let mut left = (some.len() as u32, some.iter().map(|s| s.1).sum::<u64>());
        *lock(&self.to_give) = left;
        for (path, size) in some {
            if self.lib.sync.add_file_at(path.as_ref()).await.is_err() {
                aza_rt::warn!("a file couldn't be given to the account");
            }
            left = (left.0 - 1, left.1.saturating_sub(size));
            *lock(&self.to_give) = left;
            if left.0 % 64 == 0 {
                self.listener.files_changed();
            }
        }
    }

    pub(crate) async fn files_state(&self) -> FilesStatus {
        let mut s = self.lib.read(|db| {
            let sums = |sql: &str| Ok::<_, aza_store::Error>(db.one(sql, (), |r| Ok((r.get::<_, i64>(0)?, r.get::<_, i64>(1)?)))?.unwrap_or_default());
            let (_, all) = sums("SELECT count(*), ifnull(sum(size), 0) FROM songs")?;
            let (songs, downloaded) = sums("SELECT count(*), ifnull(sum(kept > ''), 0) FROM tracks WHERE source = 0 AND path IS NULL")?;
            Ok(FilesStatus { used: all as u64, songs: songs as u32, downloaded: downloaded as u32, ..Default::default() })
        });
        let (out, give) = (self.lib.sync.outgoing().await.unwrap_or_default(), *lock(&self.to_give));
        (s.to_send, s.bytes_to_send) = (out.files as u32 + give.0, out.bytes + give.1);
        s.used = s.used.saturating_sub(s.bytes_to_send);
        // Of those that went or changed on their way: not the ones that are here again, in another place or as another song.
        let gone = self.lib.sync.lost_files().await.unwrap_or_default();
        s.lost = gone.into_iter().filter(|(_, p)| !p.exists()).filter_map(|(_, p)| p.file_name().map(|n| n.to_string_lossy().into_owned())).collect();
        s.scanning = self.scan.running.load(Ordering::Acquire);
        (s.scanned, s.to_scan) = (self.scan.done.load(Ordering::Relaxed), self.scan.total.load(Ordering::Relaxed));
        s.problem = lock(&self.files_problem).clone().or_else(|| self.lib.sync.status().problem);
        // The next status of anything else takes the words away, and the account is as full as it was.
        let full = Some(aza_sync::Error::Full.to_string());
        let mut at = lock(&self.full_at);
        if s.problem == full {
            *at = Some(out.files as u64);
        } else if at.is_some_and(|n| (out.files as u64) < n) {
            *at = None;
        }
        s.full = at.is_some() && s.to_send > 0;
        if s.problem == full {
            s.problem = None;
        }
        s
    }

    pub(crate) fn lastfm_settings(key: &str, secret: &str) -> Value {
        json!({ "key": key.trim(), "secret": secret.trim() })
    }
}

/// A song as a service would describe it, from how another device had it.
pub(crate) fn streamed(t: &Track) -> Streamed {
    Streamed {
        id: t.id.clone(),
        title: t.title.clone(),
        artist: t.artist.clone(),
        artist_id: t.artist_id.clone(),
        artists: t.artists.clone(),
        album: t.album.clone(),
        album_id: t.album_id.clone(),
        art: t.art.clone().filter(|a| a.starts_with("http")),
        duration_ms: t.duration_ms,
        track_no: t.track_number,
        disc_no: t.disc_number,
        isrc: None,
    }
}
