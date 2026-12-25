//! Songs kept on a device: your files from your other devices, and Spotify's.

use std::sync::atomic::Ordering::SeqCst;

use aza_sync::fake::Node;
use stream_core::*;

use crate::device::{Device, Ear, library, until, wait};
use crate::fake::Fake;

/// A Mac whose files are in its account, and an iPhone on the same one.
pub fn mac_and_phone() -> (Device, Device, Node) {
    let node = Node::new(now(), 1 << 23);
    let mac = Device::mac();
    mac.join(&node, 1);
    until(16, "the Mac's files to be in the account", || mac.status().to_send == 0 && node.files() >= 8);
    let phone = Device::phone();
    phone.join(&node, 2);
    until(16, "the songs on the iPhone", || phone.songs(SongList::Uploads).len() == 8);
    // Word that a song is there may come after the song itself.
    until(16, "word that the files are there", || wait(phone.core.all_sent()));
    (mac, phone, node)
}

pub fn now() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_millis() as u64
}

fn night(d: &Device) -> SongList {
    Device::of(&d.item(Shelf::UploadedAlbums, "Night Drive").id)
}

#[test]
fn a_song_from_another_device_shows_streams_and_downloads() {
    let (mac, phone, _node) = mac_and_phone();
    let song = phone.song("Tunnel");
    assert!(song.remote && !song.downloaded);
    // Its cover came by itself.
    let cover = std::path::Path::new(&wait(phone.core.folders()).covers).join(song.art.as_ref().unwrap());
    until(8, "the cover", || cover.exists());
    let mut ear = Ear::on(&phone, 44_100);
    phone.play(SongList::These { ids: vec![song.id.clone()] }, None);
    ear.hear_out(&phone);
    let mut there = Ear::on(&mac, 44_100);
    mac.play(SongList::These { ids: vec![mac.song("Tunnel").id] }, None);
    there.hear_out(&mac);
    assert_eq!(ear.left, there.left, "the same sound as on the Mac, to the bit");
    assert_eq!(wait(phone.core.file_path(song.id)), None, "only streamed");

    wait(phone.core.clone().download(night(&phone))).unwrap();
    until(16, "the album", || phone.songs(night(&phone)).iter().all(|t| t.downloaded));
    until(4, "the queue to empty", || phone.core.download_status() == DownloadStatus::default());
    assert_eq!(phone.titles(SongList::Downloaded).len(), 4);
    let file = phone.downloads().join("Neon Coast - Night Drive/01 Neon Lights.flac");
    assert_eq!(std::fs::read(file).unwrap(), std::fs::read(format!("{}/Neon Coast - Night Drive/01 Neon Lights.flac", library())).unwrap());
    let page = phone.page(&phone.item(Shelf::UploadedAlbums, "Night Drive").id).unwrap();
    assert_eq!((page.can_download, page.downloaded, page.item.downloaded), (4, 4, true));
}

#[test]
fn downloads_move_with_their_folder_and_leave_none_behind() {
    let (_mac, phone, _node) = mac_and_phone();
    wait(phone.core.clone().download(night(&phone))).unwrap();
    until(16, "the album", || phone.titles(SongList::Downloaded).len() == 4);
    let (from, elsewhere) = (phone.downloads(), tempfile::tempdir().unwrap());
    let to = elsewhere.path().join("Stream");
    wait(phone.core.clone().set_downloads_folder(to.display().to_string()));
    let song = phone.song("Neon Lights").id;
    assert_eq!(wait(phone.core.file_path(song.clone())), Some(to.join("Neon Coast - Night Drive/01 Neon Lights.flac").display().to_string()));
    assert!(!from.join("Neon Coast - Night Drive").exists());
    wait(phone.core.remove_download(night(&phone)));
    assert!(!to.join("Neon Coast - Night Drive").exists(), "no empty folder stays");
    assert_eq!(wait(phone.core.file_path(song)), None);
    assert!(phone.songs(SongList::Downloaded).is_empty());
}

