//! Everything known on this device: your files, what the services said, pins, plays, playlists.
//!
//! One aza-store file. What your devices share is in aza-sync's collections (`songs`, `playlists`,
//! `entries`, `pins`, `plays`, `playing`, `settings`); the rest is this device's own. Screens read
//! it through live windows, so a change draws only the rows it changed.

use std::collections::{HashMap, HashSet};
use std::path::PathBuf;
use std::sync::Arc;

use aza_store::rusqlite::{self, Row, params};
use aza_store::text::{Index, Search};
use aza_store::{Db, Options, Store, Tx};
use aza_sync::{Collection, Fetch, Schema, Sync, SyncTx};

use crate::matching::quality;
use crate::scan;
use crate::types::*;

/// Kept the same on every device.
pub fn collections() -> Vec<Collection> {
    let song = ["path", "size", "title", "artist", "albumArtist", "album", "track", "disc", "year", "durationMs", "quality", "gain", "peak"];
    vec![
        // By the file's SHA-256, which `file` repeats for the engine.
        song.iter().fold(Collection::new("songs"), |c, f| c.value(f)).file("art", Fetch::Always).file("file", Fetch::OnDemand),
        // `spotify` and `soundcloud`: the copy kept there. `made`: when, in milliseconds.
        Collection::new("playlists").value("name").value("spotify").value("soundcloud").min("made"),
        // `<playlist>/<key>`. `song`: as the playlist holds it.
        Collection::new("entries").value("position").value("song"),
        Collection::new("pins").value("position").value("item").value("hash"),
        // `<device>/<second>`.
        Collection::new("plays").value("device").value("at").value("track").value("hash"),
        Collection::new("playing").value("state"),
        Collection::new("settings").value("value"),
    ]
}

const TABLES: &str = "
CREATE TABLE tracks (
    n INTEGER PRIMARY KEY,
    id TEXT NOT NULL UNIQUE,          -- local:track:<n or hash> | spotify:track:<id> | soundcloud:track:<n>
    source INTEGER NOT NULL,
    title TEXT NOT NULL,
    artist TEXT NOT NULL,
    artist_id TEXT,
    artists TEXT,                     -- JSON, when there are several
    album TEXT NOT NULL DEFAULT '',
    album_id TEXT,
    track_no INTEGER NOT NULL DEFAULT 0,
    disc_no INTEGER NOT NULL DEFAULT 0,
    year INTEGER,
    ms INTEGER NOT NULL DEFAULT 0,
    quality TEXT NOT NULL DEFAULT '',
    good INTEGER NOT NULL DEFAULT 0,  -- how good it sounds: matching::quality
    art TEXT,                         -- a web address, or the SHA-256 of a cover
    isrc TEXT,
    gain REAL,
    peak REAL,
    added INTEGER NOT NULL,
    hash TEXT,                        -- your files: the SHA-256
    path TEXT UNIQUE,                 -- here, in a music folder
    rel TEXT,                         -- its path inside that folder
    size INTEGER,
    mtime INTEGER,
    kept TEXT,                        -- downloaded: its name in the downloads folder; '' while it has to be fetched again
    k_title TEXT NOT NULL,
    k_artist TEXT NOT NULL,
    k_album TEXT NOT NULL
) STRICT;
CREATE INDEX tracks_album ON tracks(album_id, disc_no, track_no, n);
CREATE INDEX tracks_artist ON tracks(artist_id, k_album, disc_no, track_no, n);
CREATE INDEX tracks_title ON tracks(source, k_title, n);
CREATE INDEX tracks_hash ON tracks(hash) WHERE hash IS NOT NULL;
CREATE INDEX tracks_isrc ON tracks(isrc) WHERE isrc IS NOT NULL;
CREATE INDEX tracks_kept ON tracks(added, n) WHERE kept IS NOT NULL;

CREATE TABLE albums (
    n INTEGER PRIMARY KEY,
    id TEXT NOT NULL UNIQUE,
    source INTEGER NOT NULL,
    title TEXT NOT NULL,
    artist TEXT NOT NULL,
    artist_id TEXT,
    year INTEGER,
    art TEXT,
    added INTEGER NOT NULL,
    saved INTEGER NOT NULL DEFAULT 0, -- in the library; your files' always are
    whole TEXT,                       -- every song of it is here: its label
    k_title TEXT NOT NULL
) STRICT;
CREATE INDEX albums_artist ON albums(artist_id);
CREATE INDEX albums_shown ON albums(saved, source, k_title, n);

CREATE TABLE artists (
    n INTEGER PRIMARY KEY,
    id TEXT NOT NULL UNIQUE,
    source INTEGER NOT NULL,
    name TEXT NOT NULL,
    art TEXT,
    saved INTEGER NOT NULL DEFAULT 0,
    photo INTEGER NOT NULL DEFAULT 0, -- Spotify was asked for one
    k_name TEXT NOT NULL
) STRICT;
CREATE INDEX artists_shown ON artists(saved, source, k_name, n);

-- Spotify's and SoundCloud's playlists. Yours are `playlists`.
CREATE TABLE lists (
    n INTEGER PRIMARY KEY,
    id TEXT NOT NULL UNIQUE,
    name TEXT NOT NULL,
    owner TEXT NOT NULL DEFAULT '',
    art TEXT,
    description TEXT,
    snapshot TEXT,                    -- the version there, and the one whose songs are here
    songs_snapshot TEXT,
    made_for_you INTEGER NOT NULL DEFAULT 0,
    position INTEGER NOT NULL DEFAULT 0,
    saved INTEGER NOT NULL DEFAULT 1
) STRICT;
CREATE TABLE list_songs (list TEXT NOT NULL, position INTEGER NOT NULL, track TEXT NOT NULL, PRIMARY KEY (list, position)) WITHOUT ROWID;

CREATE TABLE shows (
    n INTEGER PRIMARY KEY,
    id TEXT NOT NULL UNIQUE,
    title TEXT NOT NULL,
    publisher TEXT NOT NULL DEFAULT '',
    art TEXT,
    description TEXT,
    saved INTEGER NOT NULL DEFAULT 0,
    position INTEGER NOT NULL DEFAULT 0
) STRICT;

