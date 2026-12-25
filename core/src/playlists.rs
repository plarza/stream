//! Your own playlists. Each lives in your account, a record for each song, so two devices can edit
//! one at once. It can be kept on Spotify and SoundCloud too: the same songs, found there by ISRC
//! or by title, artist and length (matching.rs). A song remembers where it was found, so finding
//! it is done once, on whichever device gets there first. What was added or taken out there comes
//! back here first; then the whole list is written there again.

use std::collections::{HashMap, HashSet};
use std::sync::Arc;
use std::time::Duration;

use anyhow::{Context, anyhow, bail};
use aza_store::rusqlite::params_from_iter;
use aza_sync::{Order, SyncTx};
use reqwest::Method;
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};

use crate::core::{StreamCore, held, lock};
use crate::matching::{self, Tags};
use crate::soundcloud;
use crate::spotify::api;
use crate::types::*;

pub const PREFIX: &str = "stream:playlist:";
/// A song a service doesn't have is looked for again after a week.
const AGAIN: i64 = 7 * 86_400;
/// After an edit, a moment for the next one.
const PAUSE: Duration = Duration::from_millis(1500);

/// A song as a playlist holds it.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
pub struct Song {
    #[serde(default)]
    pub key: String,
    pub title: String,
    pub artist: String,
    #[serde(default)]
    pub album: String,
    #[serde(default)]
    pub duration_ms: u32,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub isrc: Option<String>,
    /// Only from the web: a file's cover is found by its hash.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub art: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub spotify: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub soundcloud: Option<String>,
    /// A file's SHA-256.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub hash: Option<String>,
}

impl Song {
    fn on(&self, s: Service) -> Option<&String> {
        match s {
            Service::Spotify => self.spotify.as_ref(),
            Service::SoundCloud => self.soundcloud.as_ref(),
            Service::Files => self.hash.as_ref(),
        }
    }

    fn found(&mut self, s: Service, id: String) {
        match s {
            Service::Spotify => self.spotify = Some(id),
            Service::SoundCloud => self.soundcloud = Some(id),
            Service::Files => self.hash = Some(id),
        }
    }

    fn tags(&self) -> Tags {
        Tags { title: self.title.clone(), artist: self.artist.clone(), duration_ms: self.duration_ms, isrc: self.isrc.clone() }
    }
}

/// A playlist's copy on a service.
#[derive(Debug, Clone, Default, PartialEq, Serialize, Deserialize)]
#[serde(default)]
pub struct Copy {
    pub on: bool,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub id: Option<String>,
    /// Its songs as last written or read here: what's different there since is theirs.
    pub songs: Vec<String>,
    pub name: String,
}

/// A copy being kept: syncing now or why it couldn't, edits so far, and one at a time.
#[derive(Default)]
pub(crate) struct Copies {
    states: HashMap<(String, Service), (bool, Option<String>)>,
    edits: HashMap<String, u64>,
    turns: HashMap<String, Arc<tokio::sync::Mutex<()>>>,
}

const KEPT: [Service; 2] = [Service::Spotify, Service::SoundCloud];

fn column(s: Service) -> &'static str {
    if s == Service::Spotify { "spotify" } else { "soundcloud" }
}

pub fn bare(id: &str) -> &str {
    id.strip_prefix(PREFIX).unwrap_or(id)
}

fn new_key() -> String {
    format!("{:012x}", rand::random::<u64>() & 0xffff_ffff_ffff)
}

/// Adds songs at the end.
fn append(tx: &SyncTx<'_>, id: &str, songs: &[Song]) -> aza_sync::Result<()> {
    let last = tx.store()?.one("SELECT max(position) FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0'", [id], |r| r.get::<_, Option<String>>(0))?;
    let places = Order::spread(last.flatten().as_deref(), None, songs.len().max(1), rand::random());
    for (s, place) in songs.iter().zip(places) {
        let json = serde_json::to_string(s).unwrap_or_default();
        tx.insert("entries", &format!("{id}/{}", s.key), [("position", place.into()), ("song", json.into())])?;
    }
    Ok(())
}

impl StreamCore {
    // ---- reading ------------------------------------------------------------------------------

    fn entries(&self, id: &str) -> Vec<Song> {
        let id = id.to_owned();
        let sql = "SELECT id, song FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0' ORDER BY position, id";
        let rows = self.lib.read(move |db| db.query(sql, [id], |r| Ok((r.get::<_, String>(0)?, r.get::<_, Option<String>>(1)?))));
        let song = |(id, json): (String, Option<String>)| {
            let mut s: Song = serde_json::from_str(&json?).ok()?;
            s.key = id.split_once('/')?.1.to_owned();
            Some(s)
        };
        rows.into_iter().filter_map(song).collect()
    }

