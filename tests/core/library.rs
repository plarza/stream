//! Your files, the lists they make, and finding things in them.

use stream_core::*;

use crate::device::{Device, Setup, library, until, wait};
use crate::fake::Fake;


#[test]
fn scanning_fills_every_section() {
    let mac = Device::mac();
    assert_eq!(mac.names(Shelf::UploadedAlbums), ["Morning Light", "Night Drive", "Singles"]);
    // A featured artist isn't an artist of their own.
    let artists = mac.names(Shelf::UploadedArtists);
    assert!(artists.contains(&"Ada Field".into()) && !artists.iter().any(|a| a.contains("feat")), "{artists:?}");
    let night = mac.songs(Device::of(&mac.item(Shelf::UploadedAlbums, "Night Drive").id));
    assert_eq!(night.iter().map(|t| t.title.as_str()).collect::<Vec<_>>(), ["Neon Lights", "Tunnel", "Overpass", "Last Exit"]);
    assert!(night[0].quality.starts_with("FLAC"), "{}", night[0].quality);
    // Its cover is a file by its hash.
    let cover = std::path::Path::new(&wait(mac.core.folders()).covers).join(night[0].art.as_ref().unwrap());
    assert_eq!(std::fs::read(cover).unwrap(), std::fs::read(format!("{}/Neon Coast - Night Drive/cover.jpg", library())).unwrap());
    // Your own files aren't downloads.
    assert!(mac.songs(SongList::Downloaded).is_empty());
}

#[test]
fn files_that_come_change_and_go_are_followed() {
    let dir = tempfile::tempdir().unwrap();
    let from = |f: &str| format!("{}/{f}", library());
    let put = |f: &str, to: &str| drop(std::fs::copy(from(f), dir.path().join(to)).unwrap());
    put("Neon Coast - Night Drive/01 Neon Lights.flac", "a.flac");
    put("Neon Coast - Night Drive/02 Tunnel.flac", "b.flac");
    let d = Device::mac();
    let folder = dir.path().display().to_string();
    wait(d.core.clone().set_music_folders(vec![folder]));
    until(8, "two songs", || d.titles(SongList::Uploads) == ["Neon Lights", "Tunnel"] && !d.status().scanning);
    let pin = d.item(Shelf::UploadedAlbums, "Night Drive");
    wait(d.core.set_pinned(pin, true));
    // One is another song now, one is gone, one is new: the album has nothing left.
    std::thread::sleep(std::time::Duration::from_millis(1100)); // files keep whole seconds
    put("Ada Field - Morning Light/03 Kettle.mp3", "c.mp3");
    std::fs::remove_file(dir.path().join("b.flac")).unwrap();
    std::fs::remove_file(dir.path().join("a.flac")).unwrap();
    wait(d.core.clone().scan());
    until(8, "the change", || d.titles(SongList::Uploads) == ["Kettle"]);
    until(8, "the album to go", || d.names(Shelf::UploadedAlbums) == ["Morning Light"]);
    // A folder that isn't there says nothing of what was in it.
    let away = dir.path().with_extension("away");
    std::fs::rename(dir.path(), &away).unwrap();
    wait(d.core.clone().scan());
    std::thread::sleep(std::time::Duration::from_millis(300));
    assert_eq!(d.titles(SongList::Uploads), ["Kettle"]);
    std::fs::rename(&away, dir.path()).unwrap();
}

#[test]
fn a_new_song_is_found_at_once() {
    let mac = Device::mac();
    let find = |q: &str, f| wait(mac.core.search_library(q.into(), f));
    assert!(find("tunnel", SearchFilter::All).iter().any(|i| i.title == "Tunnel" && i.kind == ItemKind::Track && i.subtitle == "Song · Neon Coast"));
    let hits = find("ada", SearchFilter::All);
    assert_eq!(hits[0].kind, ItemKind::Artist, "an artist's name puts the artist first: {hits:?}");
    // By any word, the last one unfinished, whatever the order, the case or the accents.
    for q in ["coast tun", "TÜNNEL", "night tunn"] {
        assert!(find(q, SearchFilter::Songs).iter().any(|i| i.title == "Tunnel"), "{q}");
    }
    assert!(find("tunnel", SearchFilter::Albums).is_empty());
    assert!(find("  ", SearchFilter::All).is_empty());
}

