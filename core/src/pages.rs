//! What the services say, brought into the library: your saved albums, artists, playlists and
//! podcasts, and the pages you open. Screens show what's in the library and see it change.

use std::collections::{HashMap, HashSet};
use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

use futures_util::StreamExt;
use serde_json::Value;

use crate::core::{SPOTIFY_PLAYBACK, StreamCore, held, lock};
use crate::library::ServiceList;
use crate::lists::Kept;
use crate::spotify::Session;
use crate::spotify::api::{self, WebApi};
use crate::soundcloud;
use crate::types::*;

/// Coming back to the app asks the services again after this.
const FRESH: Duration = Duration::from_secs(600);

fn spotify_list(p: &Value) -> Option<ServiceList> {
    let mut item = api::playlist_item(p)?;
    item.subtitle = p["owner"]["display_name"].as_str().unwrap_or("").to_string();
    Some(ServiceList {
        item,
        description: p["description"].as_str().filter(|d| !d.is_empty()).map(plain),
        snapshot: p["snapshot_id"].as_str().map(str::to_string),
        made_for_you: p["owner"]["id"].as_str() == Some("spotify"),
    })
}

impl StreamCore {
    /// Your library on the services. Not `force`d, only when it wasn't asked for lately.
    pub(crate) async fn fetch_library(self: &Arc<Self>, force: bool) -> Result<(), CoreError> {
        // Coming back to the app is also when a dropped connection is made again.
        self.reconnect();
        self.download_added.notify_one();
        {
            let mut last = lock(&self.refreshed);
            if !force && last.is_some_and(|t| t.elapsed() < FRESH) {
                return Ok(());
            }
            *last = Some(Instant::now());
        }
        if self.soundcloud.signed_in() && self.prefs().is_on(Service::SoundCloud) && self.soundcloud.refresh_library().await.is_err() {
            aza_rt::warn!("SoundCloud's library couldn't be read");
        }
        let spotify = if self.prefs().is_on(Service::Spotify) { self.fetch_spotify().await } else { Ok(()) };
        self.sync_playlists().await;
        self.clone().fetch_ahead();
        spotify
    }

    /// Fetches the pages in the library that were never here, one after another and slowly enough that what's
    /// asked for on screen goes first: opened, each is there, with a network or without.
    fn fetch_ahead(self: Arc<Self>) {
        if self.metered.load(Ordering::Relaxed) || self.ahead.swap(true, Ordering::AcqRel) {
            return;
        }
        let (rt, weak) = (self.rt.clone(), Arc::downgrade(&self));
        let pages = self.pages_ahead();
        drop(self);
        rt.spawn(async move {
            for id in pages {
                let Some(me) = weak.upgrade() else { return };
                if me.metered.load(Ordering::Relaxed) || held(&me.web).is_none() {
                    break;
                }
                let artist = id.contains(":artist:");
                let known = me.is_whole(&id) || (!id.contains(":album:") && !id.contains(":playlist:") && crate::api::PageFeed::read(&me, &id).is_some());
                // A service that has had enough says so to everything: the rest waits for the next time.
                if !known && me.fetch_page(&id).await.is_err_and(|e| e.to_string().contains("rate limiting") || e.to_string() == "No connection") {
                    break;
                }
                drop(me);
                if !known {
                    // An artist's page asks for all their releases, ten at a time.
                    tokio::time::sleep(Duration::from_millis(if artist { 4096 } else { 1024 })).await;
                }
            }
            if let Some(me) = weak.upgrade() {
                me.ahead.store(false, Ordering::Release);
            }
        });
    }

    /// What he's likeliest to open first.
    fn pages_ahead(&self) -> Vec<String> {
        self.lib.read(|db| {
            let sql = "SELECT item ->> 'id' FROM pins WHERE item ->> 'id' LIKE 'spotify:%'
                UNION ALL SELECT id FROM (SELECT id FROM recents WHERE id LIKE 'spotify:%' ORDER BY at DESC)
                UNION ALL SELECT id FROM (SELECT id FROM lists WHERE id LIKE 'spotify:%' ORDER BY position)
                UNION ALL SELECT id FROM (SELECT id FROM albums WHERE saved = 1 AND source = 1 AND whole IS NULL ORDER BY added DESC)
                UNION ALL SELECT id FROM shows WHERE saved = 1
                UNION ALL SELECT id FROM (SELECT id FROM artists WHERE saved = 1 AND source = 1 ORDER BY k_name)";
            let mut seen = std::collections::HashSet::new();
            let all: Vec<Option<String>> = db.query(sql, (), |r| r.get(0))?;
            Ok(all.into_iter().flatten().filter(|id| !id.contains(":track:") && !id.contains(":episode:") && seen.insert(id.clone())).collect())
        })
    }

