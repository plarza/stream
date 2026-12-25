//! What a list shows, as one statement: the same for the screen that watches it and for the
//! player that plays it.

use aza_store::rusqlite::types::Value;
use aza_store::{Db, Query, View, Window};

use crate::library::{SONG, covers, item, item_by_id, sorting, track};
use crate::types::*;

/// A `SELECT` with its values, and the columns it's in order by. The last of them is `key`, a text
/// that tells every row apart.
pub struct Listing {
    pub sql: String,
    pub values: Vec<Value>,
    order: &'static str,
    newest: bool,
    /// Its length, where that can be told without making the rows.
    length: Option<&'static str>,
}

impl Listing {
    fn new(order: &'static str) -> Listing {
        Listing { sql: String::new(), values: vec![], order, newest: false, length: None }
    }

    fn bind(&mut self, v: impl Into<Value>) -> String {
        self.values.push(v.into());
        format!("?{}", self.values.len())
    }

    /// The first `limit` rows, watched and counted.
    pub fn view(self, limit: u32) -> View {
        let q = Query::new(&self.sql, self.values).key("key");
        let q = if self.newest { q.newest(self.order) } else { q.oldest(self.order) };
        let view = View::new(q, Window::At { offset: 0, limit });
        match self.length {
            Some(sql) => view.counted_by(sql, []),
            None => view.counted(),
        }
    }

    /// The statement that counts it, and whether it takes the list's values.
    pub fn count(&self) -> (String, bool) {
        self.length.map_or_else(|| (format!("SELECT count(*) FROM ({})", self.sql), true), |sql| (sql.into(), false))
    }

    /// All of it, in order.
    pub fn ordered(&self) -> String {
        let way = if self.newest { " DESC" } else { "" };
        let order: Vec<String> = self.order.split(", ").map(|c| format!("{c}{way}")).collect();
        format!("SELECT * FROM ({}) ORDER BY {}", self.sql, order.join(", "))
    }

    /// Every song, each with its key.
    pub fn all(&self, db: &Db<'_>) -> aza_store::Result<Vec<(String, Track)>> {
        db.query(&self.ordered(), aza_store::rusqlite::params_from_iter(&self.values), |r| Ok((r.get(15)?, track(r)?)))
    }
}

fn off(prefs: &Preferences) -> String {
    let all = [(Service::Files, 0), (Service::Spotify, 1), (Service::SoundCloud, 2)];
    all.iter().filter(|(s, _)| !prefs.is_on(*s)).map(|(_, n)| n.to_string()).collect::<Vec<_>>().join(", ")
}

/// Of an entry of one of your playlists, the copy that plays: the best sounding on a service that's
/// on, SoundCloud's last, since those are fetched whole first; or any copy at all.
fn best_copy(prefs: &Preferences) -> String {
    format!(
        // Each looked up by its own index: joined by OR, every song would be read for each of the playlist's.
        "SELECT x.n FROM tracks x WHERE x.n IN (SELECT n FROM tracks WHERE hash = e.song ->> 'hash' UNION ALL
            SELECT n FROM tracks WHERE id = e.song ->> 'spotify' UNION ALL SELECT n FROM tracks WHERE id = e.song ->> 'soundcloud')
         ORDER BY x.source IN ({}), x.source = 2, x.good DESC, x.path IS NULL LIMIT 1",
        off(prefs)
    )
}

