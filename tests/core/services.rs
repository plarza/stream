//! Spotify, SoundCloud and your own files side by side: SoundCloud without an account,
//! each song once in search as its best copy, and services turned off.

use stream_core::*;

use crate::device::{Device, until};
use crate::fake::{Fake, SOUNDCLOUD_TOKEN, soundcloud_track, spotify_track};
use crate::playback::{OUTPUT, listen, playing};
use crate::playlists::tokio_block;

fn world() -> Fake {
    let fake = Fake::start();
    {
        let mut w = fake.world.lock();
        w.spotify.push(spotify_track("tunnel", "Tunnel", "Neon Coast", 6000, "USNC10000002"));
        w.soundcloud.push(soundcloud_track(12, "Neon Coast - Tunnel", "neoncoast", 6000, None, false));
        w.soundcloud.push(soundcloud_track(13, "Tunnel Vision (Live)", "tv", 6000, None, false));
        // A label's release: SoundCloud only has it encrypted.
        w.soundcloud.push(soundcloud_track(14, "Overpass", "Neon Coast", 6000, Some("USNC10000003"), true));
    }
    fake
}

fn search(d: &Device, q: &str) -> SearchResults {
    tokio_block(d.core.clone().search(q.into(), SearchFilter::All))
}

fn ids(r: &SearchResults) -> Vec<&str> {
    r.items.iter().map(|i| i.id.as_str()).collect()
}

#[test]
fn search_shows_each_song_once_as_its_best_copy() {
    let fake = world();
    let mac = Device::online(&fake);
    let r = search(&mac, "tunnel");
    assert!(r.problems.is_empty(), "{:?}", r.problems);
    // Your FLAC beats Spotify's Ogg and SoundCloud's AAC of the same song; the live take is another song.
    let found = ids(&r);
    assert!(found.iter().any(|i| i.starts_with("local:")), "{found:?}");
    assert!(!found.contains(&"spotify:track:tunnel") && !found.contains(&"soundcloud:track:12"), "{found:?}");
    assert!(found.contains(&"soundcloud:track:13"), "{found:?}");
    assert_eq!(r.items.iter().filter(|i| i.kind == ItemKind::Track && i.title.contains("Tunnel") && !i.title.contains("Live")).count(), 1);

    // Without your files, Spotify's Ogg 320 beats SoundCloud's AAC 160.
    mac.core.set_settings(Preferences { services_off: vec![Service::Files], ..mac.core.settings() });
    let found = ids(&search(&mac, "tunnel")).into_iter().map(str::to_string).collect::<Vec<_>>();
    assert!(found.contains(&"spotify:track:tunnel".to_string()) && !found.contains(&"soundcloud:track:12".to_string()), "{found:?}");

    // Off, a service isn't asked at all.
    let asked = fake.requests("/spotify/search");
    mac.core.set_settings(Preferences { services_off: vec![Service::Files, Service::Spotify], ..mac.core.settings() });
    let r = search(&mac, "tunnel");
    assert!(r.items.iter().all(|i| i.source == Source::SoundCloud), "{:?}", ids(&r));
    assert!(ids(&r).contains(&"soundcloud:track:12"));
    assert_eq!(fake.requests("/spotify/search"), asked);
}