    async fn fetch_spotify(&self) -> Result<(), CoreError> {
        let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
        let page = [("limit", "50".to_string())];
        let artists = [("type", "artist".to_string()), ("limit", "50".to_string())];
        let (albums, artists, playlists, shows) = tokio::join!(
            web.all_pages("/me/albums", &page, 5_000),
            web.all_pages("/me/following", &artists, 5_000),
            web.all_pages("/me/playlists", &page, 2_000),
            web.all_pages("/me/shows", &page, 2_000),
        );
        // What couldn't be read stays as it was.
        if let Ok(all) = &shows {
            let one = |s: &Value| Some((api::show_item(&s["show"])?, s["show"]["description"].as_str().map(str::to_string)));
            self.lib.save_shows(all.iter().filter_map(one).collect());
        }
        if let Ok(all) = &albums {
            let one = |a: &Value| Some((api::album_item(&a["album"])?, a["album"]["artists"][0]["uri"].as_str().map(str::to_string), api::year_of(&a["album"])));
            self.lib.save_albums(all.iter().filter_map(one).collect());
            // Each comes with its songs, up to 50: then its page is here before anyone opens it.
            for a in all.iter().map(|a| &a["album"]).filter(|a| a["tracks"]["next"].is_null()) {
                let (Some(id), Some(songs)) = (a["uri"].as_str(), a["tracks"]["items"].as_array().filter(|s| !s.is_empty())) else { continue };
                if !self.is_whole(id) {
                    self.lib.streamed(&songs.iter().filter_map(|t| api::track_row(t, Some(a))).collect::<Vec<_>>());
                    self.lib.whole(id, a["label"].as_str().unwrap_or(""));
                }
            }
        }
        if let Ok(all) = &artists {
            self.lib.save_artists(all.iter().filter_map(api::artist_item).collect());
        }
        if let Ok(all) = &playlists {
            self.lib.save_lists("spotify:", all.iter().filter_map(spotify_list).collect());
        }
        if let (Err(e), Err(_), Err(_), Err(_)) = (albums, artists, playlists, shows) {
            return Err(e.into());
        }
        self.fetch_photos(&web).await;
        Ok(())
    }

    /// Your files' artists get their photo from Spotify when it has one of exactly that name.
    async fn fetch_photos(&self, web: &WebApi) {
        let ask = |(id, name): (String, String)| async move {
            let q = [("q", format!("artist:\"{name}\"")), ("type", "artist".into()), ("limit", "5".into())];
            let v = web.get("/search", &q).await.ok()?;
            let same = |a: &&Value| a["name"].as_str().is_some_and(|n| n.eq_ignore_ascii_case(&name));
            Some((id, v["artists"]["items"].as_array()?.iter().find(same).and_then(api::best_image)))
        };
        let found: Vec<_> = futures_util::stream::iter(self.lib.without_photo(256)).map(ask).buffer_unordered(4).filter_map(std::future::ready).collect().await;
        if !found.is_empty() {
            self.lib.set_photos(found);
        }
    }

    /// Whether all of a page's songs are here, so that playing it needn't ask first.
    pub(crate) fn is_whole(&self, id: &str) -> bool {
        match (Source::of(id), id.split(':').nth(1)) {
            (Source::Local, _) => true,
            (_, Some("album")) => {
                let id = id.to_owned();
                self.lib.read(move |db| Ok(db.one("SELECT whole IS NOT NULL FROM albums WHERE id = ?1", [id], |r| r.get(0))?.unwrap_or(false)))
            }
            (Source::Spotify, Some("playlist")) => self.lib.list_is_fresh(id),
            _ => false,
        }
    }

    /// Brings a page up to date from its service. A page that's only here needs nothing.
    pub(crate) async fn fetch_page(self: &Arc<Self>, id: &str) -> Result<(), CoreError> {
        match (Source::of(id), id.split(':').nth(1).unwrap_or("")) {
            (Source::Local, _) => Ok(()),
            // An album fetched whole once doesn't change.
            (Source::Spotify, "album") if self.is_whole(id) => Ok(()),
            (Source::Spotify, "album") => self.fetch_album(id).await,
            (Source::Spotify, "playlist") => self.fetch_playlist(id).await,
            (Source::Spotify, "artist") => self.fetch_artist(id).await,
            (Source::Spotify, "show") => self.fetch_show(id).await,
            (Source::SoundCloud, kind) => {
                let n = soundcloud::number(id).ok_or(CoreError::NotFound)?;
                if kind == "artist" { self.fetch_uploader(id, n).await } else { Ok(self.soundcloud.playlist(n).await.map(drop)?) }
            }
            _ => Err(CoreError::NotFound),
        }
    }