/// The songs of a list: [`SONG`]'s columns, `key` and those it's sorted by.
pub fn songs(list: &SongList, order: &SongOrder, prefs: &Preferences) -> Listing {
    let mut l = Listing::new("key");
    let (key, place, from, own): (&str, &str, String, &'static str) = match list {
        SongList::Uploads => ("t.id", "0", "tracks t WHERE t.source = 0".into(), "k_title, key"),
        SongList::Downloaded => {
            l.newest = true;
            ("t.id", "0", "tracks t WHERE t.kept > ''".into(), "added, key")
        }
        SongList::These { ids } => {
            let ids = l.bind(serde_json::to_string(ids).unwrap_or_default());
            ("printf('%08d', j.key)", "j.key", format!("json_each({ids}) j CROSS JOIN tracks t ON t.id = j.value WHERE 1"), "place, key")
        }
        SongList::Of { id } => {
            let bare = id.strip_prefix("stream:playlist:");
            let v = l.bind(bare.unwrap_or(id).to_owned());
            match id.split(':').nth(1) {
                _ if bare.is_some() => {
                    let from = format!("entries e JOIN tracks t ON t.n = ({}) WHERE e.id > {v} || '/' AND e.id < {v} || '0'", best_copy(prefs));
                    ("e.id", "e.position", from, "place, key")
                }
                Some("album") => ("t.id", "0", format!("tracks t WHERE t.album_id = {v}"), "disc_no, track_no, k_title, key"),
                Some("playlist") => {
                    let from = format!("list_songs l CROSS JOIN tracks t ON t.id = l.track WHERE l.list = {v}");
                    ("printf('%08d', l.position)", "l.position", from, "place, key")
                }
                Some("artist") if id.starts_with("local:") => {
                    ("t.id", "0", format!("tracks t WHERE t.artist_id = {v}"), "k_album, disc_no, track_no, key")
                }
                // An artist's popular songs and a podcast's episodes, as their page last said.
                _ => {
                    let from = format!("pages p JOIN json_each(p.json, '$.songs') j CROSS JOIN tracks t ON t.id = j.value WHERE p.id = {v}");
                    ("printf('%08d', j.key)", "j.key", from, "place, key")
                }
            }
        }
    };
    l.order = match order.sort {
        SongSort::Own => own,
        SongSort::Title => "k_title, key",
        SongSort::Artist => "k_artist, k_album, disc_no, track_no, key",
        SongSort::Album => "k_album, disc_no, track_no, key",
        SongSort::Length => "ms, key",
    };
    l.newest = (l.newest && order.sort == SongSort::Own) != order.reversed;
    l.sql = format!("SELECT {SONG}, {key} AS key, {place} AS place, t.kept = '' AS coming, t.added AS added, t.k_title AS k_title, t.k_artist AS k_artist, t.k_album AS k_album FROM {from}");
    for word in sorting(&order.find).split(' ').filter(|w| !w.is_empty()) {
        let w = l.bind(word.to_owned());
        l.sql += &format!(" AND instr(t.k_title || ' ' || t.k_artist || ' ' || t.k_album, {w}) > 0");
    }
    l
}

/// Playlists that are copies of your own, which shows once.
const COPIES: &str = "SELECT spotify ->> 'id' FROM playlists WHERE spotify ->> 'id' IS NOT NULL
    UNION ALL SELECT soundcloud ->> 'id' FROM playlists WHERE soundcloud ->> 'id' IS NOT NULL";

/// A section of covers: `covers`' columns, then `key`.
pub fn shelf(shelf: Shelf, find: &str, prefs: &Preferences) -> Listing {
    let mut l = Listing::new("k, key");
    let (off, mut search) = (off(prefs), String::new());
    for word in sorting(find).split(' ').filter(|w| !w.is_empty()) {
        let w = l.bind(word.to_owned());
        search += &format!(" AND instr(lower(name), {w}) > 0");
    }
    let from = |table: &str, name: &str, k: &str, which: &str| {
        let search = search.replace("name", name);
        format!("SELECT {}, a.id AS key, {k} AS k FROM {table} a WHERE {which}{search}", covers(table))
    };
    l.sql = match shelf {
        Shelf::Playlists => {
            l.order = "g, k, key";
            let yours = from("playlists", "a.name || ' '", "0 AS g, -ifnull(a.made, 0)", "1").replacen("a.id AS key", "'stream:playlist:' || a.id AS key", 1);
            let which = format!("a.saved = 1 AND a.id NOT IN ({COPIES}) AND CASE WHEN a.id LIKE 'soundcloud:%' THEN 2 ELSE 1 END NOT IN ({off})");
            format!("{yours} UNION ALL {}", from("lists", "a.name || ' ' || a.owner", "1 + a.made_for_you AS g, a.position", &which))
        }
        Shelf::Albums => {
            l.newest = true;
            from("albums", "a.title || ' ' || a.artist", "a.added", &format!("a.saved = 1 AND a.source > 0 AND a.source NOT IN ({off})"))
        }
        Shelf::Artists => from("artists", "a.name", "a.k_name", &format!("a.saved = 1 AND a.source > 0 AND a.source NOT IN ({off})")),
        Shelf::UploadedAlbums => from("albums", "a.title || ' ' || a.artist", "a.k_title", "a.saved = 1 AND a.source = 0"),
        Shelf::UploadedArtists => from("artists", "a.name", "a.k_name", "a.saved = 1 AND a.source = 0"),
        Shelf::Podcasts => from("shows", "a.title || ' ' || a.publisher", "a.position", &format!("a.saved = 1 AND 1 NOT IN ({off})")),
    };
    l
}

