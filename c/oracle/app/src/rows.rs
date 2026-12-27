//! A library as the Rust core leaves it, and what it shows of it.

use std::path::Path;

use aza_store::rusqlite::params_from_iter;
use serde_json::{Value, json};

use crate::library::{FileSong, Library, ServiceList, item};
use crate::types::*;
use crate::{Dice, lists, playlists, text};

const DEVICE: &str = "00000000000000aa";

fn credit(n: usize) -> ArtistCredit {
    ArtistCredit { id: format!("spotify:artist:a{n}"), name: format!("Artist {n}") }
}

fn fill(lib: &Library, d: &mut Dice) {
    let files: Vec<FileSong> = (0..96)
        .map(|n| {
            let (artist, album) = (["Neon Coast", "Ada Field feat. Juno", "Édith", "Lumen & Neon Coast", "東京"][d.below(5)], ["Night Drive", "Dusk", "", "Straße", "Œuvre"][d.below(5)]);
            FileSong {
                path: Some(format!("/music/{n}.flac")),
                rel: format!("{n}.flac"),
                title: format!("{} {n}", text(d, 3)),
                artist: artist.into(),
                album_artist: if d.below(3) == 0 { "Neon Coast".into() } else { String::new() },
                album: album.into(),
                track_no: d.below(12) as u32,
                disc_no: d.below(3) as u32,
                year: (d.below(2) == 0).then(|| 2000 + d.below(5) as u32),
                duration_ms: 1000 + d.below(300_000) as u32,
                quality: ["FLAC 24/96", "MP3 320", "FLAC 16/44.1"][d.below(3)].into(),
                gain: (d.below(2) == 0).then_some(-6.5),
                peak: (d.below(2) == 0).then_some(0.9),
                art: (d.below(2) == 0).then(|| format!("{n:064}")),
                size: 1000 + n,
                mtime: 5,
                hash: Some(format!("{n:064x}")),
            }
        })
        .collect();
    lib.found(files);
    let streamed: Vec<Streamed> = (0..128)
        .map(|n| {
            let by = d.below(6);
            Streamed {
                id: if n % 8 == 7 { format!("soundcloud:track:{n}") } else if n >= 120 { format!("spotify:episode:e{n}") } else { format!("spotify:track:t{n}") },
                title: text(d, 4),
                artist: format!("Artist {by}"),
                artist_id: (d.below(4) > 0).then(|| credit(by).id),
                artists: if d.below(3) == 0 { vec![credit(by), credit(by + 1)] } else { vec![credit(by)] },
                album: format!("Album {}", n / 10),
                album_id: Some(if n >= 120 { "spotify:show:pod".into() } else { format!("spotify:album:b{}", n / 10) }),
                art: (d.below(2) == 0).then(|| format!("https://x/{n}")),
                duration_ms: 1000 + d.below(300_000) as u32,
                track_no: (n % 10) as u32,
                disc_no: 1,
                isrc: None,
            }
        })
        .collect();
    lib.streamed(&streamed);
    let cover = |id: String, kind, title: String, subtitle: &str| Item { source: Source::of(&id), id, kind, title, subtitle: subtitle.into(), art: None, downloaded: false };
    let albums = (0..12).map(|n| (cover(format!("spotify:album:b{n}"), ItemKind::Album, format!("Album {n}"), "Artist 1"), Some(credit(n % 6).id), (n % 2 == 0).then_some(2010 + n as u32)));
    lib.save_albums(albums.clone().take(9).collect());
    albums.skip(9).for_each(|(i, a, y)| lib.put_album(&i, a.as_deref(), y, None));
    (0..10).for_each(|n| lib.whole(&format!("spotify:album:b{n}"), if n % 2 == 0 { "Night Label" } else { "" }));
    lib.save_artists((0..5).map(|n| cover(credit(n).id, ItemKind::Artist, credit(n).name, "Artist")).collect());
    lib.save_shows(vec![(cover("spotify:show:pod".into(), ItemKind::Show, "Night Talk".into(), "Juno"), Some("Late.".into()))]);
    let list = |id: &str, name: &str, owner: &str, made: bool| ServiceList { item: cover(id.into(), ItemKind::Playlist, name.into(), owner), description: Some("Good".into()), snapshot: Some("s1".into()), made_for_you: made };
    lib.save_lists("spotify:", vec![list("spotify:playlist:p1", "Theirs", "someone", false), list("spotify:playlist:mix", "Daily Mix", "Spotify", true), list("spotify:playlist:copy", "Late", "aiden", false)]);
    lib.save_lists("soundcloud:", vec![list("soundcloud:playlist:31", "Night Uploads", "tv", false)]);
    lib.set_list_songs(list("spotify:playlist:p1", "Theirs", "someone", false), (0..20).map(|n| format!("spotify:track:t{}", n * 3 % 50)).collect());
    for n in 0..30 {
        lib.keep(&format!("spotify:track:t{n}"), Some(if n % 3 == 0 { "" } else { "Spotify/x.ogg" }));
    }
    let kept = lists::Kept {
        songs: (120..128).filter(|n| n % 8 != 7).map(|n| format!("spotify:episode:e{n}")).collect(),
        episodes: (120..127).map(|n| (format!("2026-12-{:02}", n - 100), format!("About “{n}”"))).collect(),
        ..Default::default()
    };
    lib.set_page("spotify:show:pod", serde_json::to_string(&kept).unwrap());
    lib.set_episode("spotify:episode:e121", 61_000, false);
    lib.set_episode("spotify:episode:e122", 0, true);
    let release = |n: usize, kind, date: &str| Release { item: cover(format!("spotify:album:b{n}"), ItemKind::Album, format!("Album {n}"), date), kind, date: date.into() };
    let kept = lists::Kept {
        songs: vec!["spotify:track:t3".into(), "spotify:track:t1".into()],
        detail: "1,234,567 monthly listeners".into(),
        releases: vec![release(3, ReleaseKind::Album, "2019-05-17"), release(4, ReleaseKind::Ep, "2018")],
        artist: Some(ArtistInfo { biography: Some("From here.".into()), header: None, monthly_listeners: 1_234_567, followers: 9, world_rank: Some(7), top_cities: vec![TopCity { city: "Sydney".into(), country: "AU".into(), listeners: 5 }] }),
        episodes: vec![],
    };
    lib.set_page("spotify:artist:a1", serde_json::to_string(&kept).unwrap());
    let files = lib.tracks((1..=96).map(|n| format!("local:track:{n}")).collect());
    let songs: Vec<Track> = lib.tracks(streamed.iter().map(|s| s.id.clone()).collect());
    lib.add_recent(&files[3].as_item());
    let album = lib.item(files[5].album_id.as_ref().unwrap()).unwrap();
    for i in [album.clone(), lib.item("spotify:playlist:p1").unwrap(), lib.item("spotify:album:b2").unwrap(), lib.item("spotify:show:pod").unwrap()] {
        std::thread::sleep(std::time::Duration::from_millis(2));
        lib.add_recent(&i);
        lib.add_picked(&i);
    }
    let mut plays = vec![];
    for n in 0..160 {
        let file = d.below(2) == 0;
        let mut t = if file { files[d.below(96)].clone() } else { songs[d.below(100)].clone() };
        let mut hash = file.then(|| lib.hash_of(&t.id)).flatten();
        if d.below(12) == 0 {
            (t.id, hash) = (if file { "local:track:9999".into() } else { "spotify:track:gone".into() }, file.then(|| "ff".repeat(32)));
        }
        let device = if d.below(3) == 0 { "00000000000000bb" } else { DEVICE };
        plays.push((format!("{device}/{}", 1_700_000_000 + n * 7919), if n % 2 == 0 { "Mac" } else { "iPhone" }, 1_700_000_000 + n * 7919, serde_json::to_string(&t).unwrap(), hash));
    }
    let entry = |n: usize, t: &Track, hash: Option<String>| playlists::Song {
        key: format!("k{n:03}"),
        title: t.title.clone(),
        artist: t.artist.clone(),
        album: t.album.clone(),
        duration_ms: t.duration_ms,
        art: t.art.clone().filter(|a| a.starts_with("http")),
        spotify: (t.source == Source::Spotify).then(|| t.id.clone()),
        soundcloud: (t.source == Source::SoundCloud).then(|| t.id.clone()),
        hash,
        ..Default::default()
    };
    let mut entries = vec![];
    for n in 0..24 {
        let s = if n % 2 == 0 { entry(n, &files[n], lib.hash_of(&files[n].id)) } else { entry(n, &songs[n], (n % 3 == 0).then(|| format!("{n:064x}"))) };
        entries.push(s);
    }
    entries.push(playlists::Song { key: "kx".into(), title: "Only there".into(), artist: "Nobody".into(), spotify: Some("spotify:track:new".into()), ..Default::default() });
    let pins = [album, lib.item("spotify:artist:a1").unwrap(), Item { id: "local:track:0000000000000007".into(), ..files[6].as_item() }, lib.item("spotify:playlist:p1").unwrap()];
    let hash = lib.hash_of(&files[6].id);
    lib.share(move |tx| {
        for (n, (id, device, at, track, hash)) in plays.iter().enumerate() {
            let _ = n;
            tx.insert("plays", id, [("device", (*device).into()), ("at", (*at).into()), ("track", track.clone().into()), ("hash", hash.clone().into())])?;
        }
        let copy = serde_json::to_string(&playlists::Copy { on: true, id: Some("spotify:playlist:copy".into()), ..Default::default() }).unwrap();
        tx.insert("playlists", "late", [("name", "Late".into()), ("spotify", copy.into()), ("made", 1_700_000_000_000i64.into())])?;
        tx.insert("playlists", "empty", [("name", "Émpty".into()), ("made", 1_700_000_000_001i64.into())])?;
        let places = aza_sync::Order::spread(None, None, entries.len(), 7);
        for (s, place) in entries.iter().zip(places) {
            tx.insert("entries", &format!("late/{}", s.key), [("position", place.into()), ("song", serde_json::to_string(s).unwrap().into())])?;
        }
        for (i, place) in pins.iter().zip(aza_sync::Order::spread(None, None, pins.len(), 7)) {
            let hash = (i.source == Source::Local && i.kind == ItemKind::Track).then(|| hash.clone()).flatten();
            tx.insert("pins", &i.id, [("position", place.into()), ("item", serde_json::to_string(i).unwrap().into()), ("hash", hash.into())])?;
        }
        Ok(())
    });
}