-- What an artist's or a podcast's page said last, as JSON.
CREATE TABLE pages (id TEXT PRIMARY KEY, json TEXT NOT NULL, at INTEGER NOT NULL) STRICT, WITHOUT ROWID;
CREATE TABLE recents (id TEXT PRIMARY KEY, item TEXT NOT NULL, at INTEGER NOT NULL) STRICT;
CREATE TABLE picked (id TEXT PRIMARY KEY, item TEXT NOT NULL, at INTEGER NOT NULL) STRICT;
CREATE TABLE scrobbles (n INTEGER PRIMARY KEY, artist TEXT NOT NULL, track TEXT NOT NULL, album TEXT NOT NULL, at INTEGER NOT NULL, seconds INTEGER NOT NULL) STRICT;
CREATE TABLE episodes (id TEXT PRIMARY KEY, ms INTEGER NOT NULL, played INTEGER NOT NULL) STRICT;
CREATE TABLE misses (id TEXT PRIMARY KEY, at INTEGER NOT NULL) STRICT, WITHOUT ROWID;
CREATE TABLE kv (key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT, WITHOUT ROWID;

-- Files of this device whose songs it wrote, and whether the account's engine has seen to the file.
CREATE TABLE given (hash TEXT PRIMARY KEY, sent INTEGER NOT NULL DEFAULT 0) STRICT, WITHOUT ROWID;
-- Songs of other devices that changed and aren't in `tracks` as they are now.
CREATE TABLE arrived (hash TEXT PRIMARY KEY) STRICT, WITHOUT ROWID;
CREATE TRIGGER songs_in AFTER INSERT ON songs BEGIN INSERT OR IGNORE INTO arrived VALUES (new.id); END;
CREATE TRIGGER songs_on AFTER UPDATE ON songs BEGIN INSERT OR IGNORE INTO arrived VALUES (new.id); END;
CREATE TRIGGER songs_out AFTER DELETE ON songs BEGIN INSERT OR IGNORE INTO arrived VALUES (old.id); END;
CREATE INDEX entries_place ON entries(id, position);
-- A playlist's songs from the services are in `tracks` from the start, as the playlist knows them.
CREATE TRIGGER entries_in AFTER INSERT ON entries BEGIN STUBS END;
CREATE TRIGGER entries_on AFTER UPDATE OF song ON entries BEGIN STUBS END;
CREATE INDEX pins_place ON pins(position, id);
CREATE INDEX plays_at ON plays(at, id);

-- What search finds: a row for each thing in the library, kept by the triggers below.
CREATE TABLE names (n INTEGER PRIMARY KEY, id TEXT NOT NULL UNIQUE, kind TEXT NOT NULL, title TEXT NOT NULL, by TEXT NOT NULL) STRICT;
";

/// The triggers that keep `names` in step with a table: a thing is found while `when` holds.
fn named(table: &str, kind: &str, title: &str, by: &str, when: &str, columns: &str) -> String {
    let of = |r: &str, s: &str| s.replace('$', &format!("{r}."));
    let (new, old) = (of("new", when), of("old", when));
    let put = format!(
        "INSERT INTO names (id, kind, title, by) SELECT new.id, '{kind}', {}, {} WHERE {new}
         ON CONFLICT (id) DO UPDATE SET title = excluded.title, by = excluded.by WHERE title IS NOT excluded.title OR by IS NOT excluded.by;",
        of("new", title),
        of("new", by)
    );
    format!(
        "CREATE TRIGGER {table}_named_in AFTER INSERT ON {table} WHEN {new} BEGIN {put} END;
         CREATE TRIGGER {table}_named_on AFTER UPDATE OF {columns} ON {table} WHEN {new} OR {old} BEGIN
            DELETE FROM names WHERE id = old.id AND NOT ({new}); {put} END;
         CREATE TRIGGER {table}_named_out AFTER DELETE ON {table} WHEN {old} BEGIN DELETE FROM names WHERE id = old.id; END;\n"
    )
}

/// The songs an entry names, noted where nothing better is known.
fn stubs() -> String {
    let one = |source: u8, name: &str, quality_label: &str| {
        format!(
            "INSERT INTO tracks (id, source, title, artist, album, ms, quality, good, art, isrc, added, k_title, k_artist, k_album)
             SELECT new.song ->> '{name}', {source}, ifnull(new.song ->> 'title', ''), ifnull(new.song ->> 'artist', ''), ifnull(new.song ->> 'album', ''),
                ifnull(new.song ->> 'duration_ms', 0), '{quality_label}', {}, new.song ->> 'art', new.song ->> 'isrc', unixepoch(),
                lower(ifnull(new.song ->> 'title', '')), lower(ifnull(new.song ->> 'artist', '')), lower(ifnull(new.song ->> 'album', ''))
             WHERE new.song ->> '{name}' IS NOT NULL AND NOT EXISTS (SELECT 1 FROM tracks WHERE id = new.song ->> '{name}');",
            quality(quality_label)
        )
    };
    one(1, "spotify", "OGG 320") + &one(2, "soundcloud", "AAC 160")
}

fn steps() -> Vec<String> {
    let triggers = [
        named("tracks", "track", "$title", "$artist || ' ' || $album", "$source = 0", "title, artist, album"),
        named("albums", "album", "$title", "$artist", "$saved = 1", "title, artist, saved"),
        named("artists", "artist", "$name", "''", "$saved = 1", "name, saved"),
        named("lists", "playlist", "$name", "$owner", "$saved = 1", "name, owner, saved"),
        named("shows", "show", "$title", "$publisher", "$saved = 1", "title, publisher, saved"),
    ];
    let words = Index { name: "words", table: "names", id: "n", columns: &["title", "by"], scopes: &["kind"], inside: false };
    vec![TABLES.replace("STUBS", &stubs()), triggers.concat(), words.sql()]
}

/// A song's columns, in the order [`track`] and the apps read them. `t` is `tracks`.
/// Always the first columns of a query.
pub const SONG: &str = "t.id AS id, t.source AS source, t.title AS title, t.artist AS artist, t.artist_id AS artist_id, t.artists AS artists,
    t.album AS album, t.album_id AS album_id, t.art AS art, t.ms AS ms, t.track_no AS track_no, t.disc_no AS disc_no, t.quality AS quality,
    t.kept > '' AS downloaded, t.source = 0 AND t.path IS NULL AS remote";

pub fn track(r: &Row<'_>) -> rusqlite::Result<Track> {
    let (artist, artist_id): (String, Option<String>) = (r.get(3)?, r.get(4)?);
    let artists = r
        .get::<_, Option<String>>(5)?
        .and_then(|s| serde_json::from_str(&s).ok())
        .unwrap_or_else(|| artist_id.iter().map(|id| ArtistCredit { id: id.clone(), name: artist.clone() }).collect());
    Ok(Track {
        id: r.get(0)?,
        source: Source::numbered(r.get(1)?),
        title: r.get(2)?,
        artist,
        artist_id,
        artists,
        album: r.get(6)?,
        album_id: r.get(7)?,
        art: r.get(8)?,
        duration_ms: r.get(9)?,
        track_number: r.get(10)?,
        disc_number: r.get(11)?,
        quality: r.get(12)?,
        downloaded: r.get::<_, Option<bool>>(13)?.unwrap_or(false),
        remote: r.get(14)?,
    })
}

/// A row of a list of covers, its first columns: id, kind, source, title, subtitle, art, downloaded.
pub fn item(r: &Row<'_>) -> rusqlite::Result<Item> {
    Ok(Item {
        id: r.get(0)?,
        kind: ItemKind::parse(r.get_ref(1)?.as_str()?),
        source: Source::numbered(r.get(2)?),
        title: r.get(3)?,
        subtitle: r.get(4)?,
        art: r.get(5)?,
        downloaded: r.get::<_, Option<bool>>(6)?.unwrap_or(false),
    })
}

/// For sorting: case, accents and width aside.
pub fn sorting(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for w in s.trim().to_lowercase().split_whitespace() {
        if !out.is_empty() {
            out.push(' ');
        }
        out.push_str(&crate::matching::fold(w));
    }
    out
}

/// One of your files, as its tags say.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct FileSong {
    pub path: Option<String>,
    pub rel: String,
    pub title: String,
    pub artist: String,
    pub album_artist: String,
    pub album: String,
    pub track_no: u32,
    pub disc_no: u32,
    pub year: Option<u32>,
    pub duration_ms: u32,
    pub quality: String,
    pub gain: Option<f32>,
    pub peak: Option<f32>,
    pub art: Option<String>,
    pub size: i64,
    pub mtime: i64,
    pub hash: Option<String>,
}