/// The song a play was of, as it is here: a file by its hash, or by its ID where it was played on
/// this device. `p` is `plays`, `me` this device's ID.
fn played(me: &str) -> String {
    format!(
        // Two questions and not one with an OR: that would read every song for every play.
        "plays p LEFT JOIN tracks t ON t.n = coalesce(
            (SELECT x.n FROM tracks x WHERE x.hash = p.hash ORDER BY x.path IS NULL LIMIT 1),
            (SELECT x.n FROM tracks x WHERE x.id = p.track ->> 'id' AND (x.source > 0 OR (p.hash IS NULL AND p.id LIKE {me} || '/%'))))"
    )
}

/// Every play, newest first: [`SONG`]'s columns, `key`, when, on which device, and whether it can
/// play. One whose song is gone is as it was noted.
pub fn history(me: &str) -> Listing {
    let mut l = Listing::new("at, key");
    l.length = Some("SELECT count(*) FROM plays");
    let me = l.bind(me.to_owned());
    // "Local" for a file; anything else plays from its service, here or not.
    let source = "CASE p.track ->> 'source' WHEN 'Local' THEN 0 WHEN 'SoundCloud' THEN 2 ELSE 1 END";
    let or = |column: &str, field: &str| format!("coalesce(t.{column}, p.track ->> '{field}') AS {column}");
    l.newest = true;
    l.sql = format!(
        "SELECT {}, coalesce(t.source, {source}) AS source, {}, {}, {}, t.artists AS artists, ifnull(coalesce(t.album, p.track ->> 'album'), '') AS album, {},
            coalesce(t.art, CASE WHEN p.track ->> 'art' LIKE 'http%' THEN p.track ->> 'art' END) AS art, coalesce(t.ms, p.track ->> 'duration_ms', 0) AS ms,
            ifnull(t.track_no, 0) AS track_no, ifnull(t.disc_no, 0) AS disc_no, ifnull(coalesce(t.quality, p.track ->> 'quality'), '') AS quality,
            t.kept > '' AS downloaded, ifnull(t.source = 0 AND t.path IS NULL, 0) AS remote,
            p.id AS key, p.at AS at, p.device AS device, (t.n IS NOT NULL OR {source} > 0) AS playable
         FROM {}",
        or("id", "id"),
        or("title", "title"),
        or("artist", "artist"),
        or("artist_id", "artist_id"),
        or("album_id", "album_id"),
        played(&me)
    );
    l
}

/// A row of [`history`].
pub fn play(r: &aza_store::rusqlite::Row<'_>) -> aza_store::rusqlite::Result<Play> {
    Ok(Play { track: track(r)?, played_at: r.get(16)?, device: r.get(17)?, playable: r.get(18)? })
}

/// A pin as it is on this device: its cover, its name, and a file by its hash.
pub fn pins(db: &Db<'_>) -> aza_store::Result<Vec<Item>> {
    let all = db.query("SELECT item, hash FROM pins ORDER BY position, id", (), |r| Ok((r.get::<_, Option<String>>(0)?, r.get::<_, Option<String>>(1)?)))?;
    let mut out = vec![];
    for (json, hash) in all {
        let Some(pin) = json.and_then(|j| serde_json::from_str::<Item>(&j).ok()) else { continue };
        let here = match &hash {
            Some(h) => db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.hash = ?1 ORDER BY t.path IS NULL LIMIT 1"), [h], track)?.map(|t| t.as_item()),
            None => item_by_id(db, &pin.id)?,
        };
        out.push(match here {
            // The library's copy may have no cover where the pin does.
            Some(i) => Item { art: i.art.or(pin.art), ..i },
            None => pin,
        });
    }
    Ok(out)
}