    /// Its name and a copy; `None` when the playlist is gone.
    fn copy(&self, id: &str, s: Service) -> Option<(String, Copy)> {
        let (id, sql) = (id.to_owned(), format!("SELECT ifnull(name, ''), {} FROM playlists WHERE id = ?1", column(s)));
        let (name, json) = self.lib.read(move |db| db.one(&sql, [id], |r| Ok((r.get::<_, String>(0)?, r.get::<_, Option<String>>(1)?))))?;
        Some((name, json.and_then(|j| serde_json::from_str(&j).ok()).unwrap_or_default()))
    }

    fn set_copy(&self, id: &str, s: Service, c: &Copy) {
        let (id, json) = (id.to_owned(), serde_json::to_string(c).unwrap_or_default());
        self.lib.share(move |tx| tx.set("playlists", &id, column(s), json));
    }

    /// The services' playlists that are copies of yours.
    pub(crate) fn copy_ids(&self) -> HashSet<String> {
        let sql = "SELECT spotify ->> 'id', soundcloud ->> 'id' FROM playlists";
        let all = self.lib.read(move |db| db.query(sql, (), |r| Ok([r.get::<_, Option<String>>(0)?, r.get(1)?])));
        all.into_iter().flatten().flatten().collect()
    }

    pub(crate) fn copies_of(&self, id: &str) -> Vec<PlaylistCopy> {
        let songs = self.entries(bare(id));
        let state = |s| lock(&self.copies).states.get(&(bare(id).to_owned(), s)).cloned().unwrap_or_default();
        let one = |s: Service| {
            let (_, c) = self.copy(bare(id), s)?;
            let (syncing, problem) = state(s);
            let found = songs.iter().filter(|x| x.on(s).is_some()).count() as u32;
            Some(PlaylistCopy { service: s, on: c.on, id: c.id, found, total: songs.len() as u32, syncing, problem })
        };
        KEPT.into_iter().filter_map(one).collect()
    }

    // ---- editing ------------------------------------------------------------------------------

    /// A song as a playlist holds it, from wherever it was added.
    fn song_of(&self, t: &Track) -> Song {
        let mut s = Song {
            key: new_key(),
            title: t.title.clone(),
            artist: t.artist.clone(),
            album: t.album.clone(),
            duration_ms: t.duration_ms,
            art: t.art.clone().filter(|a| a.starts_with("http")),
            ..Default::default()
        };
        match t.source {
            Source::Spotify => s.spotify = Some(t.id.clone()),
            Source::SoundCloud => s.soundcloud = Some(t.id.clone()),
            Source::Local => s.hash = self.hash_now(&t.id),
        }
        // The same song among your files plays from there when that's the better copy.
        if s.hash.is_none() {
            s.hash = self.find_file(&s);
        }
        s
    }

    pub(crate) fn new_playlist(self: &Arc<Self>, name: &str, copies: &[Service], tracks: &[Track]) -> Item {
        let id = format!("{:016x}", rand::random::<u64>());
        let name = if name.trim().is_empty() { "New Playlist".to_string() } else { name.trim().to_string() };
        let songs: Vec<Song> = tracks.iter().map(|t| self.song_of(t)).collect();
        let kept = |s| serde_json::to_string(&Copy { on: copies.contains(&s), ..Default::default() }).unwrap_or_default();
        let (spotify, soundcloud, id2, name2) = (kept(Service::Spotify), kept(Service::SoundCloud), id.clone(), name.clone());
        self.lib.share(move |tx| {
            let fields = [("name", name2.into()), ("spotify", spotify.into()), ("soundcloud", soundcloud.into()), ("made", now_ms().into())];
            tx.insert("playlists", &id2, fields)?;
            append(tx, &id2, &songs)
        });
        self.copy_soon(&id);
        let id = format!("{PREFIX}{id}");
        self.lib.item(&id).unwrap_or(Item {
            id,
            kind: ItemKind::Playlist,
            source: Source::Local,
            title: name,
            subtitle: String::new(),
            art: None,
            downloaded: false,
        })
    }