/// Where a song's sound may be.
#[derive(Clone, Debug, Default)]
pub struct Place {
    pub path: Option<String>,
    pub hash: Option<String>,
    pub rel: Option<String>,
    pub size: u64,
    pub kept: Option<String>,
    pub gain: Option<f32>,
    pub peak: Option<f32>,
}

/// The ID a file on another device goes by.
pub fn remote_id(hash: &str) -> String {
    format!("local:track:{}", &hash[..16.min(hash.len())])
}

/// A short ID made of text, for your files' albums and artists.
pub fn hash_id(parts: &[&str]) -> String {
    let mut h = blake3::Hasher::new();
    for p in parts {
        h.update(p.to_lowercase().trim().as_bytes());
        h.update(&[0]);
    }
    h.finalize().to_hex()[..16].to_string()
}

pub fn local_album(artist: &str, album: &str) -> String {
    format!("local:album:{}", hash_id(&[&scan::artist_key(artist), album]))
}

pub fn local_artist(name: &str) -> String {
    format!("local:artist:{}", hash_id(&[&scan::artist_key(name)]))
}

pub struct Library {
    pub sync: Sync,
    pub store: Store,
    /// Covers, and files on their way to the account, by their SHA-256.
    pub files: PathBuf,
}

impl Library {
    pub fn open(path: PathBuf, files: PathBuf) -> Arc<Library> {
        let steps = steps();
        let schema = Schema::new(collections()).local(&steps.iter().map(String::as_str).collect::<Vec<_>>()).files(&files);
        let sync = Sync::open(Options::new(path, aza_store::Schema::keep(&[])), schema);
        Arc::new(Library { store: sync.store().clone(), sync, files })
    }