    async fn fetch_album(&self, id: &str) -> Result<(), CoreError> {
        let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
        let v = web.get(&format!("/albums/{}", api::bare_id(id)), &[]).await?;
        let item = api::album_item(&v).ok_or(CoreError::NotFound)?;
        let mut songs = v["tracks"]["items"].as_array().cloned().unwrap_or_default();
        if let Some(next) = v["tracks"]["next"].as_str() {
            songs.extend(web.all_pages(next, &[], 500).await?);
        }
        self.lib.streamed(&songs.iter().filter_map(|t| api::track_row(t, Some(&v))).collect::<Vec<_>>());
        self.lib.put_album(&item, v["artists"][0]["uri"].as_str(), api::year_of(&v), None);
        self.lib.whole(id, v["label"].as_str().unwrap_or(""));
        Ok(())
    }

    async fn fetch_playlist(&self, id: &str) -> Result<(), CoreError> {
        let session = held(&self.session);
        let there = format!("/playlists/{}", api::bare_id(id));
        let from_web = async {
            let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
            let v = web.get(&there, &[("fields", "uri,name,description,images,owner,snapshot_id".into())]).await?;
            let list = spotify_list(&v).ok_or(CoreError::NotFound)?;
            let items = web.all_pages(&format!("{there}/items"), &[("limit", "100".into())], 10_000).await?;
            Ok::<_, CoreError>((list, items))
        };
        let (list, items) = match from_web.await {
            Ok(got) => got,
            Err(e) => {
                // Those Spotify made are closed to apps like yours: they come over the session.
                let Some(session) = session else { return Err(e) };
                let Ok((name, songs)) = session.playlist(id.to_owned()).await else { return Err(e) };
                self.lib.streamed(&songs);
                let item = self.lib.item(id).unwrap_or(Item {
                    id: id.into(),
                    kind: ItemKind::Playlist,
                    source: Source::Spotify,
                    title: name,
                    subtitle: "Spotify".into(),
                    art: songs.first().and_then(|s| s.art.clone()),
                    downloaded: false,
                });
                let list = ServiceList { item, description: None, snapshot: None, made_for_you: true };
                self.lib.set_list_songs(list, songs.into_iter().map(|s| s.id).collect());
                return Ok(());
            }
        };
        let (mut rows, mut ids) = (vec![], vec![]);
        for i in &items {
            let t = if i["item"].is_object() { &i["item"] } else { &i["track"] };
            if let Some(local) = t["uri"].as_str().and_then(|u| u.strip_prefix("spotify:local:")) {
                // A file in a Spotify playlist: yours, if it's here.
                let parts: Vec<String> =
                    local.split(':').map(|p| urlencoding::decode(&p.replace('+', " ")).map(|s| s.into_owned()).unwrap_or_default()).collect();
                if let [artist, album, title, ..] = &parts[..] {
                    ids.extend(self.lib.file_like(artist, album, title));
                }
            } else if let Some(r) = api::track_row(t, None) {
                ids.push(r.id.clone());
                rows.push(r);
            }
        }
        self.lib.streamed(&rows);
        self.lib.set_list_songs(list, ids);
        Ok(())
    }

    /// The session, waiting a little for one still connecting: a link can open a page before it's up.
    async fn session_for_page(&self) -> Option<Arc<dyn Session>> {
        if self.listener.secret(SPOTIFY_PLAYBACK.into()).is_some() && self.prefs().is_on(Service::Spotify) {
            for _ in 0..64 {
                if held(&self.session).is_some() || !self.reconnecting.load(std::sync::atomic::Ordering::Acquire) {
                    break;
                }
                tokio::time::sleep(Duration::from_millis(128)).await;
            }
        }
        held(&self.session)
    }