#[test]
fn a_soundcloud_release_spotify_has_shows_as_spotifys_even_when_its_search_left_it_out() {
    let fake = Fake::start();
    {
        let mut w = fake.world.lock();
        // The single and the album: one song on Spotify.
        w.spotify.push(spotify_track("bound2", "Bound 2", "Kanye West", 229000, "USUM71307523"));
        w.spotify.push(spotify_track("bound2album", "Bound 2", "Kanye West", 229000, "USUM71307523"));
        // The label's upload, which Spotify's search for these words doesn't find.
        w.soundcloud.push(soundcloud_track(41, "Bound 2 (Album Version (Explicit))", "Kanye West", 229000, Some("USUM71307523"), true));
        // A release Spotify doesn't have, and an upload only SoundCloud has.
        w.soundcloud.push(soundcloud_track(42, "Lost Album Version", "Label Act", 200000, Some("QZ0000000099"), false));
        w.soundcloud.push(soundcloud_track(43, "Album Version Freestyle", "someone", 90000, None, false));
    }
    let mac = Device::online(&fake);
    let r = search(&mac, "album version");
    assert!(r.problems.is_empty(), "{:?}", r.problems);
    let found = ids(&r);
    assert!(found.iter().any(|i| i.starts_with("spotify:track:bound2")), "{found:?}");
    assert!(!found.contains(&"soundcloud:track:41"), "{found:?}");
    assert!(found.contains(&"soundcloud:track:42") && found.contains(&"soundcloud:track:43"), "{found:?}");

    // Known now, found or not: searching again asks Spotify only its own search.
    let asked = fake.requests("/spotify/search");
    let again = search(&mac, "album version");
    assert_eq!(ids(&again), found);
    assert_eq!(fake.requests("/spotify/search"), asked + 1);

    // Spotify's two copies of it, and SoundCloud's, are one result.
    let r = search(&mac, "bound 2");
    assert_eq!(r.items.iter().filter(|i| i.kind == ItemKind::Track && i.title.starts_with("Bound 2")).count(), 1, "{:?}", ids(&r));
    assert_eq!(r.items.iter().find(|i| i.title.starts_with("Bound 2")).map(|i| i.source), Some(Source::Spotify));
}

#[test]
fn an_artists_name_finds_the_artist_then_their_songs_not_everything_named_after_them() {
    let fake = Fake::start();
    {
        let mut w = fake.world.lock();
        let artist = |id: &str, name: &str| serde_json::json!({ "uri": format!("spotify:artist:{id}"), "name": name, "images": [] });
        w.spotify_artists.push(artist("kanyewest", "Kanye West"));
        w.spotify_artists.push(artist("lover", "Kanye West Lover"));
        w.spotify_artists.push(artist("kanman", "Kanye West for KanMan Productions, Inc. and Krazy Kat Catalogue, Inc."));
        for (id, title) in [("outofmymind", "OUT OF MY MIND"), ("mercy", "Mercy"), ("famous", "Famous"), ("runaway", "Runaway"), ("bound2", "Bound 2")] {
            w.spotify.push(spotify_track(id, title, "Kanye West", 200000, &format!("USUM7{id}")));
        }
        w.spotify_playlists_found.push(serde_json::json!({ "uri": "spotify:playlist:best", "name": "The Best of Kanye West", "owner": { "display_name": "Yeezzyy" }, "images": [] }));
        for (id, name) in [("pod1", "kanye west"), ("pod2", "KANYE WEST")] {
            w.spotify_shows.push(serde_json::json!({ "uri": format!("spotify:show:{id}"), "name": name, "publisher": "someone", "images": [] }));
        }
        w.soundcloud_users.push(serde_json::json!({ "kind": "user", "id": 88, "username": "Kanye West", "followers_count": 12 }));
    }
    let mac = Device::online(&fake);
    let r = search(&mac, "kanye west");
    let found = ids(&r);
    assert_eq!(found.first(), Some(&"spotify:artist:kanyewest"), "{found:?}");
    let at = |id: &str| found.iter().position(|s| *s == id).unwrap_or_else(|| panic!("{id} missing from {found:?}"));
    // Every song comes before what's only named after him: podcasts, other accounts.
    let last_song = ["outofmymind", "mercy", "famous", "runaway", "bound2"].iter().map(|s| at(&format!("spotify:track:{s}"))).max().unwrap();
    for named in ["spotify:show:pod1", "spotify:show:pod2", "spotify:artist:lover", "spotify:artist:kanman", "soundcloud:artist:88"] {
        assert!(at(named) > last_song, "{named} before a song: {found:?}");
    }
    // His songs in Spotify's order.
    let songs: Vec<&str> = r.items.iter().filter(|i| i.kind == ItemKind::Track).map(|i| i.id.as_str()).collect();
    assert_eq!(songs, ["spotify:track:outofmymind", "spotify:track:mercy", "spotify:track:famous", "spotify:track:runaway", "spotify:track:bound2"]);
}