    /// Reads, and waits for it. What fails is logged and answered as nothing.
    pub fn read<T: Default + Send + 'static>(&self, f: impl FnOnce(&Db<'_>) -> aza_store::Result<T> + Send + 'static) -> T {
        self.store.read(f).wait().unwrap_or_else(|e| {
            aza_rt::warn!("a read of the library failed", why = aza_rt::kind(&e));
            T::default()
        })
    }

    /// Writes this device's own tables, and waits for it.
    pub fn write<T: Default + Send + 'static>(&self, f: impl FnOnce(&Tx<'_>) -> aza_store::Result<T> + Send + 'static) -> T {
        self.store.write(f).wait().unwrap_or_else(|e| {
            aza_rt::warn!("a write to the library failed", why = aza_rt::kind(&e));
            T::default()
        })
    }

    /// Writes what your devices share, and waits for it to be here.
    pub fn share<T: Default + Send + 'static>(&self, f: impl FnOnce(&SyncTx<'_>) -> aza_sync::Result<T> + Send + 'static) -> T {
        self.sync.write(f).wait().unwrap_or_else(|e| {
            aza_rt::warn!("a shared write failed", why = aza_rt::kind(&e));
            T::default()
        })
    }

    // ---- small things by name -----------------------------------------------------------------

    pub fn get(&self, key: &str) -> Option<String> {
        let key = key.to_owned();
        self.read(move |db| db.one("SELECT value FROM kv WHERE key = ?1", [key], |r| r.get(0)))
    }

    pub fn set(&self, key: &str, value: &str) {
        let (key, value) = (key.to_owned(), value.to_owned());
        self.write(move |tx| set(tx, &key, &value));
    }

    /// Written with whatever is next, a second from now at the latest.
    pub fn set_soon(&self, key: &str, value: String) {
        let key = key.to_owned();
        self.store.write_lazy(move |tx| set(tx, &key, &value));
    }

    // ---- songs --------------------------------------------------------------------------------

    pub fn track(&self, id: &str) -> Option<Track> {
        let id = id.to_owned();
        self.read(move |db| db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.id = ?1"), [id], track))
    }

    /// Songs by ID, in that order; those not known are left out.
    pub fn tracks(&self, ids: Vec<String>) -> Vec<Track> {
        self.read(move |db| {
            let sql = format!("SELECT {SONG} FROM tracks t WHERE t.id = ?1");
            let mut out = Vec::with_capacity(ids.len());
            for id in &ids {
                out.extend(db.one(&sql, [id], track)?);
            }
            Ok(out)
        })
    }

    pub fn tracks_titled(&self, title: &str, limit: u32) -> Vec<Track> {
        let title = sorting(title);
        self.read(move |db| {
            db.query(
                &format!("SELECT {SONG} FROM tracks t WHERE t.source IN (0, 1, 2) AND t.k_title = ?1 LIMIT ?2"),
                params![title, limit],
                track,
            )
        })
    }

    pub fn place(&self, id: &str) -> Option<Place> {
        let id = id.to_owned();
        self.read(move |db| {
            db.one("SELECT path, hash, rel, size, kept, gain, peak FROM tracks WHERE id = ?1", [id], |r| {
                Ok(Place {
                    path: r.get(0)?,
                    hash: r.get(1)?,
                    rel: r.get(2)?,
                    size: r.get::<_, Option<i64>>(3)?.unwrap_or(0).max(0) as u64,
                    kept: r.get(4)?,
                    gain: r.get(5)?,
                    peak: r.get(6)?,
                })
            })
        })
    }

    pub fn hash_of(&self, id: &str) -> Option<String> {
        let id = id.to_owned();
        self.read(move |db| Ok(db.one("SELECT hash FROM tracks WHERE id = ?1", [id], |r| r.get(0))?.flatten()))
    }

    /// The song this file is: this device's own copy first.
    pub fn track_for_hash(&self, hash: &str) -> Option<Track> {
        let hash = hash.to_owned();
        self.read(move |db| db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.hash = ?1 ORDER BY t.path IS NULL LIMIT 1"), [hash], track))
    }

    pub fn isrc(&self, id: &str) -> Option<String> {
        let id = id.to_owned();
        self.read(move |db| Ok(db.one("SELECT isrc FROM tracks WHERE id = ?1", [id], |r| r.get(0))?.flatten()))
    }

    pub fn spotify_with_isrc(&self, isrc: &str) -> Option<Track> {
        let isrc = isrc.to_owned();
        self.read(move |db| db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.isrc = ?1 AND t.source = 1 LIMIT 1"), [isrc], track))
    }

    /// `spotify:local:<artist>:<album>:<title>:<seconds>`, a file in a Spotify playlist: yours.
    pub fn file_like(&self, artist: &str, album: &str, title: &str) -> Option<String> {
        let (artist, album, title) = (sorting(artist), sorting(album), sorting(title));
        self.read(move |db| {
            db.one(
                "SELECT id FROM tracks WHERE source = 0 AND k_title = ?1 AND (k_artist = ?2 OR ?2 = '') AND (k_album = ?3 OR ?3 = '') LIMIT 1",
                [title, artist, album],
                |r| r.get(0),
            )
        })
    }

    /// Songs as a service describes them.
    pub fn streamed(&self, rows: &[Streamed]) {
        if rows.is_empty() {
            return;
        }
        let rows = rows.to_vec();
        self.write(move |tx| rows.iter().try_for_each(|t| put_streamed(tx, t)));
    }

    // ---- your files ---------------------------------------------------------------------------

    /// What the last scan saw: size and date by path.
    pub fn seen(&self) -> HashMap<String, (i64, i64)> {
        self.read(|db| {
            let row = |r: &Row<'_>| Ok((r.get(0)?, (r.get::<_, Option<i64>>(1)?.unwrap_or(-1), r.get::<_, Option<i64>>(2)?.unwrap_or(-1))));
            Ok(db.query("SELECT path, mtime, size FROM tracks WHERE path IS NOT NULL", (), row)?.into_iter().collect())
        })
    }

    /// Files found in the music folders. One that changed gets a new hash.
    pub fn found(&self, files: Vec<FileSong>) -> Moves {
        self.write(move |tx| {
            let mut left = Left::default();
            for f in &files {
                let known = tx.one("SELECT n, id, mtime, size FROM tracks WHERE path = ?1", [&f.path], |r| {
                    Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?, r.get::<_, Option<i64>>(2)?, r.get::<_, Option<i64>>(3)?))
                })?;
                let id = match &known {
                    Some((.., id, m, z)) => {
                        if (*m, *z) != (Some(f.mtime), Some(f.size)) {
                            tx.run("UPDATE tracks SET hash = NULL WHERE id = ?1", [id])?;
                        }
                        id.clone()
                    }
                    None => {
                        let n: Option<i64> = tx.one("SELECT max(n) FROM tracks", (), |r| r.get(0))?.flatten();
                        format!("local:track:{}", n.unwrap_or(0) + 1)
                    }
                };
                put_file(tx, &id, f, &mut left)?;
            }
            left.tidy(tx)
        })
    }

    /// Files that aren't in the music folders any more. Answers their hashes.
    pub fn lost(&self, paths: Vec<String>) -> Vec<String> {
        self.write(move |tx| {
            let mut left = Left::default();
            let mut hashes = vec![];
            for p in &paths {
                left.note(tx, "path = ?1", p)?;
                hashes.extend(tx.one("SELECT hash FROM tracks WHERE path = ?1", [p], |r| r.get::<_, Option<String>>(0))?.flatten());
                tx.run("DELETE FROM tracks WHERE path = ?1", [p])?;
            }
            // Another of your devices may have the song still.
            for h in &hashes {
                tx.run("INSERT OR IGNORE INTO arrived SELECT id FROM songs WHERE id = ?1", [h])?;
            }
            left.tidy(tx)?;
            Ok(hashes)
        })
    }

    /// Files here without a hash yet: ID and path.
    pub fn unhashed(&self) -> Vec<(String, String)> {
        self.read(|db| db.query("SELECT id, path FROM tracks WHERE path IS NOT NULL AND hash IS NULL", (), |r| Ok((r.get(0)?, r.get(1)?))))
    }

    /// A file's hash. The same song from another device goes: this device's own copy stands for it.
    pub fn hashed(&self, id: &str, hash: &str) {
        let (id, hash) = (id.to_owned(), hash.to_owned());
        self.write(move |tx| {
            tx.run("UPDATE tracks SET hash = ?2 WHERE id = ?1 AND hash IS NOT ?2", [&id, &hash])?;
            tx.run("DELETE FROM tracks WHERE hash = ?1 AND path IS NULL AND id <> ?2", [&hash, &id])
        });
    }

    /// Takes up to 1,024 songs that changed on other devices into the library. True when there
    /// are more. Deleted ones' downloads are answered, to be removed.
    pub fn take_arrived(&self) -> (bool, Vec<String>, Moves) {
        self.write(|tx| {
            let some = tx.query("SELECT hash FROM arrived LIMIT 1024", (), |r| r.get::<_, String>(0))?;
            let (mut left, mut gone) = (Left::default(), vec![]);
            for hash in &some {
                tx.run("DELETE FROM arrived WHERE hash = ?1", [hash])?;
                if tx.one("SELECT 1 FROM tracks WHERE hash = ?1 AND path IS NOT NULL", [hash], |_| Ok(()))?.is_some() {
                    continue;
                }
                match tx.one("SELECT * FROM songs WHERE id = ?1", [hash], shared_song)? {
                    Some(f) => {
                        put_file(tx, &remote_id(hash), &f, &mut left)?;
                    }
                    None => {
                        left.note(tx, "hash = ?1", hash)?;
                        gone.extend(tx.one("SELECT kept FROM tracks WHERE hash = ?1", [hash], |r| r.get::<_, Option<String>>(0))?.flatten());
                        tx.run("DELETE FROM tracks WHERE hash = ?1", [hash])?;
                    }
                }
            }
            Ok((some.len() == 1024, gone, left.tidy(tx)?))
        })
    }

    /// Says a song is downloaded under this name, or isn't any more.
    pub fn keep(&self, id: &str, name: Option<&str>) {
        let (id, name) = (id.to_owned(), name.map(str::to_owned));
        self.write(move |tx| tx.run("UPDATE tracks SET kept = ?2 WHERE id = ?1", params![id, name]));
    }

    pub fn set_loudness(&self, id: &str, gain: f32, peak: f32) {
        let id = id.to_owned();
        self.write(move |tx| tx.run("UPDATE tracks SET gain = ?2, peak = ?3 WHERE id = ?1", params![id, gain, peak]));
    }

    // ---- albums, artists, playlists, podcasts of the services ---------------------------------

    pub fn put_album(&self, item: &Item, artist_id: Option<&str>, year: Option<u32>, saved: Option<bool>) {
        let (i, artist_id) = (item.clone(), artist_id.map(str::to_owned));
        self.write(move |tx| put_album(tx, &i, artist_id.as_deref(), year, saved));
    }

    /// Exactly these are saved, the first saved last.
    pub fn save_albums(&self, albums: Vec<(Item, Option<String>, Option<u32>)>) {
        self.write(move |tx| {
            let now = now();
            for (i, (item, artist, year)) in albums.iter().enumerate() {
                put_album(tx, item, artist.as_deref(), *year, Some(true))?;
                tx.run("UPDATE albums SET added = ?2 WHERE id = ?1 AND added > ?2", params![item.id, now - i as i64])?;
            }
            let ids: Vec<&str> = albums.iter().map(|a| a.0.id.as_str()).collect();
            unsave(tx, "albums", &ids)
        });
    }

    pub fn put_artist(&self, item: &Item, saved: Option<bool>) {
        let i = item.clone();
        self.write(move |tx| put_artist(tx, &i, saved));
    }

    pub fn save_artists(&self, artists: Vec<Item>) {
        self.write(move |tx| {
            artists.iter().try_for_each(|a| put_artist(tx, a, Some(true)))?;
            unsave(tx, "artists", &artists.iter().map(|a| a.id.as_str()).collect::<Vec<_>>())
        });
    }

    pub fn put_show(&self, item: &Item, description: Option<&str>, saved: Option<bool>) {
        let (i, d) = (item.clone(), description.map(str::to_owned));
        self.write(move |tx| put_show(tx, &i, d.as_deref(), saved));
    }

    pub fn save_shows(&self, shows: Vec<(Item, Option<String>)>) {
        self.write(move |tx| {
            for (n, (i, d)) in shows.iter().enumerate() {
                put_show(tx, i, d.as_deref(), Some(true))?;
                tx.run("UPDATE shows SET position = ?2 WHERE id = ?1 AND position <> ?2", params![i.id, n as i64])?;
            }
            unsave(tx, "shows", &shows.iter().map(|s| s.0.id.as_str()).collect::<Vec<_>>())
        });
    }

    /// Whether a service's album, artist or podcast is in your library.
    pub fn set_saved(&self, id: &str, saved: bool) {
        let table = match id.split(':').nth(1) {
            Some("album") => "albums",
            Some("artist") => "artists",
            Some("show") => "shows",
            _ => return,
        };
        let id = id.to_owned();
        self.write(move |tx| tx.run(&format!("UPDATE {table} SET saved = ?2 WHERE id = ?1"), params![id, saved]));
    }

    /// One service's playlists (their IDs start with `prefix`): exactly these, in this order.
    pub fn save_lists(&self, prefix: &str, lists: Vec<ServiceList>) {
        let prefix = prefix.to_owned();
        self.write(move |tx| {
            for (i, l) in lists.iter().enumerate() {
                put_list(tx, l, true, i as i64)?;
            }
            let ids: HashSet<&str> = lists.iter().map(|l| l.item.id.as_str()).collect();
            for id in tx.query("SELECT id FROM lists WHERE substr(id, 1, length(?1)) = ?1 AND saved = 1", [&prefix], |r| r.get::<_, String>(0))? {
                if !ids.contains(id.as_str()) {
                    tx.run("DELETE FROM lists WHERE id = ?1", [&id])?;
                    tx.run("DELETE FROM list_songs WHERE list = ?1", [&id])?;
                }
            }
            Ok(())
        });
    }

    /// A playlist's songs, in order, and which version of it they are.
    pub fn set_list_songs(&self, list: ServiceList, songs: Vec<String>) {
        self.write(move |tx| {
            if tx.one("SELECT 1 FROM lists WHERE id = ?1", [&list.item.id], |_| Ok(()))?.is_none() {
                put_list(tx, &list, false, 0)?;
            }
            let id = &list.item.id;
            let old = tx.query("SELECT track FROM list_songs WHERE list = ?1 ORDER BY position", [id], |r| r.get::<_, String>(0))?;
            if old != songs {
                tx.run("DELETE FROM list_songs WHERE list = ?1", [id])?;
                for (i, s) in songs.iter().enumerate() {
                    tx.run("INSERT INTO list_songs VALUES (?1, ?2, ?3)", params![id, i as i64, s])?;
                }
            }
            tx.run("UPDATE lists SET songs_snapshot = ?2, snapshot = coalesce(?2, snapshot) WHERE id = ?1", params![id, list.snapshot])
        });
    }

    /// The songs here are of the version there.
    pub fn list_is_fresh(&self, id: &str) -> bool {
        let id = id.to_owned();
        self.read(move |db| Ok(db.one("SELECT snapshot = songs_snapshot FROM lists WHERE id = ?1", [id], |r| r.get::<_, Option<bool>>(0))?.flatten() == Some(true)))
    }

    /// An album whose every song is here, by its label.
    pub fn whole(&self, id: &str, label: &str) {
        let (id, label) = (id.to_owned(), label.to_owned());
        self.write(move |tx| tx.run("UPDATE albums SET whole = ?2 WHERE id = ?1", [id, label]));
    }

    pub fn page(&self, id: &str) -> Option<(String, i64)> {
        let id = id.to_owned();
        self.read(move |db| db.one("SELECT json, at FROM pages WHERE id = ?1", [id], |r| Ok((r.get(0)?, r.get(1)?))))
    }

    pub fn set_page(&self, id: &str, json: String) {
        let id = id.to_owned();
        self.write(move |tx| {
            tx.run("INSERT INTO pages VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET json = excluded.json, at = excluded.at", params![id, json, now()])
        });
    }

    /// Any one thing, as a tile shows it.
    pub fn item(&self, id: &str) -> Option<Item> {
        let id = id.to_owned();
        self.read(move |db| item_by_id(db, &id))
    }

    /// Your files' artists without a photo of their own.
    pub fn without_photo(&self, limit: u32) -> Vec<(String, String)> {
        self.read(move |db| db.query("SELECT id, name FROM artists WHERE source = 0 AND photo = 0 LIMIT ?1", [limit], |r| Ok((r.get(0)?, r.get(1)?))))
    }

    pub fn set_photos(&self, found: Vec<(String, Option<String>)>) {
        self.write(move |tx| {
            for (id, art) in &found {
                tx.run("UPDATE artists SET photo = 1, art = coalesce(?2, art) WHERE id = ?1", params![id, art])?;
            }
            Ok(())
        });
    }

    // ---- what you did here --------------------------------------------------------------------

    pub fn add_recent(&self, item: &Item) {
        // Two in one second keep their order.
        self.note("recents", item, now_ms(), 64);
    }

    /// Picked from search results.
    pub fn add_picked(&self, item: &Item) {
        self.note("picked", item, now_ms(), 32);
    }

    fn note(&self, table: &'static str, item: &Item, at: i64, most: u32) {
        let (id, json) = (item.id.clone(), serde_json::to_string(item).unwrap_or_default());
        self.write(move |tx| {
            tx.run(&format!("INSERT INTO {table} VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET item = excluded.item, at = excluded.at"), params![id, json, at])?;
            tx.run(&format!("DELETE FROM {table} WHERE id NOT IN (SELECT id FROM {table} ORDER BY at DESC LIMIT ?1)"), [most])
        });
    }

    pub fn picked(&self) -> Vec<Item> {
        self.read(|db| json_items(db, "SELECT item FROM picked ORDER BY at DESC LIMIT 32"))
    }

    pub fn forget_picked(&self, id: Option<String>) {
        self.write(move |tx| tx.run("DELETE FROM picked WHERE ?1 IS NULL OR id = ?1", [id]));
    }

    /// Where an episode was left, and whether it was heard to the end.
    pub fn episode(&self, id: &str) -> Option<(u32, bool)> {
        let id = id.to_owned();
        self.read(move |db| db.one("SELECT ms, played FROM episodes WHERE id = ?1", [id], |r| Ok((r.get(0)?, r.get(1)?))))
    }

    pub fn set_episode(&self, id: &str, ms: u32, played: bool) {
        let id = id.to_owned();
        self.write(move |tx| {
            tx.run("INSERT INTO episodes VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET ms = excluded.ms, played = excluded.played", params![id, ms, played])
        });
    }

    pub fn queue_scrobble(&self, t: &Track, began: i64) {
        let (artist, title, album, s) = (t.artist.clone(), t.title.clone(), t.album.clone(), t.duration_ms / 1000);
        self.write(move |tx| tx.run("INSERT INTO scrobbles (artist, track, album, at, seconds) VALUES (?1, ?2, ?3, ?4, ?5)", params![artist, title, album, began, s]));
    }

    pub fn scrobbles(&self) -> Vec<Scrobble> {
        self.read(|db| {
            db.query("SELECT n, artist, track, album, at, seconds FROM scrobbles ORDER BY at LIMIT 50", (), |r| {
                Ok(Scrobble { n: r.get(0)?, artist: r.get(1)?, track: r.get(2)?, album: r.get(3)?, at: r.get(4)?, seconds: r.get(5)? })
            })
        })
    }

    pub fn scrobbled(&self, all: Vec<i64>) {
        self.write(move |tx| all.iter().try_for_each(|n| tx.run("DELETE FROM scrobbles WHERE n = ?1", [n]).map(drop)));
    }

    /// Whether something was looked for and not found since `after`; and noting that it wasn't.
    pub fn missed(&self, what: &str, after: i64) -> bool {
        let what = what.to_owned();
        self.read(move |db| Ok(db.one("SELECT 1 FROM misses WHERE id = ?1 AND at > ?2", params![what, after], |_| Ok(true))?.unwrap_or(false)))
    }

    pub fn miss(&self, what: &str) {
        let what = what.to_owned();
        self.write(move |tx| tx.run("INSERT INTO misses VALUES (?1, ?2) ON CONFLICT (id) DO UPDATE SET at = excluded.at", params![what, now()]));
    }

    // ---- search -------------------------------------------------------------------------------

    /// What's in the library with these words, the best first.
    pub fn search(&self, typed: &str, filter: SearchFilter, limit: u32) -> Vec<Item> {
        let mut search = Search::new(typed);
        let kind = match filter {
            SearchFilter::All => None,
            SearchFilter::Songs => Some(ItemKind::Track),
            SearchFilter::Albums => Some(ItemKind::Album),
            SearchFilter::Artists => Some(ItemKind::Artist),
            SearchFilter::Playlists => Some(ItemKind::Playlist),
            SearchFilter::Podcasts => Some(ItemKind::Show),
        };
        if let Some(k) = kind {
            search = search.within("kind", k.as_str());
        }
        let Some(words) = search.query() else { return vec![] };
        self.read(move |db| {
            // The kind isn't a word: only the title, five times over, and who it's by count.
            let sql = "SELECT id FROM names JOIN words ON words.rowid = names.n WHERE words MATCH ?1 ORDER BY bm25(words, 0, 10, 2) LIMIT ?2";
            let ids = db.query(sql, params![words, limit], |r| r.get::<_, String>(0))?;
            let mut out = Vec::with_capacity(ids.len());
            for id in &ids {
                if let Some(mut i) = item_by_id(db, id)? {
                    let label = match i.kind {
                        ItemKind::Track => "Song · ",
                        ItemKind::Album => "Album · ",
                        ItemKind::Playlist => "Playlist · ",
                        ItemKind::Show => "Podcast · ",
                        ItemKind::Artist => "",
                    };
                    i.subtitle.insert_str(0, label);
                    out.push(i);
                }
            }
            Ok(out)
        })
    }
}

