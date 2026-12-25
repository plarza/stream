//! Devices of one person, on one account.

use aza_sync::fake::Node;
use stream_core::*;

use crate::device::{Device, Ear, until, wait};
use crate::downloads::{mac_and_phone, now};

fn two() -> (Device, Device, Node) {
    let node = Node::new(now(), 1 << 23);
    let (a, b) = (Device::mac(), Device::mac());
    a.join(&node, 1);
    b.join(&node, 2);
    (a, b, node)
}

#[test]
fn pins_follow_you_whichever_device_made_them() {
    let (a, b, _node) = two();
    wait(a.core.set_pinned(a.item(Shelf::UploadedAlbums, "Night Drive"), true));
    until(16, "the pin", || b.pins() == ["Night Drive"]);
    wait(b.core.set_pinned(b.song("Tunnel").as_item(), true));
    until(16, "the song's pin", || a.pins() == ["Night Drive", "Tunnel"]);
    // It's this device's own file, and goes from either.
    let shown = a.home().pins.remove(1);
    assert_eq!(shown.id, a.song("Tunnel").id);
    wait(a.core.set_pinned(shown, false));
    until(16, "it to go", || b.pins() == ["Night Drive"]);
}

#[test]
fn settings_and_sign_ins_follow_you_and_defaults_dont() {
    let node = Node::new(now(), 1 << 23);
    let a = Device::mac();
    a.join(&node, 1);
    wait(a.core.clone().set_spotify_client_id(" 0123456789abcdef ".into()));
    wait(a.core.clone().set_lastfm_key("key".into(), "secret".into()));
    wait(a.core.clone().set_preferences(Preferences { autoplay: false, services_off: vec![Service::SoundCloud], ..a.core.preferences() }));
    wait(a.core.clone().set_app_preference("appearance".into(), Some("\"dark\"".into())));
    // A new device takes them over its own defaults.
    let b = Device::mac();
    b.join(&node, 2);
    until(16, "the settings", || b.core.app_preferences().contains_key("appearance") && !b.core.preferences().autoplay && b.core.account().lastfm_key);
    assert_eq!(b.core.account().spotify_client_id.as_deref(), Some("0123456789abcdef"));
    assert_eq!(b.core.preferences().services_off, [Service::SoundCloud]);
    // Back to its default there is back to it here.
    wait(b.core.clone().set_preferences(Preferences { autoplay: true, ..b.core.preferences() }));
    wait(b.core.clone().set_app_preference("appearance".into(), None));
    until(16, "the defaults", || a.core.preferences().autoplay && a.core.app_preferences().is_empty());
    assert_eq!(a.core.preferences().services_off, [Service::SoundCloud]);
}

#[test]
fn plays_and_whats_playing_follow_you() {
    let (mac, phone, _node) = mac_and_phone();
    let mut ear = Ear::on(&mac, 44_100);
    mac.play(SongList::These { ids: vec![mac.song("Tunnel").id, mac.song("Dew").id] }, None);
    ear.hear(44_100 * 4);
    until(16, "the play on the iPhone", || phone.core.plays().iter().any(|p| p.track.title == "Tunnel" && p.playable && p.device == "Mac"));
    mac.core.pause();
    // The iPhone puts it up, paused where the Mac is.
    until(16, "the song on the iPhone", || phone.playing() == "Tunnel" && phone.core.position_ms().abs_diff(mac.core.position_ms()) < 50);
    assert_eq!(phone.core.state().status, PlaybackStatus::Paused);
    let mut there = Ear::on(&phone, 44_100);
    phone.core.resume();
    there.hear(4096);
    // It plays there now: what the Mac does next doesn't stop it.
    mac.core.next();
    until(16, "word of it", || mac.playing() == "Dew");
    std::thread::sleep(std::time::Duration::from_millis(700));
    assert_eq!(phone.playing(), "Tunnel");
}

#[test]
fn a_file_that_goes_here_goes_there_unless_another_device_has_it() {
    let (mac, phone, _node) = mac_and_phone();
    assert_eq!(phone.status().songs, 8);
    wait(mac.core.clone().set_music_folders(vec![]));
    until(16, "the songs to go", || phone.songs(SongList::Uploads).is_empty());
    assert!(phone.shelf(Shelf::UploadedAlbums).is_empty() && phone.shelf(Shelf::UploadedArtists).is_empty());
}

#[test]
fn a_new_device_has_the_whole_library_in_a_few_requests() {
    let (_mac, _phone, node) = mac_and_phone();
    let new = Device::phone();
    let log = node.client(3);
    wait(async { new.core.follow("me".into(), log.clone()) });
    until(16, "the library", || new.songs(SongList::Uploads).len() == 8);
    assert!(log.traffic().requests < 32, "{:?} requests, covers and all", log.traffic().requests);
}

#[test]
fn another_account_isnt_mixed_into_this_one() {
    let node = Node::new(now(), 1 << 23);
    let a = Device::mac();
    a.join(&node, 1);
    until(16, "the files to go", || wait(a.core.all_sent()) && a.status().to_send == 0);
    let log = node.client(2);
    wait(async { a.core.follow("somebody else".into(), log) });
    until(8, "it to be refused", || a.status().problem.is_some_and(|p| p.contains("another account")));
}

#[test]
fn signed_out_the_accounts_songs_go_and_another_account_starts_afresh() {
    let (mac, phone, _node) = mac_and_phone();
    assert!(phone.core.is_for("ada").unwrap() && mac.core.is_for("ada").unwrap());
    wait(phone.core.set_pinned(phone.item(Shelf::UploadedAlbums, "Night Drive"), true));
    wait(phone.core.disconnect());
    assert!(phone.songs(SongList::Uploads).is_empty() && phone.shelf(Shelf::UploadedAlbums).is_empty());
    wait(mac.core.disconnect());
    assert_eq!(mac.songs(SongList::Uploads).len(), 8, "a device keeps its own files");
    // Somebody else on the same Mac: the folders are the Mac's, the rest is theirs.
    assert!(!mac.core.is_for("bo").unwrap());
    let mac = mac.again();
    mac.scan();
    assert_eq!((mac.songs(SongList::Uploads).len(), mac.pins().len(), mac.core.plays().len()), (8, 0, 0));
    assert!(mac.core.is_for("bo").unwrap());
    // And back.
    assert!(!mac.core.is_for("ada").unwrap());
    assert!(mac.again().core.is_for("ada").unwrap());
}