#[test]
fn search_puts_what_you_typed_first_whichever_service_has_it() {
    let fake = Fake::start();
    {
        let mut w = fake.world.lock();
        // As Spotify answers it: its nearest song first, then ones that share a word or two.
        w.spotify.push(spotify_track("shah", "Who Will Find Me - Original Summer Sunrise Mix", "DJ Shah", 6000, "DE0000000003"));
        w.spotify.push(spotify_track("fall", "When Will You Fall For Me", "Vika & Linda", 6000, "AU0000000001"));
        w.spotify.push(spotify_track("found", "You Will Be Found", "Ben Platt", 6000, "US0000000002"));
        w.soundcloud.push(soundcloud_track(21, "Who Will Find Me", "K.ONE", 6000, None, false));
        w.soundcloud.push(soundcloud_track(22, "Etenee x Who Will Find Me", "Real José", 6000, None, false));
    }
    let mac = Device::online(&fake);
    let r = search(&mac, "who will find me kone");
    let songs: Vec<&str> = r.items.iter().filter(|i| i.kind == ItemKind::Track).map(|i| i.id.as_str()).collect();
    assert_eq!(songs.first(), Some(&"soundcloud:track:21"), "{songs:?}");
    // SoundCloud's other near match before Spotify's loose ones, Spotify's in its order, nothing dropped.
    let at = |id: &str| songs.iter().position(|s| *s == id).unwrap_or_else(|| panic!("{id} missing from {songs:?}"));
    assert!(at("soundcloud:track:22") < at("spotify:track:fall"), "{songs:?}");
    assert!(at("spotify:track:shah") < at("spotify:track:found"), "{songs:?}");

    // Typed the way it's written, or with a slip, it's the same song.
    for q in ["who will find me k.one", "who will find me k one", "who wil find me kone"] {
        let first = search(&mac, q).items.into_iter().find(|i| i.kind == ItemKind::Track).map(|i| i.id);
        assert_eq!(first.as_deref(), Some("soundcloud:track:21"), "{q}");
    }
}

#[test]
fn accounts_and_uploads_that_only_share_a_songs_name_come_after_the_song() {
    let fake = Fake::start();
    {
        let mut w = fake.world.lock();
        w.spotify.push(spotify_track("sicko", "SICKO MODE", "Travis Scott", 312000, "USSM11806475"));
        let mut real = soundcloud_track(31, "SICKO MODE", "Travis Scott", 312000, None, false);
        real["playback_count"] = 71_713_494.into();
        w.soundcloud.push(real);
        let mut cover = soundcloud_track(32, "Sicko mode", "someone", 150000, None, false);
        cover["playback_count"] = 412.into();
        w.soundcloud.push(cover);
        w.soundcloud_users.push(serde_json::json!({ "kind": "user", "id": 77, "username": "sicko mode", "followers_count": 153 }));
        // Spotify has an artist by that name too, who isn't who the song is by.
        w.spotify_artists.push(serde_json::json!({ "uri": "spotify:artist:sickomode", "name": "Sicko Mode", "images": [] }));
    }
    let mac = Device::online(&fake);
    let r = search(&mac, "sicko mode");
    let found = ids(&r);
    // The song both services have, once; then what only SoundCloud has, as SoundCloud ranks it.
    assert_eq!(found.first(), Some(&"spotify:track:sicko"), "{found:?}");
    assert!(!found.contains(&"soundcloud:track:31"), "{found:?}");
    let at = |id: &str| found.iter().position(|s| *s == id).unwrap_or_else(|| panic!("{id} missing from {found:?}"));
    assert!(at("soundcloud:track:32") > 0 && at("soundcloud:artist:77") > 0 && at("spotify:artist:sickomode") > 0, "{found:?}");
}

#[test]
fn services_turned_off_follow_you_to_your_other_devices() {
    let a = Device::mac();
    let b = Device::mac();
    a.core.set_settings(Preferences { services_off: vec![Service::SoundCloud], ..a.core.settings() });
    a.sync_to(&b);
    assert_eq!(b.core.settings().services_on(), [Service::Files, Service::Spotify]);
}

