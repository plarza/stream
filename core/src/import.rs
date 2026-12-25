//! What Stream left here before it was rebuilt, brought in once: `library.sqlite`, the covers,
//! the queue, and downloads, which stay where they are. Nothing old is changed or removed. This
//! file goes once every device has moved, with aza-sync-import.

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use aza_store::Tx;
use aza_store::rusqlite::{Connection, OpenFlags, Row, params};
use aza_sync_import::App;
use serde_json::{Map, Value};

use crate::core::{Config, Listener, StreamCore};
use crate::library::{Library, set, sorting};
use crate::matching::quality;
use crate::queue::Saved;
use crate::types::*;

fn old_file(config: &Config) -> PathBuf {
    Path::new(&config.data).join("library.sqlite")
}

fn open(path: &Path) -> aza_store::rusqlite::Result<Connection> {
    // Not read-only: what the old app last wrote may still be in its log, which only a writer can read.
    Connection::open_with_flags(path, OpenFlags::SQLITE_OPEN_READ_WRITE)
}

/// Items other devices synced are read whenever they're met; what's on this device, once.
pub async fn run(lib: &Arc<Library>, config: &Config, listener: &dyn Listener) -> anyhow::Result<()> {
    lib.sync.importer(|item, out| App::Stream.item(item, out)).await?;
    let old = old_file(config);
    if lib.get("imported").is_some() || !old.exists() {
        return Ok(());
    }
    let shared = async {
        let settings = settings(&old, listener)?;
        let folder = PathBuf::from(&config.data);
        lib.sync.import_local("before-sync", move |out| App::Stream.local(&folder, &settings, out)).await?;
        anyhow::Ok(())
    };
    let shared = shared.await;
    let covers = covers(lib, config, &old).await;
    let (path, at) = (old.clone(), config.data.clone());
    let here = lib.store.write(move |tx| bring(tx, &path, Path::new(&at), &covers)).await;
    if shared.is_err() || here.is_err() {
        // It's tried again at the next start: the old file stays as it is.
        aza_rt::error!("the library from before couldn't be read", shared = shared.is_err(), here = here.is_err());
        listener.message("Part of your library from before the update couldn’t be read. It’s kept, and tried again next time.".into());
    }
    Ok(())
}

fn text(db: &Connection, key: &str) -> Option<String> {
    db.query_row("SELECT value FROM kv WHERE key = ?1", [key], |r| r.get(0)).ok()
}

/// The settings as the old core gathered them, the keychain's among them.
fn settings(old: &Path, listener: &dyn Listener) -> anyhow::Result<String> {
    let db = open(old)?;
    let mut all = Map::new();
    if let Some(id) = text(&db, "spotify_client_id").filter(|s| !s.is_empty()) {
        all.insert("spotifyClientId".into(), id.into());
    }
    for (key, secret) in [("lastfmApi", "lastfm.api"), ("lastfm", "lastfm.session"), ("soundcloud", "soundcloud.session")] {
        if let Some(v) = listener.secret(secret.into()).and_then(|s| serde_json::from_str::<Value>(&s).ok()) {
            all.insert(key.into(), v);
        }
    }
    let map = |v: Option<Value>| if let Some(Value::Object(m)) = v { m } else { Map::new() };
    // As it was understood: with the defaults for what it didn't say.
    let mine: Preferences = text(&db, "settings").and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default();
    let default = map(serde_json::to_value(Preferences::default()).ok());
    all.extend(map(serde_json::to_value(mine).ok()).into_iter().filter(|(k, v)| default.get(k) != Some(v)));
    let app = map(text(&db, "app.prefs").and_then(|s| serde_json::from_str(&s).ok()));
    all.extend(app.into_iter().map(|(k, v)| (format!("app.{k}"), v)));
    Ok(serde_json::json!({ "settings": all }).to_string())
}