    pub(crate) async fn import_playlist(self: &Arc<Self>, link: &str, copies: Vec<Service>) -> Result<Item, CoreError> {
        let id = self.link_id(link.trim()).await?;
        self.fetch_page(&id).await?;
        let songs = self.songs_of(SongList::Of { id: id.clone() });
        if songs.is_empty() {
            return Err(failed("That playlist has no songs Stream can find"));
        }
        let name = self.lib.item(&id).map(|i| i.title).unwrap_or_default();
        Ok(self.new_playlist(&name, &copies, &songs))
    }

    pub(crate) fn rename_playlist(self: &Arc<Self>, id: &str, name: &str) {
        let (id, name) = (bare(id).to_owned(), name.trim().to_owned());
        if name.is_empty() {
            return;
        }
        let i = id.clone();
        self.lib.share(move |tx| tx.set("playlists", &i, "name", name));
        self.copy_soon(&id);
    }

    /// Gone from every device. Its copies elsewhere stay, as yours.
    pub(crate) fn delete_playlist(&self, id: &str) {
        self.unpin(id);
        let id = bare(id).to_owned();
        self.lib.share(move |tx| {
            tx.delete("playlists", &id)?;
            tx.clear_under("entries", &id)
        });
    }

    pub(crate) fn add_to_playlist(self: &Arc<Self>, id: &str, tracks: &[Track]) {
        let songs: Vec<Song> = tracks.iter().map(|t| self.song_of(t)).collect();
        let id = bare(id).to_owned();
        let i = id.clone();
        self.lib.share(move |tx| append(tx, &i, &songs));
        self.copy_soon(&id);
    }

    /// `keys`: as the playlist's own list has them.
    pub(crate) fn remove_from_playlist(self: &Arc<Self>, id: &str, keys: Vec<String>) {
        let id = bare(id).to_owned();
        self.lib.share(move |tx| keys.iter().try_for_each(|k| tx.erase("entries", k).map(drop)));
        self.copy_soon(&id);
    }