#[test]
fn soundcloud_finds_its_client_id_again_when_it_changes() {
    let fake = world();
    let mac = Device::online(&fake);
    assert!(search(&mac, "tunnel").items.iter().any(|i| i.source == Source::SoundCloud));
    fake.world.lock().client_id = "turnedover0000000002".into();
    let r = search(&mac, "tunnel");
    assert!(r.problems.is_empty(), "{:?}", r.problems);
    assert!(r.items.iter().any(|i| i.source == Source::SoundCloud));
    assert_eq!(fake.requests("/sc-web/assets/49-app.js"), 2);
}

#[test]
fn a_soundcloud_song_plays_without_an_account() {
    let _out = OUTPUT.lock();
    let fake = world();
    let mac = Device::online(&fake);
    mac.core.set_output_rate(44_100);
    // Only SoundCloud, or search shows your FLAC of the same song instead.
    mac.core.set_settings(Preferences { services_off: vec![Service::Files, Service::Spotify], ..mac.core.settings() });
    let item = search(&mac, "tunnel").items.into_iter().find(|i| i.id == "soundcloud:track:12").expect("the upload");
    tokio_block(mac.core.clone().play_item(item, false)).unwrap();
    until(5, "the upload to play", || playing(&mac) == "Neon Coast - Tunnel" && mac.core.player_state().status == PlaybackStatus::Playing);
    listen(1000);
    assert!(mac.core.position_ms() > 0, "position didn't move");
    assert_eq!(mac.core.player_state().track.unwrap().quality, "AAC 160");
    assert!(mac.events.messages.lock().is_empty(), "{:?}", mac.events.messages.lock());
}

#[test]
fn an_encrypted_soundcloud_song_plays_from_your_files() {
    let _out = OUTPUT.lock();
    let fake = world();
    let mac = Device::online(&fake);
    mac.core.set_output_rate(44_100);
    // Search shows your FLAC of it while your files are on; this is the SoundCloud copy, played.
    mac.core.set_settings(Preferences { services_off: vec![Service::Files], ..mac.core.settings() });
    let item = search(&mac, "overpass").items.into_iter().find(|i| i.id == "soundcloud:track:14").expect("the release");
    mac.core.set_settings(Preferences { services_off: vec![], ..mac.core.settings() });
    tokio_block(mac.core.clone().play_item(item, false)).unwrap();
    until(5, "it to play", || mac.core.player_state().status == PlaybackStatus::Playing);
    listen(1000);
    assert!(mac.core.position_ms() > 0, "position didn't move");
    assert!(mac.events.messages.lock().is_empty(), "{:?}", mac.events.messages.lock());
    assert_eq!(fake.requests("/cdn/"), 0, "the encrypted stream isn't fetched");
}

#[test]
fn signed_in_to_soundcloud_once_is_signed_in_everywhere() {
    let fake = world();
    fake.world.lock().soundcloud_playlists.insert(31, ("Night Drives".into(), vec![12]));
    let a = Device::online(&fake);
    let b = Device::online(&fake);
    assert!(tokio_block(a.core.clone().soundcloud_sign_in("wrong".into())).is_err());
    assert_eq!(a.core.account().soundcloud_user, None);
    tokio_block(a.core.clone().soundcloud_sign_in(SOUNDCLOUD_TOKEN.into())).unwrap();
    let playlists = |d: &Device| d.core.section(LibrarySection::Playlists, 0, 100).into_iter().filter(|i| i.source == Source::SoundCloud).count();
    until(5, "SoundCloud playlists", || playlists(&a) == 1);
    a.sync_to(&b);
    assert_eq!(b.core.account().soundcloud_user.as_deref(), Some("aiden-sc"));

    a.core.soundcloud_sign_out();
    assert_eq!(playlists(&a), 0);
    a.sync_to(&b);
    assert_eq!(b.core.account().soundcloud_user, None);
}