    /// From the Spotify apps' own query, which has the popular songs, the bio and the numbers;
    /// every release from the Web API, of which the query only gives some.
    async fn fetch_artist(&self, id: &str) -> Result<(), CoreError> {
        let web = held(&self.web);
        let all = async {
            // At most ten a page, for apps like yours.
            let q = [("include_groups", "album,single,compilation".into()), ("limit", "10".into()), ("market", "from_token".into())];
            let found = web.as_ref()?.all_pages(&format!("/artists/{}/albums", api::bare_id(id)), &q, 1000).await.ok()?;
            Some(found.iter().filter_map(api::web_release).collect::<Vec<_>>())
        };
        let kept = if let Some(session) = self.session_for_page().await {
            let vars = serde_json::json!({ "uri": id, "locale": "", "includePrerelease": true });
            let (v, all) = tokio::join!(session.ask(api::ARTIST_OVERVIEW, vars), all);
            let mut a = api::artist_overview(&v?).ok_or(CoreError::NotFound)?;
            a.info.biography = a.info.biography.map(|b| plain(&b).trim().to_string());
            self.lib.put_artist(&a.item, None);
            self.lib.streamed(&a.top);
            let heard = a.info.monthly_listeners;
            Kept {
                songs: a.top.into_iter().map(|r| r.id).collect(),
                detail: if heard > 0 { format!("{} monthly listeners", thousands(heard)) } else { String::new() },
                releases: merge(a.releases, all),
                artist: Some(a.info),
                episodes: vec![],
            }
        } else {
            let web = web.as_ref().ok_or(CoreError::NotSignedIn)?;
            let there = format!("/artists/{}", api::bare_id(id));
            let (artist, all) = tokio::join!(web.get(&there, &[]), all);
            self.lib.put_artist(&api::artist_item(&artist?).ok_or(CoreError::NotFound)?, None);
            // The songs and the bio of last time are better than none.
            let last: Kept = self.lib.page(id).and_then(|(j, _)| serde_json::from_str(&j).ok()).unwrap_or_default();
            Kept { releases: merge(last.releases.clone(), all), ..last }
        };
        self.lib.set_page(id, serde_json::to_string(&kept).unwrap_or_default());
        Ok(())
    }

    async fn fetch_show(&self, id: &str) -> Result<(), CoreError> {
        let web = held(&self.web);
        let mut episodes = vec![];
        if let Some(web) = &web {
            let there = format!("/shows/{}", api::bare_id(id));
            let (list, limit) = (format!("{there}/episodes"), [("limit", "50".to_string())]);
            let (show, list) = tokio::join!(web.get(&there, &[]), web.get(&list, &limit));
            if let Ok(v) = &show
                && let Some(i) = api::show_item(v)
            {
                self.lib.put_show(&i, v["description"].as_str(), None);
                let all = list.as_ref().ok().and_then(|l| l["items"].as_array());
                episodes = all.into_iter().flatten().filter_map(|e| api::episode_row(e, &i)).collect();
            }
        }
        if episodes.is_empty()
            && let Some(session) = self.session_for_page().await
            && let Ok(s) = session.show(id.to_owned()).await
        {
            self.lib.put_show(&s.item, Some(&s.description), None);
            episodes = s.episodes;
        }
        if self.lib.item(id).is_none() {
            return Err(if web.is_none() { CoreError::NotSignedIn } else { CoreError::NotFound });
        }
        if episodes.is_empty() && self.lib.page(id).is_some() {
            return Err(failed("Spotify can't be reached"));
        }
        self.lib.streamed(&episodes.iter().map(|e| e.row.clone()).collect::<Vec<_>>());
        for e in &episodes {
            // Spotify's place in an episode that wasn't started here.
            if let Some((ms, played)) = e.left.filter(|l| l.0 > 0 || l.1)
                && self.lib.episode(&e.row.id).is_none()
            {
                self.lib.set_episode(&e.row.id, ms, played);
            }
        }
        let kept = Kept {
            songs: episodes.iter().map(|e| e.row.id.clone()).collect(),
            episodes: episodes.into_iter().map(|e| (e.released, e.description)).collect(),
            ..Default::default()
        };
        self.lib.set_page(id, serde_json::to_string(&kept).unwrap_or_default());
        Ok(())
    }