#[test]
fn songs_sort_and_filter_as_asked() {
    let mac = Device::mac();
    let titles = |sort, reversed, find: &str| -> Vec<String> {
        let order = SongOrder { sort, reversed, find: find.into() };
        mac.core.listed(SongList::Uploads, order).into_iter().map(|(_, t)| t.title).collect()
    };
    let all = titles(SongSort::Title, false, "");
    assert_eq!(all, ["Dew", "Kettle", "Last Exit", "Loose Song", "Neon Lights", "Overpass", "Sunrise", "Tunnel"]);
    let mut back = all.clone();
    back.reverse();
    assert_eq!(titles(SongSort::Title, true, ""), back);
    assert_eq!(titles(SongSort::Album, false, ""), ["Sunrise", "Dew", "Kettle", "Neon Lights", "Tunnel", "Overpass", "Last Exit", "Loose Song"]);
    assert_eq!(titles(SongSort::Own, false, "neon ex"), ["Last Exit"]);
    // Playing it plays what's shown, from the one that was tapped.
    let order = SongOrder { sort: SongSort::Title, reversed: true, find: "e".into() };
    let shown = mac.core.listed(SongList::Uploads, order.clone());
    wait(mac.core.clone().play(SongList::Uploads, order, Some(shown[1].0.clone()), None, false)).unwrap();
    assert_eq!(mac.playing(), shown[1].1.title);
    assert_eq!(mac.core.queue().context.iter().map(|e| &e.track.title).collect::<Vec<_>>(), shown[2..].iter().map(|(_, t)| &t.title).collect::<Vec<_>>());
}

#[test]
fn a_list_on_screen_hears_of_a_change_and_only_of_that() {
    let mac = Device::mac();
    let live = wait(mac.core.songs(SongList::Uploads, SongOrder::default()));
    let first = wait(live.next()).unwrap().unwrap().count();
    let next = || wait(async { tokio::time::timeout(std::time::Duration::from_millis(300), live.next()).await });
    assert!(next().is_err(), "nothing happened");
    wait(mac.core.pick(mac.song("Dew").as_item()));
    assert!(next().is_err(), "another table is nobody's business");
    let folder = tempfile::tempdir().unwrap();
    std::fs::copy(library().replace("Music", "Gapless/flac1.flac"), folder.path().join("New.flac")).unwrap();
    wait(mac.core.clone().set_music_folders(vec![library(), folder.path().display().to_string()]));
    let change = wait(live.next()).unwrap().unwrap().count();
    assert!(change * 3 < first, "one row, not the list: {change} bytes after {first}");
}

#[test]
fn albums_and_artists_are_what_you_saved_and_your_files_keep_their_own() {
    let fake = Fake::start();
    {
        let mut w = fake.lock();
        let by = serde_json::json!([{ "name": "Lumen", "uri": "spotify:artist:lumen" }]);
        w.spotify_saved_albums.push(serde_json::json!({ "uri": "spotify:album:dusk", "name": "Dusk", "artists": by, "images": [] }));
        w.spotify_followed.push(serde_json::json!({ "uri": "spotify:artist:lumen", "name": "Lumen", "images": [] }));
    }
    let mac = Device::online(&fake);
    wait(mac.core.clone().refresh_library(true)).unwrap();
    assert_eq!((mac.names(Shelf::Albums), mac.names(Shelf::Artists)), (vec!["Dusk".into()], vec!["Lumen".into()]));
    assert_eq!(mac.names(Shelf::UploadedAlbums).len(), 3);
    assert!(!mac.names(Shelf::UploadedArtists).contains(&"Lumen".into()));
    // Off, a service leaves the library; taken out, an album does, there too.
    let p = mac.core.preferences();
    wait(mac.core.clone().set_preferences(Preferences { services_off: vec![Service::Spotify], ..p.clone() }));
    assert!(mac.shelf(Shelf::Albums).is_empty());
    wait(mac.core.clone().set_preferences(p));
    wait(mac.core.set_saved("spotify:album:dusk".into(), false)).unwrap();
    assert!(mac.shelf(Shelf::Albums).is_empty());
    assert_eq!(fake.lock().saved, [("DELETE".to_string(), "spotify:album:dusk".to_string())]);
}

