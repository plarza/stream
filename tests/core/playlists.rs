//! Your own playlists, and their copies on Spotify and SoundCloud.

use aza_sync::fake::Node;
use stream_core::*;

use crate::device::{Device, until, wait};
use crate::downloads::now;
use crate::fake::{Fake, SOUNDCLOUD_TOKEN, soundcloud_track, spotify_track};

fn these(d: &Device, songs: &[&str]) -> SongList {
    SongList::These { ids: songs.iter().map(|t| d.song(t).id).collect() }
}

fn make(d: &Device, name: &str, copies: &[Service], songs: &[&str]) -> Item {
    wait(d.core.clone().create_playlist(name.into(), copies.to_vec(), Some(these(d, songs)))).unwrap()
}

fn titles(d: &Device, id: &str) -> Vec<String> {
    d.titles(Device::of(id))
}

fn take_out(d: &Device, id: &str, at: usize) {
    wait(d.core.clone().remove_songs(id.into(), vec![d.keys(Device::of(id)).remove(at)]));
}

fn copy(d: &Device, id: &str, s: Service) -> PlaylistCopy {
    d.page(id).unwrap().copies.into_iter().find(|c| c.service == s).unwrap()
}

#[test]
fn a_playlist_is_made_and_edited() {
    let d = Device::mac();
    let list = make(&d, "Late", &[], &["Tunnel", "Sunrise", "Tunnel"]);
    assert_eq!(titles(&d, &list.id), ["Tunnel", "Sunrise", "Tunnel"], "a song may be in it twice");
    let shown = d.item(Shelf::Playlists, "Late");
    assert_eq!((shown.subtitle.as_str(), &shown.art), ("3 songs", &d.song("Tunnel").art));
    take_out(&d, &list.id, 0);
    wait(d.core.clone().add_songs(list.id.clone(), these(&d, &["Dew", "Kettle"]))).unwrap();
    let keys = d.keys(Device::of(&list.id));
    wait(d.core.clone().move_song(list.id.clone(), keys[3].clone(), Some(keys[0].clone())));
    assert_eq!(titles(&d, &list.id), ["Kettle", "Sunrise", "Tunnel", "Dew"]);
    wait(d.core.clone().rename(list.id.clone(), "  Later ".into()));
    // A newer one is before it.
    make(&d, "New", &[], &[]);
    assert_eq!(d.names(Shelf::Playlists), ["New", "Later"]);
    // Found by any part of its name.
    assert_eq!(wait(d.core.search_library("ate".into(), SearchFilter::Playlists))[0].title, "Later");
    wait(d.core.delete(list.id.clone()));
    assert_eq!(d.names(Shelf::Playlists), ["New"]);
    assert!(titles(&d, &list.id).is_empty() && d.page(&list.id).is_none());
}

#[test]
fn a_playlist_is_on_your_other_devices_and_both_ones_edits_stay() {
    let node = Node::new(now(), 1 << 23);
    let (a, b) = (Device::mac(), Device::mac());
    a.join(&node, 1);
    let list = make(&a, "Both", &[], &["Tunnel"]);
    b.join(&node, 2);
    until(16, "it to come", || titles(&b, &list.id) == ["Tunnel"]);
    // Neither hears of the other.
    a.core.unfollow();
    b.core.unfollow();
    wait(a.core.clone().add_songs(list.id.clone(), these(&a, &["Dew"]))).unwrap();
    wait(b.core.clone().add_songs(list.id.clone(), these(&b, &["Kettle"]))).unwrap();
    wait(b.core.clone().rename(list.id.clone(), "Later".into()));
    take_out(&b, &list.id, 0);
    a.join(&node, 1);
    b.join(&node, 2);
    until(16, "both to have every song", || {
        let (mut x, y) = (titles(&a, &list.id), titles(&b, &list.id));
        let same = x == y;
        x.sort();
        same && x == ["Dew", "Kettle"]
    });
    assert_eq!(a.names(Shelf::Playlists), ["Later"]);
    wait(a.core.delete(list.id));
    until(16, "it to go there too", || b.names(Shelf::Playlists).is_empty());
}

/// Spotify has Tunnel and Dew, and SoundCloud has Tunnel twice (the real one and a remix),
/// as uploads titled the way people title them.
fn world() -> Fake {
    let fake = Fake::start();
    {
        let mut w = fake.lock();
        w.spotify.push(spotify_track("tunnel", "Tunnel", "Neon Coast", 6000, "USNC10000002"));
        w.spotify.push(spotify_track("dew", "Dew", "Ada Field", 6000, "USAF10000002"));
        w.soundcloud.push(soundcloud_track(11, "Neon Coast - Tunnel (Remix)", "dj someone", 6000, None, false));
        w.soundcloud.push(soundcloud_track(12, "Neon Coast - Tunnel", "neoncoast", 6100, None, false));
    }
    fake
}