    /// Who uploads to SoundCloud: their songs, newest first.
    async fn fetch_uploader(&self, id: &str, n: u64) -> Result<(), CoreError> {
        let (there, limit) = (format!("/users/{n}/tracks"), [("limit", "50".to_string())]);
        let user = format!("/users/{n}");
        let (user, songs) = tokio::join!(self.soundcloud.get(&user, &[]), self.soundcloud.all_pages(&there, &limit, 200));
        let (user, songs) = (user?, songs?);
        self.lib.put_artist(&soundcloud::user_item(&user).ok_or(CoreError::NotFound)?, None);
        let rows: Vec<Streamed> = songs.iter().filter_map(soundcloud::track_row).collect();
        self.lib.streamed(&rows);
        let followers = user["followers_count"].as_u64().unwrap_or(0);
        let kept = Kept {
            songs: rows.into_iter().map(|r| r.id).collect(),
            detail: format!("{} followers on SoundCloud", thousands(followers)),
            artist: Some(ArtistInfo {
                biography: user["description"].as_str().filter(|d| !d.is_empty()).map(str::to_string),
                header: None,
                monthly_listeners: 0,
                followers,
                world_rank: None,
                top_cities: vec![],
            }),
            ..Default::default()
        };
        self.lib.set_page(id, serde_json::to_string(&kept).unwrap_or_default());
        Ok(())
    }

    /// Saves an album, playlist or podcast on Spotify, or follows an artist; or takes it out.
    pub(crate) async fn save(&self, id: &str, on: bool) -> Result<(), CoreError> {
        let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
        // Shown at once, and taken back if it's refused.
        self.lib.set_saved(id, on);
        let method = if on { reqwest::Method::PUT } else { reqwest::Method::DELETE };
        web.request(method, "/me/library", &[("uris", id.to_owned())], None).await.inspect_err(|_| self.lib.set_saved(id, !on))?;
        Ok(())
    }

    /// A Spotify song carried on from another device: in its album or playlist if that's known.
    pub(crate) async fn hand_over(self: &Arc<Self>, id: &str, ms: u32, context: Option<String>) -> Result<(), CoreError> {
        if let Some(c) = context.filter(|c| c.starts_with("spotify:"))
            && let Ok(songs) = self.songs_or_fetch(SongList::Of { id: c.clone() }).await
            && let Some(at) = songs.iter().position(|t| t.id == id)
        {
            let title = self.lib.item(&c).map(|i| i.title);
            self.player().play(songs.into_iter().map(Arc::new).collect(), at, title, Some(c), false);
        } else {
            if self.lib.track(id).is_none() {
                let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
                let v = web.get(&format!("/tracks/{}", api::bare_id(id)), &[]).await?;
                self.lib.streamed(&[api::track_row(&v, None).ok_or(CoreError::NotFound)?]);
            }
            let t = self.lib.track(id).ok_or(CoreError::NotFound)?;
            self.player().play(vec![Arc::new(t)], 0, None, None, false);
        }
        self.player().seek(ms);
        Ok(())
    }
}

/// Every release, newest first, by the kind the overview gives it (it knows EPs), without the
/// copies Spotify has of the same one.
fn merge(overview: Vec<Release>, all: Option<Vec<Release>>) -> Vec<Release> {
    let known: HashMap<String, ReleaseKind> = overview.iter().map(|r| (r.item.id.clone(), r.kind)).collect();
    let mut out = all.unwrap_or_default();
    for r in &mut out {
        if let Some(kind) = known.get(&r.item.id).filter(|k| **k != r.kind) {
            r.kind = *kind;
            r.item.subtitle = api::release_subtitle(&r.date, *kind);
        }
    }
    let seen: HashSet<String> = out.iter().map(|r| r.item.id.clone()).collect();
    out.extend(overview.into_iter().filter(|r| !seen.contains(&r.item.id)));
    out.sort_by(|a, b| b.date.cmp(&a.date));
    let mut titles = HashSet::new();
    out.retain(|r| titles.insert((r.item.title.to_lowercase(), r.kind as u8)));
    out
}

/// "1,234,567".
fn thousands(n: u64) -> String {
    let s = n.to_string();
    let mut out = String::new();
    for (i, c) in s.chars().enumerate() {
        if i > 0 && (s.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

/// Without tags and entities.
fn plain(s: &str) -> String {
    let mut inside = false;
    let kept: String = s
        .chars()
        .filter(|c| match c {
            '<' => {
                inside = true;
                false
            }
            '>' if inside => {
                inside = false;
                false
            }
            _ => !inside,
        })
        .collect();
    kept.replace("&#x27;", "'").replace("&#39;", "'").replace("&quot;", "\"").replace("&lt;", "<").replace("&gt;", ">").replace("&amp;", "&")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn numbers_and_descriptions_read_well() {
        assert_eq!(thousands(1_234_567), "1,234,567");
        assert_eq!(thousands(12), "12");
        assert_eq!(plain("<a href=x>Rock</a> &amp; roll, it&#x27;s"), "Rock & roll, it's");
    }
}