fn prefs(off: u32) -> Preferences {
    let all = [Service::Files, Service::Spotify, Service::SoundCloud];
    Preferences { services_off: all.into_iter().enumerate().filter(|(i, _)| off >> i & 1 == 1).map(|(_, s)| s).collect(), ..Default::default() }
}

fn page(p: Page) -> Value {
    json!([p.item, p.detail, p.description, p.songs, p.can_download, p.downloaded, p.coming, p.quality, p.by, p.saved, p.pinned, p.releases, p.artist, p.episodes])
}

fn answers(lib: &Library) -> Value {
    let mut tracks = std::collections::BTreeMap::new();
    let mut songs = vec![];
    let these = SongList::These { ids: ["spotify:track:t5", "local:track:4", "gone", "spotify:track:t5"].map(String::from).to_vec() };
    let local = lib.track("local:track:6").unwrap();
    let of = ["spotify:album:b2", "spotify:playlist:p1", "stream:playlist:late", "spotify:artist:a1", "spotify:show:pod", "stream:playlist:none", local.album_id.as_ref().unwrap(), local.artist_id.as_ref().unwrap()];
    let ways = [SongSort::Own, SongSort::Title, SongSort::Artist, SongSort::Album, SongSort::Length];
    for list in [SongList::Uploads, SongList::Downloaded, these].into_iter().chain(of.map(|id| SongList::Of { id: id.into() })) {
        for (n, (reversed, find, off)) in [(false, "", 0), (true, "", 1), (false, "coast é", 0), (true, "n", 2)].into_iter().enumerate() {
            for (sort, way) in ways.iter().enumerate().filter(|(s, _)| n < 2 || *s < 2) {
                let l = lists::songs(&list, &SongOrder { sort: *way, reversed, find: find.into() }, &prefs(off));
                let rows = lib.read(move |db| l.all(db));
                let name = match &list {
                    SongList::Uploads => json!(0),
                    SongList::Downloaded => json!(1),
                    SongList::Of { id } => json!(id),
                    SongList::These { ids } => json!(ids),
                };
                songs.push(json!([name, sort, reversed, find, off, rows.iter().map(|(k, t)| json!([k, t.id])).collect::<Vec<_>>()]));
                tracks.extend(rows.into_iter().map(|(_, t)| (t.id.clone(), t)));
            }
        }
    }
    let mut shelves = vec![];
    for (n, shelf) in [Shelf::Playlists, Shelf::Artists, Shelf::Albums, Shelf::UploadedAlbums, Shelf::UploadedArtists, Shelf::Podcasts].into_iter().enumerate() {
        for (find, off) in [("", 0), ("", 2), ("n", 0), ("night dr", 5)] {
            let l = lists::shelf(shelf, find, &prefs(off));
            shelves.push(json!([n, find, off, lib.read(move |db| db.query(&l.ordered(), params_from_iter(&l.values), item))]));
        }
    }
    let l = lists::history(DEVICE);
    let plays = lib.read(move |db| db.query(&l.ordered(), params_from_iter(&l.values), |r| Ok((r.get::<_, String>(15)?, lists::play(r)?))));
    let plays: Vec<Value> = plays.into_iter().map(|(k, p)| json!([k, p.track, p.played_at, p.device, p.playable])).collect();
    let homes: Vec<Value> = [0, 1, 2]
        .into_iter()
        .map(|off| {
            let h = lib.read(move |db| lists::home(db, DEVICE, &prefs(off)));
            json!([off, h.pins, h.recents, h.artists, h.albums, h.songs])
        })
        .collect();
    let pages: Vec<Value> = of
        .into_iter()
        .chain(["spotify:album:b11", "spotify:album:b0", "spotify:artist:a2", "spotify:playlist:mix", "spotify:track:t1", "stream:playlist:empty", "nothing"])
        .map(|id| {
            let of = id.to_owned();
            json!([id, lib.read(move |db| lists::page(db, &of, &prefs(0))).map(page)])
        })
        .collect();
    let mut found = vec![];
    for q in ["neon", "night", "coast neon", "édith", "EDITH", "artist 1", "ta", "\"night drive\"", "neon -coast", "東京", "  ", "k.one", "late"] {
        for (n, f) in [SearchFilter::All, SearchFilter::Songs, SearchFilter::Albums, SearchFilter::Artists, SearchFilter::Playlists, SearchFilter::Podcasts].into_iter().enumerate() {
            found.push(json!([q, n, lib.search(q, f, 40).into_iter().map(|i| json!([i.id, i.subtitle])).collect::<Vec<_>>()]));
        }
    }
    json!({ "tracks": tracks.into_values().collect::<Vec<_>>(), "songs": songs, "shelves": shelves, "plays": plays, "homes": homes, "pages": pages, "found": found })
}

pub fn write(to: &Path) {
    let dir = std::env::temp_dir().join(format!("stream-oracle-{}", std::process::id()));
    std::fs::create_dir_all(&dir).unwrap();
    let rt = tokio::runtime::Runtime::new().unwrap();
    let _in = rt.enter();
    let lib = Library::open(dir.join("stream.db"), dir.join("files"));
    rt.block_on(async { lib.sync.ready().await }).unwrap();
    fill(&lib, &mut Dice(4));
    std::fs::write(to.join("library.json"), answers(&lib).to_string()).unwrap();
    let schema: Vec<(String, String)> = lib.read(|db| db.query("SELECT name, sql FROM sqlite_schema WHERE sql IS NOT NULL ORDER BY name", (), |r| Ok((r.get(0)?, r.get(1)?))));
    std::fs::write(to.join("schema.json"), json!(schema).to_string()).unwrap();
    rt.block_on(async { lib.store.release().await }).unwrap();
    std::fs::copy(dir.join("stream.db"), to.join("library.db")).unwrap();
    drop(lib);
    let _ = std::fs::remove_dir_all(dir);
}