#[test]
fn a_change_a_service_refuses_is_taken_back() {
    let fake = Fake::start();
    let by = serde_json::json!([{ "name": "Lumen", "uri": "spotify:artist:lumen" }]);
    fake.lock().spotify_saved_albums.push(serde_json::json!({ "uri": "spotify:album:refused", "name": "Dusk", "artists": by, "images": [] }));
    let mac = Device::online(&fake);
    wait(mac.core.clone().refresh_library(true)).unwrap();
    assert!(wait(mac.core.set_saved("spotify:album:refused".into(), false)).is_err());
    assert_eq!(mac.names(Shelf::Albums), ["Dusk"]);
}

#[test]
fn an_album_opens_with_what_is_known_then_whole_and_not_again() {
    let fake = Fake::start();
    let song = |n: u32| serde_json::json!({ "uri": format!("spotify:track:d{n}"), "name": format!("Dusk {n}"), "duration_ms": 60_000, "track_number": n, "disc_number": 1,
        "artists": [{ "uri": "spotify:artist:lumen", "name": "Lumen" }] });
    fake.lock().spotify_albums.insert(
        "dusk".into(),
        serde_json::json!({ "uri": "spotify:album:dusk", "name": "Dusk", "release_date": "2019-05-17", "label": "Night Label", "images": [],
            "artists": [{ "uri": "spotify:artist:lumen", "name": "Lumen" }], "tracks": { "items": [song(2), song(1)], "next": null } }),
    );
    let mac = Device::online(&fake);
    assert_eq!(mac.page("spotify:album:dusk"), None);
    let feed = wait(mac.core.clone().page("spotify:album:dusk".into()));
    wait(feed.refresh()).unwrap();
    let p = wait(feed.next()).unwrap().unwrap();
    assert_eq!((p.item.title.as_str(), p.detail.as_str(), p.description.as_deref()), ("Dusk", "2019 · 2 songs · 2 min", Some("℗ Night Label")));
    assert_eq!((p.songs, p.can_download, p.downloaded, p.saved, p.pinned), (2, 2, 0, false, false));
    assert_eq!(mac.titles(Device::of("spotify:album:dusk")), ["Dusk 1", "Dusk 2"]);
    wait(feed.refresh()).unwrap();
    assert_eq!(fake.requests("/spotify/albums/dusk"), 1);
    // Pinned, the page says so by itself.
    wait(mac.core.set_pinned(p.item, true));
    assert!(wait(feed.next()).unwrap().unwrap().pinned);
}

#[test]
fn a_playlist_spotify_keeps_to_itself_comes_over_the_session() {
    let fake = Fake::start();
    fake.lock().closed.insert("mix".into());
    let mac = Device::online(&fake);
    let feed = wait(mac.core.clone().page("spotify:playlist:mix".into()));
    wait(feed.refresh()).unwrap();
    assert_eq!(wait(feed.next()).unwrap().unwrap().item.title, "Made for you");
    assert_eq!(mac.titles(Device::of("spotify:playlist:mix")), ["First Mix", "Second Mix"]);
    // Looked at, not kept: it isn't in the library.
    assert!(mac.shelf(Shelf::Playlists).is_empty());
}