/// Home: pins, what was opened or played from here, and what was heard lately anywhere.
pub fn home(db: &Db<'_>, me: &str, prefs: &Preferences) -> aza_store::Result<Home> {
    let shown = |i: &Item| prefs.is_on(Service::of(i.source));
    let pins = pins(db)?.into_iter().filter(shown).collect();
    let mut recents = vec![];
    let opened = db.query("SELECT item, at FROM recents ORDER BY at DESC, id LIMIT 64", (), |r| Ok((r.get::<_, String>(0)?, r.get::<_, i64>(1)?)))?;
    for (json, at) in opened {
        let Ok(kept) = serde_json::from_str::<Item>(&json) else { continue };
        let i = item_by_id(db, &kept.id)?.unwrap_or(kept);
        if shown(&i) {
            recents.push((at, i));
        }
    }
    let mut all = recents.clone();
    let list = history(me);
    let lately = format!("SELECT * FROM ({}) ORDER BY at DESC, key DESC LIMIT 256", list.sql);
    let mut known = std::collections::HashMap::new();
    let mut by_id = |id: &str| -> aza_store::Result<Option<Item>> {
        if !known.contains_key(id) {
            known.insert(id.to_owned(), item_by_id(db, id)?);
        }
        Ok(known[id].clone())
    };
    for p in db.query(&lately, aza_store::rusqlite::params_from_iter(&list.values), play)? {
        if !shown(&p.track.as_item()) {
            continue;
        }
        // A song brings its album and its artists along.
        let t = p.track;
        let at = p.played_at * 1000;
        all.push((at, t.as_item()));
        for id in t.album_id.iter().chain(t.artists.iter().map(|a| &a.id)) {
            all.extend(by_id(id)?.map(|i| (at, i)));
        }
    }
    for (at, i) in recents.iter().filter(|(_, i)| i.kind == ItemKind::Album) {
        let by = db.one("SELECT artist_id FROM albums WHERE id = ?1", [&i.id], |r| r.get::<_, Option<String>>(0))?.flatten();
        if let Some(by) = by {
            all.extend(by_id(&by)?.map(|a| (*at, a)));
        }
    }
    all.sort_by_key(|(at, _)| std::cmp::Reverse(*at));
    let mut seen = std::collections::HashSet::new();
    all.retain(|(_, i)| seen.insert(i.id.clone()));
    let of = |kind| all.iter().filter(|(_, i)| i.kind == kind).take(12).map(|(_, i)| i.clone()).collect();
    Ok(Home {
        pins,
        artists: of(ItemKind::Artist),
        albums: of(ItemKind::Album),
        songs: of(ItemKind::Track),
        recents: recents.into_iter().take(24).map(|(_, i)| i).collect(),
    })
}

/// What an artist's or a podcast's page said last, kept to open with.
#[derive(Clone, Debug, Default, PartialEq, serde::Serialize, serde::Deserialize)]
#[serde(default)]
pub struct Kept {
    /// An artist's popular songs or a podcast's episodes, by ID.
    pub songs: Vec<String>,
    pub detail: String,
    pub releases: Vec<Release>,
    pub artist: Option<ArtistInfo>,
    /// Released and description, for each of `songs`.
    pub episodes: Vec<(String, String)>,
}