/// A playlist on Spotify or SoundCloud.
#[derive(Clone, Debug)]
pub struct ServiceList {
    pub item: Item,
    pub description: Option<String>,
    pub snapshot: Option<String>,
    pub made_for_you: bool,
}

pub struct Scrobble {
    pub n: i64,
    pub artist: String,
    pub track: String,
    pub album: String,
    pub at: i64,
    pub seconds: i64,
}

pub fn set(tx: &Tx<'_>, key: &str, value: &str) -> aza_store::Result<()> {
    tx.run("INSERT INTO kv VALUES (?1, ?2) ON CONFLICT (key) DO UPDATE SET value = excluded.value WHERE value <> excluded.value", [key, value])?;
    Ok(())
}

pub fn json_items(db: &Db<'_>, sql: &str) -> aza_store::Result<Vec<Item>> {
    Ok(db.query(sql, (), |r| r.get::<_, String>(0))?.iter().filter_map(|j| serde_json::from_str(j).ok()).collect())
}

/// Whether every song of an album that can be downloaded is.
const ALBUM_KEPT: &str = "EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = a.id AND t.path IS NULL)
    AND NOT EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = a.id AND t.path IS NULL AND ifnull(t.kept, '') = '')";

/// The columns of a list of covers, for each table.
pub fn covers(table: &str) -> String {
    match table {
        "albums" => format!("a.id AS id, 'album' AS kind, a.source AS source, a.title AS title, a.artist AS subtitle, a.art AS art, {ALBUM_KEPT} AS downloaded"),
        "artists" => "a.id AS id, 'artist' AS kind, a.source AS source, a.name AS title, 'Artist' AS subtitle, a.art AS art, 0 AS downloaded".into(),
        "lists" => "a.id AS id, 'playlist' AS kind, CASE WHEN a.id LIKE 'soundcloud:%' THEN 2 ELSE 1 END AS source, a.name AS title, a.owner AS subtitle,
            a.art AS art, 0 AS downloaded"
            .into(),
        "shows" => "a.id AS id, 'show' AS kind, 1 AS source, a.title AS title, a.publisher AS subtitle, a.art AS art, 0 AS downloaded".into(),
        // Yours: how many songs, and the first cover among them.
        _ => "'stream:playlist:' || a.id AS id, 'playlist' AS kind, 0 AS source, a.name AS title,
            (SELECT count(*) || CASE count(*) WHEN 1 THEN ' song' ELSE ' songs' END FROM entries e WHERE e.id > a.id || '/' AND e.id < a.id || '0') AS subtitle,
            (SELECT coalesce((SELECT t.art FROM tracks t WHERE t.hash = e.song ->> 'hash' LIMIT 1), e.song ->> 'art') AS art
                FROM entries e WHERE e.id > a.id || '/' AND e.id < a.id || '0' AND art IS NOT NULL ORDER BY e.position, e.id LIMIT 1) AS art,
            0 AS downloaded"
            .into(),
    }
}