#[test]
fn an_artists_page_opens_with_what_it_said_last() {
    let fake = Fake::start();
    let mac = Device::online(&fake);
    let track = serde_json::json!({ "track": { "uri": "spotify:track:top", "name": "Top", "duration": { "totalMilliseconds": 1000 }, "artists": { "items": [] },
        "albumOfTrack": { "uri": "spotify:album:x", "coverArt": { "sources": [] } } } });
    let overview = serde_json::json!({ "data": { "artistUnion": { "uri": "spotify:artist:lumen", "profile": { "name": "Lumen", "biography": { "text": "From <a>here</a>." } },
        "stats": { "monthlyListeners": 1_234_567, "followers": 9 }, "discography": { "topTracks": { "items": [track] } } } } });
    mac.spotify.answers.lock().unwrap().insert("queryArtistOverview".into(), overview);
    let feed = wait(mac.core.clone().page("spotify:artist:lumen".into()));
    wait(feed.refresh()).unwrap();
    let p = wait(feed.next()).unwrap().unwrap();
    assert_eq!((p.item.title.as_str(), p.detail.as_str()), ("Lumen", "1,234,567 monthly listeners"));
    assert_eq!(p.artist.unwrap().biography.as_deref(), Some("From here."));
    assert_eq!(mac.titles(Device::of("spotify:artist:lumen")), ["Top"]);
    let mac = mac.again();
    assert_eq!(mac.page("spotify:artist:lumen").unwrap().detail, "1,234,567 monthly listeners", "offline too");
}

#[test]
fn pins_show_on_home_in_order() {
    let mac = Device::mac();
    let (morning, night) = (mac.item(Shelf::UploadedAlbums, "Morning Light"), mac.item(Shelf::UploadedAlbums, "Night Drive"));
    wait(mac.core.set_pinned(morning.clone(), true));
    wait(mac.core.set_pinned(night.clone(), true));
    assert_eq!(mac.pins(), ["Morning Light", "Night Drive"]);
    assert_eq!(mac.home().pins[0].art, morning.art, "with its cover here");
    wait(mac.core.set_pinned(night, false));
    assert_eq!(mac.pins(), ["Morning Light"]);
}

#[test]
fn home_hears_of_what_you_played() {
    let mac = Device::mac();
    let feed = wait(mac.core.clone().home());
    assert!(wait(feed.next()).unwrap().unwrap().recents.is_empty());
    let album = mac.item(Shelf::UploadedAlbums, "Night Drive");
    wait(mac.core.clone().play_item(album.id.clone(), false)).unwrap();
    let home = wait(feed.next()).unwrap().unwrap();
    assert_eq!((home.recents[0].title.as_str(), home.artists[0].title.as_str()), ("Night Drive", "Neon Coast"));
}

#[test]
fn lyrics_come_from_beside_the_file_and_from_the_net() {
    let fake = Fake::start();
    let mac = Device::online(&fake);
    let own = wait(mac.core.lyrics(mac.song("Loose Song"))).expect("the .lrc next to the song");
    assert_eq!((own.sync, own.lines[0].text.as_str()), (LyricSync::Line, "First line of the loose song"));
    // Nothing anywhere: remembered, as LRCLIB said so.
    let asked = fake.requests("/lyrics/");
    assert_eq!(wait(mac.core.lyrics(mac.song("Tunnel"))), None);
    assert_eq!(wait(mac.core.lyrics(mac.song("Tunnel"))), None);
    assert_eq!(fake.requests("/lyrics/"), asked + 2);
    // Offline it isn't: the next time finds them.
    fake.lock().offline = true;
    assert_eq!(wait(mac.core.lyrics(mac.song("Dew"))), None);
    fake.lock().offline = false;
    fake.lock().lyrics = Some(serde_json::json!({ "syncedLyrics": "[00:01.00]Dew <00:02.00>falls" }));
    assert!(wait(mac.core.lyrics(mac.song("Dew"))).is_some());
}