#[test]
fn a_download_waits_out_the_network_goes_on_after_a_restart_and_can_be_stopped() {
    let fake = Fake::start();
    for (id, t) in [("a", "A"), ("b", "B"), ("c", "C")] {
        fake.lock().spotify.push(crate::fake::spotify_track(id, t, "Neon Coast", 726, id));
    }
    let d = Device::online(&fake);
    wait(d.core.clone().search("a b c neon".into(), SearchFilter::Songs));
    let ids: Vec<String> = ["a", "b", "c"].iter().map(|i| format!("spotify:track:{i}")).collect();
    d.spotify.shut.store(true, SeqCst);
    d.spotify.live.store(false, SeqCst);
    wait(d.core.clone().download(SongList::These { ids: ids.clone() })).unwrap();
    until(4, "the first to be tried", || d.core.download_status().current.is_some());
    let s = d.core.download_status();
    assert_eq!((s.current.as_ref(), s.queued.as_slice(), s.total), (Some(&ids[0]), &ids[1..], 3));
    // One of them after all not.
    wait(d.core.remove_download(SongList::These { ids: vec![ids[1].clone()] }));
    // The app is gone meanwhile.
    d.spotify.shut.store(false, SeqCst);
    d.spotify.refusals.store(1, SeqCst);
    let d = d.again();
    until(16, "the rest", || {
        d.core.clone().wake();
        d.titles(SongList::Downloaded).len() == 2
    });
    let file = wait(d.core.file_path(ids[0].clone())).unwrap();
    assert!(file.ends_with("Spotify/Neon Coast - A [a].ogg"), "{file}");
    assert!(d.events.said().is_empty(), "{:?}", d.events.said());
}

#[test]
fn your_files_are_sent_from_where_they_are_and_one_that_went_goes_once_its_back() {
    let node = Node::new(now(), 1 << 23);
    let folder = tempfile::tempdir().unwrap();
    let from = std::path::Path::new(&library()).join("Neon Coast - Night Drive");
    for f in ["01 Neon Lights.flac", "02 Tunnel.flac"] {
        std::fs::copy(from.join(f), folder.path().join(f)).unwrap();
    }
    let mac = Device::new(Default::default());
    wait(mac.core.clone().set_music_folders(vec![folder.path().display().to_string()]));
    until(8, "two songs", || mac.songs(SongList::Uploads).len() == 2 && !mac.status().scanning);
    // Gone between the scan and the sending, as when a disk is pulled out.
    std::fs::rename(folder.path().join("02 Tunnel.flac"), folder.path().join("away")).unwrap();
    mac.join(&node, 1);
    until(16, "the other to be sent", || mac.status().to_send <= 1 && node.files() > 0);
    assert!(folder.path().join("01 Neon Lights.flac").exists(), "never moved");
    let copies = walkdir::WalkDir::new(mac.dir.path()).into_iter().flatten().filter(|e| e.metadata().is_ok_and(|m| m.len() > 1 << 16)).filter(|e| e.path().extension().is_none_or(|x| x != "db" && x != "db-wal"));
    assert_eq!(copies.map(|e| e.path().display().to_string()).collect::<Vec<_>>(), Vec::<String>::new(), "never copied");
    std::fs::rename(folder.path().join("away"), folder.path().join("02 Tunnel.flac")).unwrap();
    wait(mac.core.clone().scan());
    until(16, "it too, once it's back", || wait(mac.core.all_sent()));
    until(4, "nothing left to send", || mac.status().lost.is_empty() && mac.status().to_send == 0);
}

#[test]
fn a_song_that_breaks_off_plays_on_once_the_account_answers_again() {
    let (_mac, phone, node) = mac_and_phone();
    let mut ear = Ear::on(&phone, 44_100);
    // The account lost the file, and nobody has it here: said, not waited for.
    node.lose_files();
    phone.play(SongList::These { ids: vec![phone.song("Kettle").id] }, None);
    ear.hear_out(&phone);
    assert_eq!(phone.events.said().len(), 1);
    assert!(phone.events.said()[0].contains("hasn't sent it"), "{:?}", phone.events.said());
    // The Mac hears it's missing and sends it again.
    until(16, "it to be sent again, and to play", || {
        phone.play(SongList::These { ids: vec![phone.song("Kettle").id] }, None);
        std::thread::sleep(std::time::Duration::from_millis(200));
        ear.pull(512) > 0
    });
}