#[test]
fn a_playlist_is_kept_on_spotify_and_soundcloud() {
    let fake = world();
    let mac = Device::online(&fake);
    wait(mac.core.clone().soundcloud_sign_in(SOUNDCLOUD_TOKEN.into())).unwrap();
    assert_eq!(mac.core.account().soundcloud_user.as_deref(), Some("aiden-sc"));

    let list = make(&mac, "Drive", &[Service::Spotify, Service::SoundCloud], &["Tunnel", "Sunrise"]);
    wait(mac.core.clone().refresh_library(true)).unwrap();

    // Each service has the songs it has, found by title, artist and length, and not the remix.
    {
        let w = fake.lock();
        let (name, songs) = w.spotify_playlists.values().next().expect("a Spotify playlist");
        assert_eq!((name.as_str(), songs.as_slice()), ("Drive", ["spotify:track:tunnel".to_string()].as_slice()));
        let (name, songs) = w.soundcloud_playlists.values().next().expect("a SoundCloud playlist");
        assert_eq!((name.as_str(), songs.as_slice()), ("Drive", [12].as_slice()));
    }
    let sp = copy(&mac, &list.id, Service::Spotify);
    assert_eq!((sp.on, sp.found, sp.total, sp.problem), (true, 1, 2, None));
    // The copies don't show again in Library.
    let lists: Vec<String> = mac.names(Shelf::Playlists);
    assert_eq!(lists, ["Drive"]);

    // Added on Spotify: it comes here, and goes on to SoundCloud (which doesn't have it).
    fake.lock().spotify_playlists.values_mut().next().unwrap().1.push("spotify:track:dew".into());
    wait(mac.core.clone().refresh_library(true)).unwrap();
    assert_eq!(titles(&mac, &list.id), ["Tunnel", "Sunrise", "Dew"]);
    // Each song plays from its best copy: your FLAC of Tunnel, but Spotify's Ogg 320 of Dew
    // over your MP3.
    let tracks = mac.songs(Device::of(&list.id));
    assert_eq!((tracks[0].source, tracks[2].source), (Source::Local, Source::Spotify));

    // Taken out here: gone from both.
    take_out(&mac, &list.id, 0);
    wait(mac.core.clone().refresh_library(true)).unwrap();
    let w = fake.lock();
    assert_eq!(w.spotify_playlists.values().next().unwrap().1, ["spotify:track:dew"]);
    assert!(w.soundcloud_playlists.values().next().unwrap().1.is_empty());
}

#[test]
fn a_copy_deleted_on_spotify_stops_being_kept() {
    let fake = world();
    let mac = Device::online(&fake);
    let list = make(&mac, "Gone", &[Service::Spotify], &["Tunnel"]);
    wait(mac.core.clone().refresh_library(true)).unwrap();
    fake.lock().spotify_playlists.clear();
    wait(mac.core.clone().refresh_library(true)).unwrap();
    let sp = copy(&mac, &list.id, Service::Spotify);
    assert!(!sp.on && sp.id.is_none(), "{sp:?}");
    assert!(sp.problem.is_some_and(|p| p.contains("deleted")));
    assert_eq!(titles(&mac, &list.id), ["Tunnel"]);
}

#[test]
fn a_playlist_comes_in_from_its_link() {
    let fake = world();
    {
        let mut w = fake.lock();
        w.spotify_playlists.insert("37i9dQ".into(), ("Their Mix".into(), vec!["spotify:track:tunnel".into(), "spotify:track:dew".into()]));
        w.soundcloud_playlists.insert(77, ("Uploads I like".into(), vec![12]));
    }
    let mac = Device::online(&fake);
    let list = wait(mac.core.clone().import_from_link("https://open.spotify.com/playlist/37i9dQ?si=abc".into(), vec![])).unwrap();
    assert_eq!(list.title, "Their Mix");
    assert!(list.id.starts_with("stream:playlist:"));
    assert_eq!(titles(&mac, &list.id), ["Tunnel", "Dew"]);
    // Tunnel is one of your files, in FLAC: it plays from there. Dew sounds better on Spotify than your MP3.
    let tracks = mac.songs(Device::of(&list.id));
    assert_eq!((tracks[0].source, tracks[1].source), (Source::Local, Source::Spotify));

    let sc = wait(mac.core.clone().import_from_link("https://soundcloud.com/someone/sets/77".into(), vec![])).unwrap();
    assert_eq!((sc.title.as_str(), titles(&mac, &sc.id)), ("Uploads I like", vec!["Neon Coast - Tunnel".to_string()]));

    let bad = wait(mac.core.clone().import_from_link("https://example.com/whatever".into(), vec![]));
    assert!(bad.unwrap_err().to_string().contains("Spotify or SoundCloud"));
}
