//! What the Stream before this one left on a device and in the account, invented in its shape.

use std::path::Path;

use aza_store::rusqlite::{Connection, params};
use aza_sync::fake::Node;
use serde_json::json;
use sha2::Digest;
use stream_core::*;

use crate::device::{Device, Setup, library, until, wait};
use crate::downloads::now;

fn sha(bytes: &[u8]) -> String {
    sha2::Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}

/// `core/src/db.rs` at 2667189, but for its comments.
const OLD: &str = "PRAGMA journal_mode = WAL;
CREATE TABLE tracks (id TEXT PRIMARY KEY, source INTEGER NOT NULL, path TEXT UNIQUE, rel_path TEXT, title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT,
    album TEXT NOT NULL, album_id TEXT, track_no INTEGER NOT NULL DEFAULT 0, disc_no INTEGER NOT NULL DEFAULT 0, year INTEGER, duration_ms INTEGER NOT NULL DEFAULT 0,
    quality TEXT NOT NULL DEFAULT '', rg_gain REAL, rg_peak REAL, art TEXT, mtime INTEGER, size INTEGER, added_at INTEGER NOT NULL, downloaded INTEGER NOT NULL DEFAULT 0,
    artists TEXT, hash TEXT, remote INTEGER NOT NULL DEFAULT 0, uploaded INTEGER NOT NULL DEFAULT 0, isrc TEXT);
CREATE TABLE albums (id TEXT PRIMARY KEY, source INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT, year INTEGER, art TEXT,
    added_at INTEGER NOT NULL, saved INTEGER NOT NULL DEFAULT 0);
CREATE TABLE artists (id TEXT PRIMARY KEY, source INTEGER NOT NULL, name TEXT NOT NULL, art TEXT, saved INTEGER NOT NULL DEFAULT 0);
CREATE TABLE playlists (id TEXT PRIMARY KEY, name TEXT NOT NULL, owner TEXT NOT NULL DEFAULT '', art TEXT, description TEXT, track_count INTEGER NOT NULL DEFAULT 0,
    snapshot TEXT, tracks_snapshot TEXT, made_for_you INTEGER NOT NULL DEFAULT 0, position INTEGER NOT NULL DEFAULT 0, downloaded INTEGER NOT NULL DEFAULT 0);