/// The covers of files, which the old app kept by names of its own: by their hash now.
async fn covers(lib: &Library, config: &Config, old: &Path) -> HashMap<String, String> {
    let names: Vec<String> = open(old)
        .and_then(|db| {
            let sql = "SELECT art FROM tracks WHERE source = 0 AND art NOT LIKE 'node:%' AND art NOT LIKE 'http%'
                UNION SELECT art FROM albums WHERE source = 0 AND art NOT LIKE 'node:%' AND art NOT LIKE 'http%'";
            let mut st = db.prepare(sql)?;
            let all = st.query_map((), |r| r.get(0))?.filter_map(Result::ok).collect();
            Ok(all)
        })
        .unwrap_or_default();
    let dir = Path::new(&config.cache).join("art");
    let mut out = HashMap::new();
    for name in names {
        if let Ok(hash) = lib.sync.add_file(&dir.join(format!("{name}.jpg"))).await {
            out.insert(name, hash);
        }
    }
    out
}

fn rows<T>(db: &Connection, sql: &str, mut f: impl FnMut(&Row<'_>) -> aza_store::rusqlite::Result<T>, mut each: impl FnMut(T) -> aza_store::Result<()>) -> aza_store::Result<()> {
    let mut st = db.prepare(sql)?;
    let mut rows = st.query(())?;
    while let Some(r) = rows.next()? {
        each(f(r)?)?;
    }
    Ok(())
}

/// This device's own tables, in one write.
fn bring(tx: &Tx<'_>, old: &Path, data: &Path, covers: &HashMap<String, String>) -> aza_store::Result<()> {
    if tx.one("SELECT 1 FROM kv WHERE key = 'imported'", (), |_| Ok(()))?.is_some() {
        return Ok(());
    }
    let db = open(old)?;
    let art = |a: Option<String>| -> Option<String> {
        let a = a?;
        if a.starts_with("http") {
            return Some(a);
        }
        a.strip_prefix("node:").map(str::to_owned).or_else(|| covers.get(&a).cloned())
    };
    let mut kept = HashMap::new();
    let mut whole = HashMap::new();
    let mut photos = std::collections::HashSet::new();
    rows(&db, "SELECT key, value FROM kv", |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)), |(k, v)| {
        if let Some(id) = k.strip_prefix("download:") {
            kept.insert(id.to_owned(), v);
        } else if let Some(id) = k.strip_prefix("album_full:") {
            whole.insert(id.to_owned(), v);
        } else if let Some(id) = k.strip_prefix("artist_photo:") {
            photos.insert(id.to_owned());
        } else if let Some(id) = k.strip_prefix("resume:") {
            let (ms, played) = if v == "done" { (0, true) } else { (v.parse::<u32>().unwrap_or(0), false) };
            tx.run("INSERT OR IGNORE INTO episodes VALUES (?1, ?2, ?3)", params![id, ms, played])?;
        } else {
            let to = match k.as_str() {
                "device.id" | "folders" | "soundcloud.client_id" | "playing.last" => k.as_str(),
                "downloads_folder" => "downloads.folder",
                _ => return Ok(()),
            };
            set(tx, to, &v)?;
        }
        Ok(())
    })?;
    let songs = "SELECT id, source, path, rel_path, title, artist, artist_id, album, album_id, track_no, disc_no, year, duration_ms, quality, rg_gain, rg_peak,
        art, mtime, size, added_at, downloaded, artists, hash, uploaded, isrc FROM tracks";
    let song = |r: &Row<'_>| {
        let (id, hash, down) = (r.get::<_, String>(0)?, r.get::<_, Option<String>>(22)?, r.get::<_, i64>(20)? != 0);
        let path = r.get::<_, Option<String>>(2)?;
        let name = kept.get(hash.as_deref().filter(|_| r.get(1) == Ok(0i64)).unwrap_or(&id)).cloned();
        // Downloaded and without a file of its own: Spotify's, in its cache. It's made a file when Spotify connects.
        let kept = if path.is_some() { None } else { name.or(down.then(String::new)) };
        let (title, artist, album) = (r.get::<_, String>(4)?, r.get::<_, String>(5)?, r.get::<_, String>(7)?);
        let label = r.get::<_, String>(13)?;
        tx.run(
            "INSERT INTO tracks (id, source, path, rel, title, artist, artist_id, album, album_id, track_no, disc_no, year, ms, quality, good, gain, peak,
                art, mtime, size, added, kept, artists, hash, isrc, k_title, k_artist, k_album)
             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28)
             ON CONFLICT (id) DO UPDATE SET kept = excluded.kept, added = excluded.added, album = excluded.album, album_id = excluded.album_id,
                artist_id = excluded.artist_id, artists = excluded.artists, art = excluded.art, isrc = excluded.isrc, ms = excluded.ms",
            params![
                id, r.get::<_, i64>(1)?, path, r.get::<_, Option<String>>(3)?, title, artist, r.get::<_, Option<String>>(6)?, album,
                r.get::<_, Option<String>>(8)?, r.get::<_, i64>(9)?, r.get::<_, i64>(10)?, r.get::<_, Option<i64>>(11)?, r.get::<_, i64>(12)?,
                label, quality(&label), r.get::<_, Option<f64>>(14)?, r.get::<_, Option<f64>>(15)?, art(r.get(16)?), r.get::<_, Option<i64>>(17)?,
                r.get::<_, Option<i64>>(18)?, r.get::<_, i64>(19)?, kept, r.get::<_, Option<String>>(21)?, hash, r.get::<_, Option<String>>(24)?,
                sorting(&title), sorting(&artist), sorting(&album)
            ],
        )
        .map_err(inner)?;
        if let Some(h) = hash.filter(|_| path.is_some() && r.get(23) == Ok(1i64)) {
            tx.run("INSERT OR IGNORE INTO given (hash) VALUES (?1)", [h]).map_err(inner)?;
        }
        Ok(())
    };
    rows(&db, songs, song, Ok)?;
    let album = |r: &Row<'_>| {
        let (id, title) = (r.get::<_, String>(0)?, r.get::<_, String>(2)?);
        let v = params![id, r.get::<_, i64>(1)?, title, r.get::<_, String>(3)?, r.get::<_, Option<String>>(4)?, r.get::<_, Option<i64>>(5)?, art(r.get(6)?),
            r.get::<_, i64>(7)?, r.get::<_, i64>(8)?, whole.get(&id), sorting(&title)];
        tx.run("INSERT OR IGNORE INTO albums (id, source, title, artist, artist_id, year, art, added, saved, whole, k_title) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)", v).map_err(inner)
    };
    rows(&db, "SELECT id, source, title, artist, artist_id, year, art, added_at, saved FROM albums", album, |_| Ok(()))?;
    let artist = |r: &Row<'_>| {
        let (id, name) = (r.get::<_, String>(0)?, r.get::<_, String>(2)?);
        let v = params![id, r.get::<_, i64>(1)?, name, art(r.get(3)?), r.get::<_, i64>(4)?, photos.contains(&id), sorting(&name)];
        tx.run("INSERT OR IGNORE INTO artists (id, source, name, art, saved, photo, k_name) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)", v).map_err(inner)
    };
    rows(&db, "SELECT id, source, name, art, saved FROM artists", artist, |_| Ok(()))?;
    copy(tx, &db, "SELECT id, name, owner, art, description, snapshot, tracks_snapshot, made_for_you, position FROM playlists",
        "INSERT OR IGNORE INTO lists (id, name, owner, art, description, snapshot, songs_snapshot, made_for_you, position) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)")?;
    copy(tx, &db, "SELECT playlist_id, position, track_id FROM playlist_tracks", "INSERT OR IGNORE INTO list_songs VALUES (?1, ?2, ?3)")?;
    copy(tx, &db, "SELECT id, title, publisher, art, description, saved, position FROM shows",
        "INSERT OR IGNORE INTO shows (id, title, publisher, art, description, saved, position) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)")?;
    copy(tx, &db, "SELECT id, item, played_at * 1000 FROM recents", "INSERT OR IGNORE INTO recents VALUES (?1, ?2, ?3)")?;
    copy(tx, &db, "SELECT id, item, at FROM searched", "INSERT OR IGNORE INTO picked VALUES (?1, ?2, ?3)")?;
    copy(tx, &db, "SELECT artist, track, album, timestamp, duration FROM scrobbles", "INSERT INTO scrobbles (artist, track, album, at, seconds) VALUES (?1, ?2, ?3, ?4, ?5)")?;
    if let Some((q, place)) = text(&db, "queue").and_then(|q| queue(tx, &q)) {
        set(tx, "queue", &serde_json::to_string(&q).unwrap_or_default())?;
        let ms: u32 = text(&db, "queue.position").and_then(|p| p.parse().ok()).unwrap_or(0);
        let _ = std::fs::write(data.join("place"), [place.to_le_bytes(), ms.to_le_bytes()].concat());
    }
    set(tx, "scan.version", crate::scan::VERSION)?;
    set(tx, "imported", "1")
}