pub fn item_by_id(db: &Db<'_>, id: &str) -> aza_store::Result<Option<Item>> {
    if let Some(bare) = id.strip_prefix("stream:playlist:") {
        return db.one(&format!("SELECT {} FROM playlists a WHERE a.id = ?1", covers("playlists")), [bare], item);
    }
    let table = match id.split(':').nth(1) {
        Some("album") => "albums",
        Some("artist") => "artists",
        Some("playlist") => "lists",
        Some("show") => "shows",
        _ => return Ok(db.one(&format!("SELECT {SONG} FROM tracks t WHERE t.id = ?1"), [id], track)?.map(|t| t.as_item())),
    };
    db.one(&format!("SELECT {} FROM {table} a WHERE a.id = ?1", covers(table)), [id], item)
}

pub fn put_streamed(tx: &Tx<'_>, t: &Streamed) -> aza_store::Result<()> {
    let source = Source::of(&t.id);
    let quality_label = if source == Source::SoundCloud { "AAC 160" } else { "OGG 320" };
    let artists = (t.artists.len() > 1).then(|| serde_json::to_string(&t.artists).unwrap_or_default());
    tx.run(
        "INSERT INTO tracks (id, source, title, artist, artist_id, artists, album, album_id, track_no, disc_no, ms, quality, good, art, isrc, added, k_title, k_artist, k_album)
         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19)
         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = coalesce(excluded.artist_id, artist_id),
            artists = coalesce(excluded.artists, artists), ms = excluded.ms, art = coalesce(excluded.art, art), isrc = coalesce(excluded.isrc, isrc),
            album = coalesce(nullif(excluded.album, ''), album), k_album = coalesce(nullif(excluded.k_album, ''), k_album),
            album_id = coalesce(excluded.album_id, album_id), track_no = coalesce(nullif(excluded.track_no, 0), track_no),
            disc_no = coalesce(nullif(excluded.disc_no, 0), disc_no), k_title = excluded.k_title, k_artist = excluded.k_artist
         WHERE (title, artist, ms) IS NOT (excluded.title, excluded.artist, excluded.ms) OR (excluded.artist_id IS NOT NULL AND artist_id IS NOT excluded.artist_id)
            OR (excluded.art IS NOT NULL AND art IS NOT excluded.art) OR (excluded.isrc IS NOT NULL AND isrc IS NOT excluded.isrc)
            OR (excluded.artists IS NOT NULL AND artists IS NOT excluded.artists) OR (excluded.album <> '' AND album <> excluded.album)
            OR (excluded.album_id IS NOT NULL AND album_id IS NOT excluded.album_id) OR (excluded.track_no > 0 AND track_no <> excluded.track_no)",
        params![
            t.id, source.number(), t.title, t.artist, t.artist_id, artists, t.album, t.album_id, t.track_no, t.disc_no, t.duration_ms,
            quality_label, quality(quality_label), t.art, t.isrc, now(), sorting(&t.title), sorting(&t.artist), sorting(&t.album)
        ],
    )?;
    Ok(())
}