CREATE TABLE playlist_tracks (playlist_id TEXT NOT NULL REFERENCES playlists(id) ON DELETE CASCADE, position INTEGER NOT NULL, track_id TEXT NOT NULL, PRIMARY KEY (playlist_id, position));
CREATE TABLE shows (id TEXT PRIMARY KEY, title TEXT NOT NULL, publisher TEXT NOT NULL DEFAULT '', art TEXT, description TEXT, saved INTEGER NOT NULL DEFAULT 0, position INTEGER NOT NULL DEFAULT 0);
CREATE TABLE pins (id TEXT PRIMARY KEY, item TEXT NOT NULL, position INTEGER NOT NULL);
CREATE TABLE recents (id TEXT PRIMARY KEY, item TEXT NOT NULL, played_at INTEGER NOT NULL);
CREATE TABLE searched (id TEXT PRIMARY KEY, item TEXT NOT NULL, at INTEGER NOT NULL);
CREATE TABLE scrobbles (id INTEGER PRIMARY KEY, artist TEXT NOT NULL, track TEXT NOT NULL, album TEXT NOT NULL, timestamp INTEGER NOT NULL, duration INTEGER NOT NULL);
CREATE TABLE own_playlists (id TEXT PRIMARY KEY, doc TEXT NOT NULL, position INTEGER NOT NULL DEFAULT 0);
CREATE TABLE kv (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE VIRTUAL TABLE search USING fts5(id UNINDEXED, kind UNINDEXED, title, subtitle, tokenize = 'unicode61 remove_diacritics 2', prefix = '1 2 3');
CREATE TABLE sync_items (name TEXT PRIMARY KEY, version INTEGER NOT NULL, mine INTEGER NOT NULL DEFAULT 0, data BLOB);
CREATE TABLE plays (device TEXT NOT NULL, device_name TEXT NOT NULL, at INTEGER NOT NULL, track TEXT NOT NULL, hash TEXT, PRIMARY KEY (device, at));";

fn track(id: &str, source: &str, title: &str) -> serde_json::Value {
    json!({ "id": id, "source": source, "title": title, "artist": "Neon Coast", "artist_id": null, "artists": [], "album": "Night Drive", "album_id": null, "art": null,
        "duration_ms": 6000, "track_number": 1, "disc_number": 0, "downloaded": false, "quality": "FLAC 16/44.1", "remote": false })
}

const TUNNEL: &str = "Neon Coast - Night Drive/02 Tunnel.flac";
const LIGHTS: &str = "Neon Coast - Night Drive/01 Neon Lights.flac";

/// An iPhone as the old app left it: Tunnel downloaded, Neon Lights streamed before and waiting on
/// the node, a Spotify song downloaded as a file and one only in Spotify's cache.
fn old_phone(dir: &Path, events: &crate::device::Events) {
    let (data, cache) = (dir.join("data"), dir.join("cache"));
    let bytes = |f: &str| std::fs::read(format!("{}/{f}", library())).unwrap();
    let (tunnel, lights) = (sha(&bytes(TUNNEL)), sha(&bytes(LIGHTS)));
    for (to, from) in [
        (data.join("Downloads").join(TUNNEL), bytes(TUNNEL)),
        (data.join("Downloads/Spotify/Neon Coast - Kept [kept].ogg"), std::fs::read(crate::session::sound()).unwrap()),
        (cache.join(format!("stream/{lights}.flac")), bytes(LIGHTS)),
        (cache.join("art/0123456789abcdef0123.jpg"), bytes("Neon Coast - Night Drive/cover.jpg")),
    ] {
        std::fs::create_dir_all(to.parent().unwrap()).unwrap();
        std::fs::write(to, from).unwrap();
    }
    events.set("lastfm.session", r#"{"key":"sk","name":"ada"}"#);
    events.set("lastfm.api", r#"{"key":"k","secret":"s"}"#);
    let db = Connection::open(data.join("library.sqlite")).unwrap();
    db.execute_batch(OLD).unwrap();
    let song = "INSERT INTO tracks (id, source, rel_path, title, artist, artist_id, album, album_id, track_no, duration_ms, quality, art, size, added_at, downloaded, hash, remote)
        VALUES (?1, 0, ?2, ?3, 'Neon Coast', 'local:artist:x', 'Night Drive', 'local:album:x', ?4, 6000, 'FLAC 16/44.1', '0123456789abcdef0123', ?5, ?6, ?7, ?8, 1)";
    for (n, (rel, title, hash, down)) in [(LIGHTS, "Neon Lights", &lights, 0), (TUNNEL, "Tunnel", &tunnel, 1)].into_iter().enumerate() {
        let id = format!("local:track:{}", &hash[..16]);
        db.execute(song, params![id, rel, title, n as i64 + 1, bytes(rel).len() as i64, 1_700_000_000 + n as i64, down, hash]).unwrap();
        let item = json!({ "path": rel, "size": bytes(rel).len(), "title": title, "artist": "Neon Coast", "album": "Night Drive", "track": n + 1, "disc": 0, "durationMs": 6000, "quality": "FLAC 16/44.1" });
        db.execute("INSERT INTO sync_items VALUES (?1, 3, 0, ?2)", params![format!("songs/{hash}"), item.to_string().into_bytes()]).unwrap();
    }
    for (id, title) in [("kept", "Kept"), ("cached", "Cached")] {
        db.execute("INSERT INTO tracks (id, source, title, artist, album, duration_ms, quality, added_at, downloaded) VALUES (?1, 1, ?2, 'Neon Coast', '', 726, 'OGG 320', 1700000000, 1)",
            [format!("spotify:track:{id}"), title.to_string()]).unwrap();
    }
    db.execute_batch("INSERT INTO albums VALUES ('spotify:album:dusk', 1, 'Dusk', 'Lumen', 'spotify:artist:lumen', 2019, 'https://x/dusk', 1700000000, 1);
        INSERT INTO artists VALUES ('spotify:artist:lumen', 1, 'Lumen', NULL, 1);
        INSERT INTO playlists VALUES ('spotify:playlist:theirs', 'Theirs', 'someone', NULL, 'Good', 1, 's1', 's1', 0, 0, 0);
        INSERT INTO playlist_tracks VALUES ('spotify:playlist:theirs', 0, 'spotify:track:kept');
        INSERT INTO scrobbles (artist, track, album, timestamp, duration) VALUES ('A', 'B', 'C', 1700000000, 200);").unwrap();
    let kv = |k: &str, v: &str| drop(db.execute("INSERT INTO kv VALUES (?1, ?2)", [k, v]).unwrap());
    kv(&format!("download:{tunnel}"), TUNNEL);
    kv("download:spotify:track:kept", "Spotify/Neon Coast - Kept [kept].ogg");
    kv("device.id", "00000000000000aa");
    kv("settings", r#"{"normalization":false,"autoplay":false,"autoplay_similar":true,"scrobbling":true,"servicesOff":[]}"#);
    kv("app.prefs", r#"{"visualizer":false}"#);
    kv("spotify_client_id", "client");
    kv("resume:spotify:episode:e1", "61000");
    kv("resume:spotify:episode:e2", "done");
    let id = |h: &str| format!("local:track:{}", &h[..16]);
    let entries = json!([[track(&id(&lights), "Local", "Neon Lights"), false, 0], [track("spotify:track:kept", "Spotify", "Kept"), true, u64::MAX], [track(&id(&tunnel), "Local", "Tunnel"), false, 1]]);
    kv("queue", &json!({ "entries": entries, "current": 0, "shuffle": false, "repeat": "One", "context_title": "Night Drive", "context_id": "local:album:x", "autoplay": [] }).to_string());
    kv("queue.position", "2500");
    let item = json!({ "id": id(&tunnel), "kind": "Track", "source": "Local", "title": "Tunnel", "subtitle": "Neon Coast", "art": null, "downloaded": true });
    db.execute("INSERT INTO pins VALUES (?1, ?2, 0)", [id(&tunnel), item.to_string()]).unwrap();
    db.execute("INSERT INTO plays VALUES ('00000000000000aa', 'iPhone', 1700000100, ?1, ?2)", [track(&id(&tunnel), "Local", "Tunnel").to_string(), tunnel.clone()]).unwrap();
    // Never synced: two playlists, the newest first.
    for (n, name) in ["Newer", "Older"].iter().enumerate() {
        let doc = json!({ "name": name, "songs": [{ "key": "k1", "title": "Tunnel", "artist": "Neon Coast", "duration_ms": 6000, "hash": tunnel },
            { "key": "k2", "title": "Kept", "artist": "Neon Coast", "duration_ms": 726, "spotify": "spotify:track:kept" }] });
        db.execute("INSERT INTO own_playlists VALUES (?1, ?2, ?3)", params![format!("p{n}"), doc.to_string(), n as i64]).unwrap();
    }
}

fn moved() -> Device {
    Device::new(Setup { phone: true, before: &old_phone, ..Default::default() })
}

#[track_caller]
fn whole(d: &Device) {
    until(8, "the songs to be taken up", || d.titles(SongList::Uploads) == ["Neon Lights", "Tunnel"]);
    assert_eq!(d.names(Shelf::Playlists), ["Newer", "Older", "Theirs"]);
    let newer = d.item(Shelf::Playlists, "Newer");
    assert_eq!(d.titles(Device::of(&newer.id)), ["Tunnel", "Kept"]);
    assert_eq!((d.names(Shelf::Albums), d.names(Shelf::Artists), d.pins()), (vec!["Dusk".into()], vec!["Lumen".into()], vec!["Tunnel".into()]));
    let p = d.core.preferences();
    assert_eq!((p.normalization, p.autoplay, d.core.app_preferences().get("visualizer").map(String::as_str)), (false, true, Some("false")));
    let a = d.core.account();
    assert_eq!((a.lastfm_user.as_deref(), a.spotify_client_id.as_deref()), (Some("ada"), Some("client")));
    assert_eq!(d.core.plays().iter().map(|p| (p.track.title.as_str(), p.playable)).collect::<Vec<_>>(), [("Tunnel", true)]);
}

#[test]
fn everything_is_there_and_nothing_downloaded_is_fetched_again() {
    let d = moved();
    whole(&d);
    // Downloads are where they were, and count as downloads.
    let mut down = d.titles(SongList::Downloaded);
    down.sort();
    assert_eq!(down, ["Kept", "Tunnel"]);
    let file = d.dir.path().join("data/Downloads").join(TUNNEL);
    assert_eq!(wait(d.core.file_path(d.song("Tunnel").id)), Some(file.display().to_string()));
    // One in Spotify's cache only waits for Spotify to be made a file.
    until(4, "it to wait", || d.core.download_status().current.as_deref() == Some("spotify:track:cached"));
    // A song streamed before plays from the cache: there's no account to get it from.
    let mut ear = crate::device::Ear::on(&d, 44_100);
    d.play(SongList::These { ids: vec![d.song("Neon Lights").id] }, None);
    d.core.set_repeat(false);
    ear.hear_out(&d);
    assert!(d.events.said().is_empty() && ear.left.len() == 6 * 44_100, "{:?} {}", d.events.said(), ear.left.len());
    // The cover it had is a file by its hash now.
    let cover = Path::new(&wait(d.core.folders()).covers).join(d.song("Tunnel").art.unwrap());
    assert!(cover.exists());
}

#[test]
fn it_opens_on_the_song_the_old_app_closed_on() {
    let d = moved();
    let s = d.core.state();
    assert_eq!((s.track.unwrap().title.as_str(), s.position_ms, s.repeat, s.status), ("Neon Lights", 2500, true, PlaybackStatus::Paused));
    let q = d.core.queue();
    assert_eq!((q.up_next[0].track.title.as_str(), q.context[0].track.title.as_str()), ("Kept", "Tunnel"));
}

#[test]
fn brought_in_once_whatever_happens_and_the_old_file_stays() {
    let d = moved();
    whole(&d);
    let newer = d.item(Shelf::Playlists, "Newer").id;
    wait(d.core.delete(newer));
    let d = d.again();
    assert_eq!(d.names(Shelf::Playlists), ["Older", "Theirs"], "not brought back");
    let old = Connection::open(d.dir.path().join("data/library.sqlite")).unwrap();
    let n: i64 = old.query_row("SELECT count(*) FROM tracks", (), |r| r.get(0)).unwrap();
    assert_eq!(n, 4);
}

#[test]
fn a_damaged_library_is_said_and_tried_again() {
    let d = Device::new(Setup {
        phone: true,
        before: &|dir, events| {
            old_phone(dir, events);
            let path = dir.join("data/library.sqlite");
            std::fs::rename(&path, dir.join("data/good")).unwrap();
            std::fs::write(path, vec![7; 9000]).unwrap();
        },
        ..Default::default()
    });
    assert!(d.events.said()[0].contains("couldn’t be read"), "{:?}", d.events.said());
    assert!(d.songs(SongList::Uploads).is_empty());
    let data = d.dir.path().join("data");
    std::fs::rename(data.join("good"), data.join("library.sqlite")).unwrap();
    whole(&d.again());
}

#[test]
fn two_devices_and_what_the_account_has_become_one() {
    let node = Node::new(now(), 1 << 23);
    // Synced by the old app: another playlist, a pin, a play, a setting.
    node.item("playlists/far", json!({ "name": "Far", "songs": [{ "key": "f", "title": "Kept", "artist": "Neon Coast", "spotify": "spotify:track:kept" }] }).to_string().as_bytes());
    node.item("settings", json!({ "scrobbling": false }).to_string().as_bytes());
    let play = json!({ "device": "Mac", "plays": [{ "at": 1_700_000_200, "track": track("spotify:track:kept", "Spotify", "Kept").to_string() }] });
    node.item("history/00000000000000bb/19675", play.to_string().as_bytes());
    let (a, b) = (moved(), moved());
    a.join(&node, 1);
    b.join(&node, 2);
    for d in [&a, &b] {
        until(16, "the account's playlist", || d.names(Shelf::Playlists).iter().filter(|n| *n == "Far").count() == 1);
        until(16, "its play", || d.core.plays().iter().map(|p| p.track.title.as_str()).eq(["Kept", "Tunnel"]));
        until(16, "its setting", || !d.core.preferences().scrobbling);
        let mut names = d.names(Shelf::Playlists);
        names.sort();
        assert_eq!(names, ["Far", "Newer", "Older", "Theirs"], "each once");
        assert_eq!(d.pins(), ["Tunnel"]);
    }
}

#[test]
fn files_from_the_first_days_become_downloads() {
    let d = Device::new(Setup {
        phone: true,
        before: &|dir, events| {
            old_phone(dir, events);
            let to = dir.join("Documents/Music").join(LIGHTS);
            std::fs::create_dir_all(to.parent().unwrap()).unwrap();
            std::fs::copy(format!("{}/{LIGHTS}", library()), to).unwrap();
        },
        ..Default::default()
    });
    until(8, "the file to be found", || d.titles(SongList::Downloaded).contains(&"Neon Lights".into()));
}

/// 8,000 songs, a play for every quarter of an hour he was awake for five years, and a playlist of 2,000.
fn five_years(dir: &Path, _: &crate::device::Events) {
    std::fs::create_dir_all(dir.join("data")).unwrap();
    let mut db = Connection::open(dir.join("data/library.sqlite")).unwrap();
    db.execute_batch(OLD).unwrap();
    let tx = db.transaction().unwrap();
    let id = |n: u32| if n % 2 == 0 { format!("spotify:track:t{n}") } else { format!("local:track:{n}") };
    for n in 0..8000u32 {
        let hash = (n % 2 == 1).then(|| format!("{n:064}"));
        tx.execute("INSERT INTO tracks (id, source, rel_path, title, artist, artist_id, album, album_id, duration_ms, size, added_at, hash, remote) VALUES (?1, ?2, ?3, ?4, 'Lumen', 'spotify:artist:lumen', 'Dusk', 'spotify:album:dusk', 6000, 9, ?5, ?6, ?7)",
            params![id(n), 1 - n % 2, hash.as_ref().map(|_| format!("{n}.flac")), format!("Song {n}"), n, hash, n % 2]).unwrap();
    }
    for n in 0..73_000u32 {
        let song = n * 7 % 8000;
        let hash = (song % 2 == 1).then(|| format!("{song:064}"));
        let service = if song % 2 == 0 { "Spotify" } else { "Local" };
        tx.execute("INSERT INTO plays VALUES ('00000000000000aa', 'iPhone', ?1, ?2, ?3)", params![1_600_000_000 + i64::from(n) * 900, track(&id(song), service, &format!("Song {song}")).to_string(), hash]).unwrap();
    }
    let songs: Vec<_> = (0..2000u32).map(|n| json!({ "key": format!("k{n:05}"), "title": format!("Song {n}"), "artist": "Lumen", "duration_ms": 6000,
        "spotify": (n % 2 == 0).then(|| id(n)), "hash": (n % 2 == 1).then(|| format!("{n:064}")) })).collect();
    tx.execute("INSERT INTO own_playlists VALUES ('long', ?1, 0)", [json!({ "name": "Long", "songs": songs }).to_string()]).unwrap();
    tx.execute("INSERT INTO kv VALUES ('device.id', '00000000000000aa')", ()).unwrap();
    tx.commit().unwrap();
}

#[test]
fn five_years_of_music_open_at_once() {
    let d = Device::new(Setup { phone: true, before: &five_years, ..Default::default() });
    // What a page asks for before its first frame. A build for tests is several times slower than the app's.
    let quick = |what: &str, f: &mut dyn FnMut()| {
        let best = (0..3).map(|_| { let t = std::time::Instant::now(); f(); t.elapsed() }).min().unwrap();
        println!("{what}: {best:?}");
        assert!(best.as_millis() < 128, "{what} took {best:?}");
    };
    let plays = d.core.placed_plays();
    quick("History's length", &mut || assert_eq!(plays.count(), 73_000));
    quick("its first rows", &mut || assert_eq!(plays.rows(0, 32)[0].as_ref().unwrap().track.title, format!("Song {}", 72_999 * 7 % 8000)));
    wait(plays.learn());
    quick("its last rows", &mut || assert_eq!(plays.rows(72_990, 32).into_iter().flatten().last().unwrap().track.title, "Song 0"));
    quick("its days", &mut || assert!(d.core.days_now().len() > 700));
    let songs = d.core.placed_songs(SongList::Uploads, SongOrder::default());
    quick("the songs", &mut || assert_eq!((songs.count(), songs.rows(0, 32).len()), (4000, 32)));
    let list = d.item(Shelf::Playlists, "Long").id;
    let long = d.core.placed_songs(Device::of(&list), SongOrder::default());
    quick("a long playlist", &mut || assert_eq!((long.count(), long.rows(0, 32)[31].as_ref().unwrap().track.title.as_str()), (2000, "Song 31")));
    quick("its page", &mut || assert_eq!(d.core.page_now(list.clone()).unwrap().songs, 2000));
    quick("Home", &mut || drop(wait(d.core.home_now())));
    // And the live list the screen goes on with.
    let live = wait(d.core.history());
    let t = std::time::Instant::now();
    assert!(wait(live.next()).unwrap().is_some());
    println!("History, live: {:?}", t.elapsed());
    assert!(t.elapsed().as_millis() < 512, "{:?}", t.elapsed());
}