fn inner(e: aza_store::Error) -> aza_store::rusqlite::Error {
    aza_store::rusqlite::Error::ToSqlConversionFailure(Box::new(e))
}

/// Rows as they are, from one table to another.
fn copy(tx: &Tx<'_>, db: &Connection, from: &str, to: &str) -> aza_store::Result<()> {
    use aza_store::rusqlite::types::Value;
    let row = |r: &Row<'_>| (0..r.as_ref().column_count()).map(|i| r.get::<_, Value>(i)).collect::<Result<Vec<_>, _>>();
    rows(db, from, row, |v| tx.run(to, aza_store::rusqlite::params_from_iter(&v)).map(drop))
}

/// The old queue held its songs whole. Any the library doesn't know, it does now.
fn queue(tx: &Tx<'_>, json: &str) -> Option<(Saved, u32)> {
    let v: Value = serde_json::from_str(json).ok()?;
    let mut q = Saved {
        shuffle: v["shuffle"].as_bool().unwrap_or(false),
        repeat: v["repeat"] == "One",
        context_title: v["context_title"].as_str().map(str::to_owned),
        context_id: v["context_id"].as_str().map(str::to_owned),
        autoplay: v["autoplay"].as_array().into_iter().flatten().filter_map(|n| Some(n.as_u64()? as u32)).collect(),
        ..Default::default()
    };
    for (i, e) in v["entries"].as_array()?.iter().enumerate() {
        let Ok(t) = serde_json::from_value::<Track>(e[0].clone()) else { continue };
        if t.source != Source::Local {
            let _ = crate::library::put_streamed(tx, &crate::shared::streamed(&t));
        }
        if e[1] == true {
            q.user.push(i as u32);
        }
        q.order.push(e[2].as_u64().and_then(|n| u32::try_from(n).ok()).unwrap_or(u32::MAX));
        q.ids.push(t.id);
    }
    Some((q, v["current"].as_u64().unwrap_or(0) as u32))
}