/// A row of `songs`, as another device wrote it.
fn shared_song(r: &Row<'_>) -> rusqlite::Result<FileSong> {
    let text = |c: &str| Ok::<_, rusqlite::Error>(r.get::<_, Option<String>>(c)?.unwrap_or_default());
    let int = |c: &str| Ok::<_, rusqlite::Error>(r.get::<_, Option<i64>>(c)?.unwrap_or(0));
    Ok(FileSong {
        path: None,
        rel: text("path")?,
        title: text("title")?,
        artist: text("artist")?,
        album_artist: text("albumArtist")?,
        album: text("album")?,
        track_no: int("track")? as u32,
        disc_no: int("disc")? as u32,
        year: r.get("year")?,
        duration_ms: int("durationMs")? as u32,
        quality: text("quality")?,
        gain: r.get("gain")?,
        peak: r.get("peak")?,
        art: r.get("art")?,
        size: int("size")?,
        mtime: 0,
        hash: r.get("id")?,
    })
}

/// Writes one of your files, and the album and artists it belongs to. Grouped by the main artist,
/// so features and collaborations don't split albums.
pub fn put_file(tx: &Tx<'_>, id: &str, f: &FileSong, left: &mut Left) -> aza_store::Result<()> {
    let owner = (!f.album_artist.is_empty()).then(|| scan::primary_artist(&f.album_artist));
    let primary = scan::credited_artist(&f.artist, owner.as_deref());
    let album_artist = owner.unwrap_or_else(|| primary.clone());
    let (album_id, artist_id, by_id) = (local_album(&album_artist, &f.album), local_artist(&primary), local_artist(&album_artist));
    if let Some((album, artist)) = left.note(tx, "id = ?1", id)? {
        left.moved.extend(album.filter(|a| *a != album_id).map(|a| (a, album_id.clone())));
        left.moved.extend(artist.filter(|a| *a != artist_id).map(|a| (a, artist_id.clone())));
    }
    tx.run(
        "INSERT INTO tracks (id, source, title, artist, artist_id, album, album_id, track_no, disc_no, year, ms, quality, good, art, gain, peak, added,
            hash, path, rel, size, mtime, k_title, k_artist, k_album)
         VALUES (?1, 0, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24)
         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = excluded.artist_id, album = excluded.album,
            album_id = excluded.album_id, track_no = excluded.track_no, disc_no = excluded.disc_no, year = excluded.year, ms = excluded.ms,
            quality = excluded.quality, good = excluded.good, art = coalesce(excluded.art, art), gain = excluded.gain, peak = excluded.peak,
            hash = coalesce(excluded.hash, hash), rel = excluded.rel, size = excluded.size, mtime = excluded.mtime,
            k_title = excluded.k_title, k_artist = excluded.k_artist, k_album = excluded.k_album",
        params![
            id, f.title, f.artist, artist_id, f.album, album_id, f.track_no, f.disc_no, f.year, f.duration_ms, f.quality, quality(&f.quality),
            f.art, f.gain, f.peak, now(), f.hash, f.path, f.rel, f.size, f.mtime, sorting(&f.title), sorting(&f.artist), sorting(&f.album)
        ],
    )?;
    tx.run(
        "INSERT INTO albums (id, source, title, artist, artist_id, year, art, added, saved, k_title) VALUES (?1, 0, ?2, ?3, ?4, ?5, ?6, ?7, 1, ?8)
         ON CONFLICT (id) DO UPDATE SET year = coalesce(excluded.year, year), art = coalesce(art, excluded.art)
         WHERE (year IS NOT excluded.year AND excluded.year IS NOT NULL) OR (art IS NULL AND excluded.art IS NOT NULL)",
        params![album_id, f.album, album_artist, by_id, f.year, f.art, now(), sorting(&f.album)],
    )?;
    for (id, name) in [(&artist_id, &primary), (&by_id, &album_artist)] {
        tx.run(
            "INSERT INTO artists (id, source, name, art, saved, k_name) VALUES (?1, 0, ?2, ?3, 1, ?4)
             ON CONFLICT (id) DO UPDATE SET art = excluded.art WHERE art IS NULL AND excluded.art IS NOT NULL",
            params![id, name, f.art, sorting(name)],
        )?;
    }
    Ok(())
}