    /// Moves a song to before another, or to the end.
    pub(crate) fn move_in_playlist(self: &Arc<Self>, id: &str, key: String, before: Option<String>) {
        let id = bare(id).to_owned();
        let i = id.clone();
        self.lib.share(move |tx| {
            let sql = "SELECT id, position FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0' AND id <> ?2 ORDER BY position, id";
            let all = tx.store()?.query(sql, [&i, &key], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)))?;
            let at = before.and_then(|b| all.iter().position(|(k, _)| *k == b)).unwrap_or(all.len());
            let place = Order::between(at.checked_sub(1).map(|a| all[a].1.as_str()), all.get(at).map(|a| a.1.as_str()));
            tx.set("entries", &key, "position", place)
        });
        self.copy_soon(&id);
    }

    pub(crate) fn keep_copy(self: &Arc<Self>, id: &str, s: Service, on: bool) {
        let id = bare(id);
        if let Some((_, c)) = self.copy(id, s) {
            self.set_copy(id, s, &Copy { on, ..c });
            self.copy_soon(id);
        }
    }

    /// `https://open.spotify.com/playlist/…`, `spotify:album:…`, `https://soundcloud.com/…/sets/…`
    /// or a short `on.soundcloud.com` link, as the ID it goes by here.
    async fn link_id(&self, link: &str) -> Result<String, CoreError> {
        let not_one = || failed("Paste a link to a Spotify or SoundCloud playlist or album");
        if let Some((kind, id)) = link.strip_prefix("spotify:").and_then(|r| r.split_once(':')) {
            return matches!(kind, "playlist" | "album").then(|| format!("spotify:{kind}:{id}")).ok_or_else(not_one);
        }
        let url = reqwest::Url::parse(link).map_err(|_| not_one())?;
        let (host, parts) = (url.host_str().unwrap_or(""), url.path_segments().into_iter().flatten().filter(|p| !p.is_empty()).collect::<Vec<_>>());
        let of = |domain: &str| host == domain || host.ends_with(&format!(".{domain}"));
        if of("spotify.com") {
            // `/playlist/<id>`, or `/intl-xx/playlist/<id>`.
            let i = parts.iter().position(|p| matches!(*p, "playlist" | "album")).ok_or_else(not_one)?;
            return Ok(format!("spotify:{}:{}", parts[i], parts.get(i + 1).ok_or_else(not_one)?));
        }
        if of("soundcloud.com") {
            // Short links lead to the real one.
            let full = if host.starts_with("on.") { self.http.get(link).send().await.map_err(failed)?.url().to_string() } else { link.to_string() };
            let v = self.soundcloud.get("/resolve", &[("url", full)]).await?;
            if let (Some("playlist"), Some(n)) = (v["kind"].as_str(), v["id"].as_u64()) {
                return Ok(soundcloud::playlist_id(n));
            }
        }
        Err(not_one())
    }

    // ---- keeping the copies -------------------------------------------------------------------

    /// In a moment, so that a run of edits goes out once.
    fn copy_soon(self: &Arc<Self>, id: &str) {
        let id = id.to_owned();
        let edit = {
            let mut c = lock(&self.copies);
            let n = c.edits.entry(id.clone()).or_default();
            *n += 1;
            *n
        };
        let me = self.clone();
        self.rt.spawn(async move {
            tokio::time::sleep(PAUSE).await;
            if lock(&me.copies).edits.get(&id) == Some(&edit) {
                me.sync_copies(&id).await;
            }
        });
    }

    /// Brings every playlist's copies up to date, both ways.
    pub(crate) async fn sync_playlists(&self) {
        for id in self.lib.read(|db| db.query("SELECT id FROM playlists", (), |r| r.get::<_, String>(0))) {
            self.sync_copies(&id).await;
        }
    }

    pub(crate) async fn sync_copies(&self, id: &str) {
        let turn = lock(&self.copies).turns.entry(id.to_owned()).or_default().clone();
        let _mine = turn.lock().await;
        for s in KEPT {
            let Some((_, c)) = self.copy(id, s) else { return };
            if !c.on || !self.prefs().is_on(s) {
                continue;
            }
            let key = (id.to_owned(), s);
            lock(&self.copies).states.entry(key.clone()).or_default().0 = true;
            self.pages_moved();
            let problem = self.sync_copy(id, s).await.err().map(|e| format!("{e:#}"));
            lock(&self.copies).states.insert(key, (false, problem));
            self.pages_moved();
        }
    }

    /// One copy: takes up what changed there, finds the songs it hasn't got, writes it.
    async fn sync_copy(&self, id: &str, service: Service) -> anyhow::Result<()> {
        let connected = if service == Service::Spotify { held(&self.web).is_some() } else { self.soundcloud.signed_in() };
        if !connected {
            bail!("Connect {} in Settings", service.name());
        }
        let (_, copy) = self.copy(id, service).context("gone")?;
        if let Some(theirs) = &copy.id {
            match self.copy_songs(service, theirs).await {
                Ok(there) if there != copy.songs => {
                    let (before, now): (HashSet<&String>, HashSet<&String>) = (copy.songs.iter().collect(), there.iter().collect());
                    let out = |s: &Song| s.on(service).is_some_and(|i| before.contains(i) && !now.contains(i));
                    let gone: Vec<String> = self.entries(id).iter().filter(|s| out(s)).map(|s| format!("{id}/{}", s.key)).collect();
                    let new = there.iter().filter(|i| !before.contains(i)).cloned().collect();
                    let new: Vec<Song> = self.lib.tracks(new).iter().map(|t| self.song_of(t)).collect();
                    let i = id.to_owned();
                    self.lib.share(move |tx| {
                        gone.iter().try_for_each(|k| tx.erase("entries", k).map(drop))?;
                        if new.is_empty() { Ok(()) } else { append(tx, &i, &new) }
                    });
                    self.set_copy(id, service, &Copy { songs: there, ..copy.clone() });
                }
                Ok(_) => {}
                Err(e) if format!("{e:#}").contains("doesn't have this anymore") => {
                    self.set_copy(id, service, &Copy::default());
                    bail!("The {} copy was deleted there", service.name());
                }
                Err(e) => return Err(e),
            }
        }
        for mut song in self.entries(id) {
            let what = format!("{id}/{}/{}", song.key, column(service));
            if song.on(service).is_some() || self.lib.missed(&what, now() - AGAIN) {
                continue;
            }
            let found = if service == Service::Spotify { self.find_on_spotify(&song).await } else { self.find_on_soundcloud(&song).await };
            match found {
                Ok(Some(there)) => {
                    song.found(service, there);
                    let (key, json) = (format!("{id}/{}", song.key), serde_json::to_string(&song).unwrap_or_default());
                    self.lib.share(move |tx| tx.set("entries", &key, "song", json));
                }
                Ok(None) => self.lib.miss(&what),
                Err(_) => aza_rt::warn!("a song couldn't be looked for"),
            }
        }
        let (name, copy) = self.copy(id, service).context("gone")?;
        let want: Vec<String> = self.entries(id).iter().filter_map(|s| s.on(service).cloned()).collect();
        let there = match &copy.id {
            Some(there) => {
                if want != copy.songs || name != copy.name {
                    self.write_copy(service, there, &name, &want).await?;
                }
                there.clone()
            }
            None => self.create_copy(service, &name, &want).await?,
        };
        let new = Copy { on: self.copy(id, service).context("gone")?.1.on, id: Some(there), songs: want, name };
        if new != copy {
            self.set_copy(id, service, &new);
        }
        Ok(())
    }

    /// The songs in the copy there, in order.
    async fn copy_songs(&self, service: Service, id: &str) -> anyhow::Result<Vec<String>> {
        if service == Service::Spotify {
            let web = held(&self.web).context("Connect Spotify in Settings")?;
            let items = web.all_pages(&format!("/playlists/{}/items", api::bare_id(id)), &[("limit", "100".into())], 10_000).await?;
            let rows: Vec<Streamed> = items.iter().filter_map(|i| api::track_row(if i["item"].is_object() { &i["item"] } else { &i["track"] }, None)).collect();
            self.lib.streamed(&rows);
            return Ok(rows.into_iter().map(|r| r.id).collect());
        }
        let n = soundcloud::number(id).context("not a SoundCloud playlist")?;
        let all = self.soundcloud.playlist_track_numbers(n).await?;
        let new: Vec<u64> = all.iter().copied().filter(|n| self.lib.track(&soundcloud::track_id(*n)).is_none()).collect();
        if !new.is_empty() {
            let rows: Vec<Streamed> = self.soundcloud.tracks(&new).await?.iter().filter_map(soundcloud::track_row).collect();
            self.lib.streamed(&rows);
        }
        Ok(all.into_iter().map(soundcloud::track_id).collect())
    }

    async fn create_copy(&self, service: Service, name: &str, songs: &[String]) -> anyhow::Result<String> {
        if service == Service::Spotify {
            let web = held(&self.web).context("Connect Spotify in Settings")?;
            let body = json!({ "name": name, "public": false, "description": "Kept in sync by Stream" });
            let v = web.request(Method::POST, "/me/playlists", &[], Some(body)).await?;
            let id = v["uri"].as_str().ok_or_else(|| anyhow!("Spotify didn't make the playlist"))?.to_string();
            self.write_copy(service, &id, name, songs).await?;
            return Ok(id);
        }
        self.soundcloud.create_playlist(name, &songs.iter().filter_map(|s| soundcloud::number(s)).collect::<Vec<_>>()).await
    }

    async fn write_copy(&self, service: Service, id: &str, name: &str, songs: &[String]) -> anyhow::Result<()> {
        if service == Service::Spotify {
            let web = held(&self.web).context("Connect Spotify in Settings")?;
            let there = format!("/playlists/{}", api::bare_id(id));
            web.request(Method::PUT, &there, &[], Some(json!({ "name": name }))).await?;
            // The first hundred take the place of what's there.
            let mut parts = songs.chunks(100);
            let first = parts.next().unwrap_or_default();
            web.request(Method::PUT, &format!("{there}/items"), &[], Some(json!({ "uris": first }))).await?;
            for part in parts {
                web.request(Method::POST, &format!("{there}/items"), &[], Some(json!({ "uris": part }))).await?;
            }
            return Ok(());
        }
        let n = soundcloud::number(id).context("not a SoundCloud playlist")?;
        self.soundcloud.set_playlist(n, name, &songs.iter().filter_map(|s| soundcloud::number(s)).collect::<Vec<_>>()).await
    }

    // ---- finding a song -----------------------------------------------------------------------

    /// The same song where it plays, the best sounding copy: for one SoundCloud only has encrypted.
    pub(crate) async fn elsewhere(&self, t: &Track) -> Option<Track> {
        let isrc = match (self.lib.isrc(&t.id), soundcloud::number(&t.id)) {
            (None, Some(n)) => self.soundcloud.track(n).await.ok().and_then(|v| soundcloud::isrc(&v)),
            (isrc, _) => isrc,
        };
        let song = Song { title: t.title.clone(), artist: t.artist.clone(), duration_ms: t.duration_ms, isrc, ..Default::default() };
        let on = self.prefs();
        let file = if on.is_on(Service::Files) { self.find_file(&song).and_then(|h| self.lib.track_for_hash(&h)) } else { None };
        let spotify = match on.is_on(Service::Spotify) && held(&self.web).is_some() {
            true => self.find_on_spotify(&song).await.ok().flatten().and_then(|id| self.lib.track(&id)),
            false => None,
        };
        [file, spotify].into_iter().flatten().min_by_key(matching::rank)
    }

    async fn isrc_of(&self, song: &Song) -> Option<String> {
        if let Some(i) = song.isrc.clone().or_else(|| [&song.spotify, &song.soundcloud].into_iter().flatten().find_map(|id| self.lib.isrc(id))) {
            return Some(i);
        }
        if let (Some(id), Some(web)) = (&song.spotify, held(&self.web))
            && let Ok(v) = web.get(&format!("/tracks/{}", api::bare_id(id)), &[]).await
            && let Some(i) = v["external_ids"]["isrc"].as_str()
        {
            return Some(i.to_uppercase());
        }
        let n = song.soundcloud.as_deref().and_then(soundcloud::number)?;
        soundcloud::isrc(&self.soundcloud.track(n).await.ok()?)
    }

    async fn find_on_spotify(&self, song: &Song) -> anyhow::Result<Option<String>> {
        let web = held(&self.web).context("Connect Spotify in Settings")?;
        let isrc = self.isrc_of(song).await;
        if let Some(t) = isrc.as_deref().and_then(|i| self.lib.spotify_with_isrc(i)) {
            return Ok(Some(t.id));
        }
        let first = song.artist.split([',', '&']).next().unwrap_or("").trim();
        let mut asks: Vec<String> = isrc.iter().map(|i| format!("isrc:{i}")).collect();
        asks.extend([format!("track:{} artist:{first}", song.title), format!("{first} {}", song.title)]);
        let want = Tags { isrc, ..song.tags() };
        for q in asks {
            let v = web.get("/search", &[("q", q), ("type", "track".into()), ("limit", "10".into())]).await?;
            let read = |t: &Value| {
                let row = api::track_row(t, None)?;
                let isrc = t["external_ids"]["isrc"].as_str().map(str::to_uppercase);
                Some((Tags { title: row.title.clone(), artist: row.artist.clone(), duration_ms: row.duration_ms, isrc }, row))
            };
            let all: Vec<(Tags, Streamed)> = v["tracks"]["items"].as_array().into_iter().flatten().filter_map(read).collect();
            if let Some(row) = matching::best(&want, &all) {
                self.lib.streamed(std::slice::from_ref(row));
                return Ok(Some(row.id.clone()));
            }
        }
        Ok(None)
    }

    async fn find_on_soundcloud(&self, song: &Song) -> anyhow::Result<Option<String>> {
        let want = Tags { isrc: self.isrc_of(song).await, ..song.tags() };
        let first = song.artist.split([',', '&']).next().unwrap_or("").trim();
        let read = |t: Value| {
            let row = soundcloud::track_row(&t)?;
            Some((Tags { title: row.title.clone(), artist: row.artist.clone(), duration_ms: row.duration_ms, isrc: soundcloud::isrc(&t) }, row))
        };
        let all: Vec<(Tags, Streamed)> =
            self.soundcloud.find_tracks(&format!("{first} {}", song.title), 10).await?.into_iter().filter_map(read).collect();
        let Some(row) = matching::best(&want, &all) else { return Ok(None) };
        self.lib.streamed(std::slice::from_ref(row));
        Ok(Some(row.id.clone()))
    }

    /// Your file that's this song, by its hash.
    fn find_file(&self, song: &Song) -> Option<String> {
        let first = crate::library::sorting(song.artist.split([',', '&']).next().unwrap_or(""));
        let title = crate::library::sorting(&song.title);
        // By its title, or by the words of both in any field.
        let words: Vec<String> = format!("{first} {title}").split(' ').filter(|w| w.len() > 1).take(8).map(str::to_owned).collect();
        let all = self.lib.read(move |db| {
            let mut values = vec![title];
            values.extend(words);
            let every: Vec<String> = (2..=values.len()).map(|i| format!("instr(k_artist || ' ' || k_title, ?{i}) > 0")).collect();
            let sql = format!("SELECT hash, title, artist, ms FROM tracks WHERE source = 0 AND hash IS NOT NULL AND (k_title = ?1 OR ({})) LIMIT 64",
                if every.is_empty() { "0".into() } else { every.join(" AND ") });
            db.query(&sql, params_from_iter(&values), |r| {
                Ok((Tags { title: r.get(1)?, artist: r.get(2)?, duration_ms: r.get(3)?, isrc: None }, r.get::<_, String>(0)?))
            })
        });
        matching::best(&song.tags(), &all).cloned()
    }
}