#[test]
fn what_you_picked_from_search_is_remembered() {
    let mac = Device::mac();
    let find = |q: &str| wait(mac.core.search_library(q.into(), SearchFilter::All)).remove(0);
    let (song, album) = (find("neon lights"), find("night drive"));
    let names = || wait(mac.core.picked()).into_iter().map(|i| i.title).collect::<Vec<_>>();
    wait(mac.core.pick(song.clone()));
    std::thread::sleep(std::time::Duration::from_millis(2));
    wait(mac.core.pick(album.clone()));
    assert_eq!(names(), [album.title.clone(), song.title.clone()]);
    std::thread::sleep(std::time::Duration::from_millis(2));
    wait(mac.core.pick(song.clone()));
    assert_eq!(names(), [song.title.clone(), album.title.clone()]);
    wait(mac.core.forget_picked(Some(song.id)));
    assert_eq!(names(), [album.title]);
    wait(mac.core.forget_picked(None));
    assert!(names().is_empty());
}

#[test]
fn it_all_works_without_a_network_or_an_account() {
    let d = Device::new(Setup::default());
    assert_eq!(d.home(), Home::default());
    d.scan();
    let r = wait(d.core.clone().search("tunnel".into(), SearchFilter::All));
    assert_eq!(r.items[0].title, "Tunnel");
    assert_eq!(r.problems.iter().map(|p| p.service).collect::<Vec<_>>(), [Service::Spotify, Service::SoundCloud]);
}

#[test]
fn every_row_of_a_list_can_be_read_by_its_place() {
    let d = Device::mac();
    for order in [SongOrder::default(), SongOrder { sort: SongSort::Length, reversed: true, find: "n".into() }] {
        let all: Vec<_> = d.core.listed(SongList::Uploads, order.clone()).into_iter().map(|(k, _)| Some(k)).collect();
        let placed = d.core.placed_songs(SongList::Uploads, order);
        let keys = |at, count| placed.rows(at, count).into_iter().map(|r| r.map(|r| r.key)).collect::<Vec<_>>();
        // Before every key is known, and after.
        for _ in 0..2 {
            assert_eq!(placed.count() as usize, all.len());
            assert_eq!((keys(0, 64), keys(2, 3), keys(99, 4)), (all.clone(), all[2..5].to_vec(), vec![]));
            wait(placed.learn());
        }
    }
    let shelf = d.core.placed_items(Shelf::UploadedAlbums, String::new());
    wait(shelf.learn());
    assert_eq!(shelf.rows(0, 64).into_iter().flatten().map(|i| i.title).collect::<Vec<_>>(), d.names(Shelf::UploadedAlbums));
    let album = d.item(Shelf::UploadedAlbums, "Night Drive");
    assert_eq!(d.core.page_now(album.id.clone()), d.page(&album.id));
}

#[test]
fn a_saved_album_never_opened_is_there_without_asking() {
    let fake = Fake::start();
    let song = |of: &str, n: u32| serde_json::json!({ "uri": format!("spotify:track:{of}{n}"), "name": format!("Dusk {n}"), "duration_ms": 60_000, "track_number": n, "disc_number": 1,
        "artists": [{ "uri": "spotify:artist:lumen", "name": "Lumen" }] });
    let album = |id: &str, next: serde_json::Value| serde_json::json!({ "uri": format!("spotify:album:{id}"), "name": id, "release_date": "2019-05-17", "label": "Night Label", "images": [],
        "artists": [{ "uri": "spotify:artist:lumen", "name": "Lumen" }], "tracks": { "items": [song(id, 1), song(id, 2)], "next": next } });
    fake.lock().spotify_saved_albums.push(album("dusk", serde_json::Value::Null));
    // More songs than come along: fetched on its own, before anyone opens it.
    fake.lock().spotify_saved_albums.push(album("long", "more".into()));
    fake.lock().spotify_albums.insert("long".into(), album("long", serde_json::Value::Null));
    let mac = Device::online(&fake);
    wait(mac.core.clone().refresh_library(true)).unwrap();
    until(8, "the long one", || mac.core.page_now("spotify:album:long".into()).is_some_and(|p| p.description.is_some()));
    fake.lock().offline = true;
    let p = mac.core.page_now("spotify:album:dusk".into()).unwrap();
    assert_eq!((p.songs, p.description.as_deref()), (2, Some("℗ Night Label")));
    assert_eq!(fake.requests("/spotify/albums/dusk"), 0);
}