/// The top of a page, from what's here. `None` where nothing is known, or only some of an album.
pub fn page(db: &Db<'_>, id: &str, prefs: &Preferences) -> aza_store::Result<Option<Page>> {
    let Some(it) = item_by_id(db, id)? else { return Ok(None) };
    let kept: Option<Kept> = match db.one("SELECT json FROM pages WHERE id = ?1", [id], |r| r.get::<_, String>(0))? {
        Some(j) => serde_json::from_str(&j).ok(),
        None => None,
    };
    let list = songs(&SongList::Of { id: id.into() }, &SongOrder::default(), prefs);
    let sums = format!(
        "SELECT count(*), ifnull(sum(ms), 0), ifnull(sum(source = 1 OR remote), 0), ifnull(sum(downloaded), 0), ifnull(sum(coming), 0), min(quality), max(quality)
         FROM ({})",
        list.sql
    );
    let row = |r: &aza_store::rusqlite::Row<'_>| {
        let quality = (r.get::<_, Option<String>>(5)?, r.get::<_, Option<String>>(6)?);
        Ok((r.get(0)?, r.get::<_, i64>(1)? as u64, r.get(2)?, r.get(3)?, r.get(4)?, quality.0.filter(|q| Some(q) == quality.1.as_ref() && !q.is_empty())))
    };
    let (songs, ms, can_download, downloaded, coming, quality): (u32, u64, u32, u32, u32, Option<String>) =
        db.one(&sums, aza_store::rusqlite::params_from_iter(&list.values), row)?.unwrap_or_default();
    let mut p = Page {
        detail: detail(None, songs, ms),
        description: None,
        songs,
        can_download,
        downloaded,
        coming,
        current: None,
        quality,
        by: None,
        saved: false,
        pinned: pins(db)?.iter().any(|p| p.id == id),
        releases: vec![],
        artist: None,
        episodes: vec![],
        copies: vec![],
        item: it,
    };
    match p.item.kind {
        ItemKind::Album => {
            let (year, saved, whole) = db
                .one("SELECT year, saved, whole FROM albums WHERE id = ?1", [id], |r| Ok((r.get::<_, Option<u32>>(0)?, r.get::<_, bool>(1)?, r.get::<_, Option<String>>(2)?)))?
                .unwrap_or_default();
            if p.item.source != Source::Local && whole.is_none() {
                return Ok(None);
            }
            p.detail = detail(year, songs, ms);
            let first = format!("SELECT {SONG} FROM tracks t WHERE t.album_id = ?1 ORDER BY t.disc_no, t.track_no, t.k_title LIMIT 1");
            p.by = db.one(&first, [id], track)?.and_then(|t| t.artists.into_iter().next());
            p.saved = saved && p.item.source != Source::Local;
            p.description = whole.filter(|l| !l.is_empty()).map(|l| format!("℗ {l}"));
        }
        ItemKind::Playlist => {
            p.description = db.one("SELECT description FROM lists WHERE id = ?1", [id], |r| r.get(0))?.flatten();
            if p.item.source != Source::Local && songs == 0 {
                return Ok(None);
            }
        }
        ItemKind::Artist if p.item.source == Source::Local => {
            let row = |r: &aza_store::rusqlite::Row<'_>| Ok((item(r)?, r.get::<_, Option<u32>>(7)?));
            let sql = format!("SELECT {}, a.year FROM albums a WHERE a.artist_id = ?1 ORDER BY a.year DESC, a.k_title", covers("albums"));
            let albums = db.query(&sql, [id], row)?;
            p.detail = format!("{} album{}", albums.len(), if albums.len() == 1 { "" } else { "s" });
            let release = |(mut i, year): (Item, Option<u32>)| {
                let date = year.map_or(String::new(), |y| y.to_string());
                i.subtitle = date.clone();
                Release { item: i, kind: ReleaseKind::Album, date }
            };
            p.releases = albums.into_iter().map(release).collect();
        }
        ItemKind::Artist => {
            let Some(k) = kept else { return Ok(None) };
            p.saved = db.one("SELECT saved FROM artists WHERE id = ?1", [id], |r| r.get(0))?.unwrap_or(false);
            (p.detail, p.releases, p.artist) = (k.detail, k.releases, k.artist);
        }
        ItemKind::Show => {
            let Some(k) = kept else { return Ok(None) };
            let (saved, description) = db.one("SELECT saved, description FROM shows WHERE id = ?1", [id], |r| Ok((r.get(0)?, r.get(1)?)))?.unwrap_or_default();
            (p.saved, p.description) = (saved, description);
            p.detail = format!("{} episode{}", k.songs.len(), if k.songs.len() == 1 { "" } else { "s" });
            for (id, (released, description)) in k.songs.iter().zip(k.episodes) {
                let Some(track) = db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.id = ?1"), [id], track)? else { continue };
                let (resume_ms, played) = db.one("SELECT ms, played FROM episodes WHERE id = ?1", [id], |r| Ok((r.get(0)?, r.get(1)?)))?.unwrap_or_default();
                p.episodes.push(Episode { track, released, description, resume_ms, played });
            }
        }
        ItemKind::Track => return Ok(None),
    }
    Ok(Some(p))
}

/// "2018 · 12 songs · 44 min", or "18 sec" for something shorter than a minute.
fn detail(year: Option<u32>, songs: u32, ms: u64) -> String {
    let length = if ms < 60_000 { format!("{} sec", ms / 1000) } else { format!("{} min", ms / 60_000) };
    let songs = format!("{songs} song{} · {length}", if songs == 1 { "" } else { "s" });
    year.map_or(songs.clone(), |y| format!("{y} · {songs}"))
}