/// Albums and artists that songs left, to look at once the songs are where they're going.
#[derive(Default)]
pub struct Left {
    albums: HashSet<String>,
    artists: HashSet<String>,
    /// Where a song of each went.
    moved: HashMap<String, String>,
}

impl Left {
    fn note(&mut self, tx: &Tx<'_>, which: &str, value: &str) -> aza_store::Result<Option<Groups>> {
        let was = tx.one(&format!("SELECT album_id, artist_id FROM tracks WHERE {which}"), [value], |r| Ok((r.get(0)?, r.get(1)?)))?;
        if let Some((album, artist)) = &was {
            let _: (&Option<String>, &Option<String>) = (album, artist);
            self.albums.extend(album.clone());
            self.artists.extend(artist.clone());
        }
        Ok(was)
    }

    /// Removes those with nothing left. What was played of a regrouped one follows it, and the
    /// moves are answered for the pins, which every device shares.
    pub fn tidy(mut self, tx: &Tx<'_>) -> aza_store::Result<Moves> {
        let mut gone = vec![];
        for id in &self.albums {
            let empty = "SELECT artist_id FROM albums a WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = a.id)";
            if let Some(by) = tx.one(empty, [id], |r| r.get::<_, Option<String>>(0))? {
                self.artists.extend(by);
                tx.run("DELETE FROM albums WHERE id = ?1", [id])?;
                gone.push(id);
            }
        }
        for id in &self.artists {
            let empty = "DELETE FROM artists WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM tracks WHERE artist_id = ?1)
                AND NOT EXISTS (SELECT 1 FROM albums WHERE artist_id = ?1)";
            if tx.run(empty, [id])? > 0 {
                gone.push(id);
            }
        }
        let moves: Moves = gone.into_iter().filter_map(|id| Some((id.clone(), self.moved.get(id)?.clone()))).collect();
        for (old, new) in &moves {
            if let Some(i) = item_by_id(tx, new)? {
                let json = serde_json::to_string(&i).unwrap_or_default();
                tx.run("UPDATE OR REPLACE recents SET id = ?2, item = ?3 WHERE id = ?1", params![old, new, json])?;
            }
        }
        Ok(moves)
    }
}

/// An album's and an artist's ID.
type Groups = (Option<String>, Option<String>);
/// Albums and artists of your files that are called something else now: from which ID to which.
pub type Moves = Vec<(String, String)>;

fn put_album(tx: &Tx<'_>, i: &Item, artist_id: Option<&str>, year: Option<u32>, saved: Option<bool>) -> aza_store::Result<()> {
    tx.run(
        "INSERT INTO albums (id, source, title, artist, artist_id, year, art, added, saved, k_title) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, coalesce(?9, 0), ?10)
         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = coalesce(excluded.artist_id, artist_id),
            year = coalesce(excluded.year, year), art = coalesce(excluded.art, art), saved = coalesce(?9, saved), k_title = excluded.k_title,
            added = CASE WHEN ?9 = 1 AND saved = 0 THEN excluded.added ELSE added END
         WHERE (title, artist) IS NOT (excluded.title, excluded.artist) OR (?5 IS NOT NULL AND artist_id IS NOT ?5) OR (?6 IS NOT NULL AND year IS NOT ?6)
            OR (?7 IS NOT NULL AND art IS NOT ?7) OR (?9 IS NOT NULL AND saved <> ?9)",
        params![i.id, i.source.number(), i.title, i.subtitle, artist_id, year, i.art, now(), saved, sorting(&i.title)],
    )?;
    Ok(())
}

fn put_artist(tx: &Tx<'_>, i: &Item, saved: Option<bool>) -> aza_store::Result<()> {
    tx.run(
        "INSERT INTO artists (id, source, name, art, saved, k_name) VALUES (?1, ?2, ?3, ?4, coalesce(?5, 0), ?6)
         ON CONFLICT (id) DO UPDATE SET name = excluded.name, k_name = excluded.k_name, art = coalesce(excluded.art, art), saved = coalesce(?5, saved)
         WHERE name <> excluded.name OR (?4 IS NOT NULL AND art IS NOT ?4) OR (?5 IS NOT NULL AND saved <> ?5)",
        params![i.id, i.source.number(), i.title, i.art, saved, sorting(&i.title)],
    )?;
    Ok(())
}

fn put_show(tx: &Tx<'_>, i: &Item, description: Option<&str>, saved: Option<bool>) -> aza_store::Result<()> {
    tx.run(
        "INSERT INTO shows (id, title, publisher, art, description, saved) VALUES (?1, ?2, ?3, ?4, ?5, coalesce(?6, 0))
         ON CONFLICT (id) DO UPDATE SET title = excluded.title, publisher = excluded.publisher, art = coalesce(excluded.art, art),
            description = coalesce(excluded.description, description), saved = coalesce(?6, saved)
         WHERE (title, publisher) IS NOT (excluded.title, excluded.publisher) OR (?4 IS NOT NULL AND art IS NOT ?4)
            OR (?5 IS NOT NULL AND description IS NOT ?5) OR (?6 IS NOT NULL AND saved <> ?6)",
        params![i.id, i.title, i.subtitle, i.art, description, saved],
    )?;
    Ok(())
}

fn put_list(tx: &Tx<'_>, l: &ServiceList, saved: bool, position: i64) -> aza_store::Result<()> {
    let i = &l.item;
    tx.run(
        "INSERT INTO lists (id, name, owner, art, description, snapshot, made_for_you, position, saved) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)
         ON CONFLICT (id) DO UPDATE SET name = excluded.name, owner = excluded.owner, art = excluded.art, description = excluded.description,
            snapshot = excluded.snapshot, made_for_you = excluded.made_for_you, position = excluded.position, saved = excluded.saved
         WHERE (name, owner, art, description, snapshot, made_for_you, position, saved) IS NOT (excluded.name, excluded.owner, excluded.art,
            excluded.description, excluded.snapshot, excluded.made_for_you, excluded.position, excluded.saved)",
        params![i.id, i.title, i.subtitle, i.art, l.description, l.snapshot, l.made_for_you, position, saved],
    )?;
    Ok(())
}

/// A service's rows that aren't among `ids` aren't saved.
fn unsave(tx: &Tx<'_>, table: &str, ids: &[&str]) -> aza_store::Result<()> {
    let ids: HashSet<&str> = ids.iter().copied().collect();
    for id in tx.query(&format!("SELECT id FROM {table} WHERE saved = 1 AND id LIKE 'spotify:%'"), (), |r| r.get::<_, String>(0))? {
        if !ids.contains(id.as_str()) {
            tx.run(&format!("UPDATE {table} SET saved = 0 WHERE id = ?1"), [&id])?;
        }
    }
    Ok(())
}