impl StreamCore {
    /// Songs that lie here from before downloads had names: those the Mac once sent over Wi-Fi, and
    /// `<hash>.<ext>` in the app's own folder. They become downloads instead of being fetched.
    pub(crate) fn adopt_old_files(&self) {
        let music = self.config.old_music.as_ref().map(PathBuf::from).filter(|p| p.exists());
        let plain = Path::new(&self.config.data).join("Downloads");
        if music.is_none() && !plain.exists() {
            return;
        }
        let all = self.lib.read(|db| {
            let sql = "SELECT id, hash, ifnull(rel, ''), ifnull(size, 0) FROM tracks WHERE source = 0 AND path IS NULL AND hash IS NOT NULL AND ifnull(kept, '') = ''";
            db.query(sql, (), |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, String>(2)?, r.get::<_, i64>(3)? as u64)))
        });
        for (id, hash, rel, size) in all {
            let ext = Path::new(&rel).extension().map_or(String::new(), |e| format!(".{}", e.to_string_lossy()));
            let known = [music.as_ref().map(|m| m.join(&rel)), Some(plain.join(format!("{hash}{ext}")))];
            let here = known.into_iter().flatten().find(|p| std::fs::metadata(p).is_ok_and(|m| m.is_file() && m.len() == size));
            if let Some(name) = here.and_then(|f| self.files.keep(&f, &rel).ok()) {
                self.lib.keep(&id, Some(&name));
            }
        }
    }

    /// Your playlists had an order here and no dates: they get dates that keep it.
    pub(crate) fn date_old_playlists(&self) {
        let old = old_file(&self.config);
        if self.lib.get("dated").is_some() || !old.exists() {
            return;
        }
        let ids: Vec<String> = open(&old)
            .and_then(|db| {
                let mut st = db.prepare("SELECT id FROM own_playlists ORDER BY position, id")?;
                let all = st.query_map((), |r| r.get(0))?.filter_map(Result::ok).collect();
                Ok(all)
            })
            .unwrap_or_default();
        self.lib.share(move |tx| {
            // Before anything made since the update.
            for (i, id) in ids.iter().enumerate() {
                tx.set("playlists", id, "made", 1_700_000_000_000 - i as i64)?;
            }
            crate::library::set(tx.store()?, "dated", "1")?;
            Ok(())
        });
    }
}
