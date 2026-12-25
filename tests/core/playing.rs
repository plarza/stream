//! What is heard: gapless, on the frame, and through whatever happens to the queue, the network
//! or the device.

use std::sync::atomic::Ordering::SeqCst;
use std::time::Duration;

use stream_core::*;

use crate::device::{Device, Ear, until, wait};
use crate::fake::Fake;
use crate::session::row;

const CUTS: [usize; 3] = [32_003, 60_001, 88_200];

/// The recording in tests/library/Gapless (make-fixtures.sh): the left channel's frame `i`.
fn wave(i: usize, rate: u32) -> f32 {
    let t = i as f64 / f64::from(rate) * std::f64::consts::TAU;
    (0.3 * (443.0 * t).sin() + 0.2 * (997.0 * t + 0.5).sin()) as f32
}

/// A device with that folder, and the songs of one format.
fn recording(format: &str) -> (Device, Vec<String>) {
    let d = Device::mac();
    wait(d.core.clone().set_music_folders(vec![crate::device::library().replace("Music", "Gapless"), crate::device::library()]));
    until(16, "the recording to be scanned", || d.songs(SongList::Uploads).len() == 32 && !d.status().scanning);
    let ids = (1..=3).map(|n| d.song(&format!("{format}{n}")).id).collect();
    (d, ids)
}

#[test]
fn an_album_cut_from_one_recording_is_heard_as_the_recording() {
    let (d, ids) = recording("flac");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids: ids.clone() }, None);
    ear.hear_out(&d);
    assert_eq!(ear.left.len(), CUTS[2], "every frame, once");
    let off = |from: usize| ear.left.iter().enumerate().skip(from).map(|(i, s)| (s - wave(i, 44_100)).abs()).fold(0.0, f32::max);
    assert!(off(512) < 1.0 / 32_000.0, "as the file has it, after the fade in: {}", off(512));
    // On a device with another rate the seams are as smooth as the rest.
    let mut ear = Ear::on(&d, 48_000);
    d.play(SongList::These { ids }, None);
    ear.hear_out(&d);
    assert_eq!(ear.left.len(), 96_000);
    // The filter puts all of it a part of a frame off, always the same: found in the middle of a song, it must hold at the seams.
    let wave = |i: usize, off: f64| {
        let t = (i as f64 + off) / 48_000.0 * std::f64::consts::TAU;
        (0.3 * (443.0 * t).sin() + 0.2 * (997.0 * t + 0.5).sin()) as f32
    };
    let worst = |at: usize, off: f64| (at - 2048..at + 2048).map(|i| (ear.left[i] - wave(i, off)).abs()).fold(0.0, f32::max);
    let (mut off, mut step) = (0.0, 0.5);
    while step > 1e-6 {
        off = [off - step, off, off + step].into_iter().min_by(|a, b| worst(16_000, *a).total_cmp(&worst(16_000, *b))).unwrap();
        step /= 2.0;
    }
    for cut in [32_003f64, 60_001.0] {
        let at = worst((cut * 48.0 / 44.1) as usize, off);
        assert!(at < 2e-4, "{at} at a seam, {off} off");
    }
}

#[test]
fn songs_change_on_the_frame_and_the_place_is_what_is_heard() {
    let (d, ids) = recording("mp3");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids }, None);
    ear.hear(22_050);
    assert!((498..=502).contains(&d.core.position_ms()), "{}", d.core.position_ms());
    ear.hear(CUTS[0] - 22_050 - 64);
    assert_eq!(d.playing(), "mp31");
    ear.hear(2048);
    until(2, "the second song to show", || d.playing() == "mp32");
    assert!(d.core.position_ms() < 60, "{}", d.core.position_ms());
}

#[test]
fn an_album_plays_in_order_and_the_queue_works() {
    let d = Device::mac();
    let mut ear = Ear::on(&d, 44_100);
    let album = d.item(Shelf::UploadedAlbums, "Night Drive");
    wait(d.core.clone().play(Device::of(&album.id), SongOrder::default(), None, Some(album.clone()), false)).unwrap();
    assert_eq!((d.playing().as_str(), d.core.state().status), ("Neon Lights", PlaybackStatus::Playing));
    assert_eq!(d.core.state().context_id, Some(album.id));
    ear.hear(22_050);
    let names = |q: Vec<QueueEntry>| q.into_iter().map(|e| e.track.title).collect::<Vec<_>>();
    assert_eq!(names(d.core.queue().context), ["Tunnel", "Overpass", "Last Exit"]);

    // Play Next goes before the rest of the album, Play Later after anything added.
    let these = |t: &str| SongList::These { ids: vec![d.song(t).id] };
    wait(d.core.clone().play_later(these("Sunrise"))).unwrap();
    wait(d.core.clone().play_next(these("Loose Song"))).unwrap();
    assert_eq!(names(d.core.queue().up_next), ["Loose Song", "Sunrise"]);
    d.core.next();
    assert_eq!(d.playing(), "Loose Song");
    d.core.pause();
    assert_eq!(d.core.state().status, PlaybackStatus::Paused);
    d.core.resume();
    assert_eq!(d.core.state().status, PlaybackStatus::Playing);
    d.core.previous();
    assert_eq!(d.playing(), "Neon Lights");
}

#[test]
fn a_song_added_at_the_last_moment_is_still_next() {
    let (d, ids) = recording("flac");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids: ids.clone() }, None);
    // All three are decoded long before the first ends: the ring holds ten seconds.
    ear.hear(CUTS[0] - 1000);
    std::thread::sleep(Duration::from_millis(100));
    wait(d.core.clone().play_next(SongList::These { ids: vec![d.song("wav3").id] })).unwrap();
    ear.hear(1000 + 28_199);
    // The third part of the recording, from its first frame, right after the first.
    let worst = (0..28_199).map(|i| (ear.left[CUTS[0] + i] - wave(CUTS[1] + i, 44_100)).abs()).fold(0.0, f32::max);
    assert!(worst < 1.0 / 32_000.0, "{worst}");
    ear.hear_out(&d);
    assert_eq!(ear.left.len(), CUTS[2] + 28_199);
    // Repeat, asked for in a song's last moment, plays it again.
    ear.left.clear();
    d.play(SongList::These { ids }, None);
    ear.hear(CUTS[0] - 1000);
    d.core.set_repeat(true);
    ear.hear(1000 + 20_000);
    assert_eq!(d.playing(), "flac1");
    assert!((ear.left[CUTS[0] + 10_000] - wave(10_000, 44_100)).abs() < 1e-4);
}

#[test]
fn a_seek_is_heard_from_that_frame_and_pausing_loses_nothing() {
    let (d, ids) = recording("alac");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids }, None);
    ear.hear(1000);
    d.core.seek(500);
    ear.left.clear();
    ear.hear(6000);
    // What was playing fades out in 512 frames; then it's the song from half a second in.
    let at = (0..700).find(|s| (ear.left[s + 3000] - wave(22_050 + 3000, 44_100)).abs() < 1e-4 && (ear.left[s + 4000] - wave(26_050, 44_100)).abs() < 1e-4);
    assert!(at.is_some_and(|s| s <= 512), "{at:?}");
    d.core.pause();
    while ear.pull(512) > 0 {}
    let place = d.core.position_ms();
    std::thread::sleep(Duration::from_millis(50));
    assert_eq!((ear.pull(512), d.core.position_ms()), (0, place));
    d.core.seek(200);
    assert_eq!((d.core.state().status, d.core.position_ms()), (PlaybackStatus::Paused, 200));
    d.core.resume();
    ear.left.clear();
    ear.hear(3000);
    assert!((ear.left[2000] - wave(8820 + 2000, 44_100)).abs() < 1e-4, "from where it was sought to while paused");
}

#[test]
fn a_device_with_another_rate_goes_on_from_the_same_place() {
    let (d, ids) = recording("flac");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids }, None);
    ear.hear(22_050);
    // Headphones came out, and AirPlay went on: 48 kHz now.
    d.core.pause();
    while ear.pull(512) > 0 {}
    let place = d.core.position_ms();
    let mut ear = Ear::on(&d, 48_000);
    assert!(d.core.position_ms().abs_diff(place) <= 1);
    assert_eq!(d.core.state().status, PlaybackStatus::Paused);
    d.core.resume();
    ear.hear(4800);
    assert!(d.core.position_ms().abs_diff(place + 100) <= 2, "{} after {place}", d.core.position_ms());
}

#[test]
fn a_song_that_cant_play_says_why_and_the_next_one_does() {
    let dir = tempfile::tempdir().unwrap();
    for n in 1..=3 {
        std::fs::copy(crate::device::library().replace("Music", &format!("Gapless/flac{n}.flac")), dir.path().join(format!("{n}.flac"))).unwrap();
    }
    let d = Device::mac();
    wait(d.core.clone().set_music_folders(vec![dir.path().display().to_string()]));
    until(8, "the folder to be scanned", || d.titles(SongList::Uploads) == ["1", "2", "3"] && !d.status().scanning);
    std::fs::remove_file(dir.path().join("2.flac")).unwrap();
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::Uploads, None);
    ear.hear_out(&d);
    assert_eq!(ear.left.len(), CUTS[0] + CUTS[2] - CUTS[1]);
    assert_eq!(d.events.said().len(), 1);
    assert_eq!(d.events.said()[0], "Couldn’t play: the file of “2” isn't there");
}

#[test]
fn a_connection_that_breaks_mid_song_isnt_heard() {
    let fake = Fake::start();
    let d = Device::online(&fake);
    fake.lock().spotify.push(crate::fake::spotify_track("a", "A", "Neon Coast", 726, "X1"));
    wait(d.core.clone().hand_off("spotify:track:a".into(), 1, None)).unwrap();
    d.core.pause();
    let mut ear = Ear::on(&d, 44_100);
    d.spotify.breaks_after.store(9000, SeqCst);
    let logins = d.spotify.logins.load(SeqCst);
    wait(d.core.clone().play_item("spotify:track:a".into(), false)).unwrap();
    ear.hear_out(&d);
    assert_eq!(ear.left.len(), CUTS[0], "each frame once");
    let worst = (4096..CUTS[0] - 2048).map(|i| (ear.left[i] - wave(i, 44_100)).abs()).fold(0.0, f32::max);
    assert!(worst < 0.06, "{worst}: a seam where it was taken up again");
    assert_eq!(d.spotify.logins.load(SeqCst), logins + 1, "over a new session");
    assert!(d.events.said().is_empty(), "{:?}", d.events.said());
}

#[test]
fn your_files_play_without_spotify_and_its_downloads_without_a_connection() {
    let fake = Fake::start();
    let d = Device::online(&fake);
    fake.lock().spotify.push(crate::fake::spotify_track("a", "A", "Neon Coast", 726, "X1"));
    wait(d.core.clone().hand_off("spotify:track:a".into(), 1, None)).unwrap();
    d.core.pause();
    wait(d.core.clone().download(SongList::These { ids: vec!["spotify:track:a".into()] })).unwrap();
    until(8, "the download", || d.titles(SongList::Downloaded) == ["A"]);
    d.spotify.shut.store(true, SeqCst);
    d.spotify.live.store(false, SeqCst);
    let opened = d.spotify.opened.lock().unwrap().len();
    let mut ear = Ear::on(&d, 44_100);
    wait(d.core.clone().play(SongList::These { ids: vec!["spotify:track:a".into(), d.song("Tunnel").id] }, SongOrder::default(), None, None, false)).unwrap();
    ear.hear_out(&d);
    assert!(ear.left.len() > CUTS[0] + 200_000);
    assert_eq!(d.spotify.opened.lock().unwrap().len(), opened);
    // As loud as Spotify would have it: 6 dB down.
    assert!((ear.left[10_000] / wave(10_000, 44_100) - 0.501).abs() < 0.1, "{}", ear.left[10_000] / wave(10_000, 44_100));
}

#[test]
fn it_opens_where_it_was_left() {
    let (d, ids) = recording("flac");
    let mut ear = Ear::on(&d, 44_100);
    d.play(SongList::These { ids: ids.clone() }, Some("00000001".into()));
    ear.hear(8820);
    d.core.set_shuffle(false);
    wait(d.core.clone().play_next(SongList::These { ids: vec![ids[0].clone()] })).unwrap();
    d.core.pause();
    let place = d.core.position_ms();
    let d = d.again();
    let s = d.core.state();
    assert_eq!((s.track.unwrap().title.as_str(), s.status, s.position_ms), ("flac2", PlaybackStatus::Paused, place));
    let q = d.core.queue();
    assert_eq!((q.up_next[0].track.title.as_str(), q.context[0].track.title.as_str()), ("flac1", "flac3"));
    let mut ear = Ear::on(&d, 44_100);
    d.core.resume();
    ear.hear(2000);
    assert!((ear.left[1500] - wave(CUTS[0] + place as usize * 441 / 10 + 1500, 44_100)).abs() < 0.02);
}

#[test]
fn an_episode_goes_on_where_it_was_and_counts_as_heard_at_its_end() {
    let fake = Fake::start();
    {
        let mut w = fake.lock();
        w.spotify_shows.push(serde_json::json!({ "uri": "spotify:show:pod", "name": "Night Talk", "publisher": "Juno", "images": [], "description": "Late." }));
        for (id, date) in [("e2", "2026-12-20"), ("e1", "2026-12-13")] {
            w.episodes.push(serde_json::json!({ "uri": format!("spotify:episode:{id}"), "name": id, "duration_ms": 60_000, "release_date": date, "description": "Talk" }));
        }
    }
    let d = Device::online(&fake);
    let feed = wait(d.core.clone().page("spotify:show:pod".into()));
    wait(feed.refresh()).unwrap();
    let page = wait(feed.next()).unwrap().unwrap();
    assert_eq!((page.item.title.as_str(), page.detail.as_str(), page.episodes.len()), ("Night Talk", "2 episodes", 2));
    let mut ear = Ear::on(&d, 44_100);
    wait(d.core.clone().play_item("spotify:show:pod".into(), false)).unwrap();
    assert_eq!(d.playing(), "e2", "the newest one not heard");
    ear.hear(20_000);
    d.core.pause();
    let at = d.core.position_ms();
    until(16, "its place to be kept", || d.page("spotify:show:pod").is_some_and(|p| p.episodes[0].resume_ms.abs_diff(at) < 3));
    // Something else, and back: it goes on there.
    wait(d.core.clone().play_item(d.song("Dew").id, false)).unwrap();
    wait(d.core.clone().play_item("spotify:show:pod".into(), false)).unwrap();
    assert!(d.core.position_ms() >= at - 3, "{} after {at}: {:?} {:?}", d.core.position_ms(), d.core.state(), d.events.said());
    ear.hear_out(&d);
    until(4, "it to count as heard", || d.page("spotify:show:pod").unwrap().episodes[0].played);
    wait(d.core.clone().play_item("spotify:show:pod".into(), false)).unwrap();
    assert_eq!(d.playing(), "e1");
}

#[test]
fn autoplay_follows_on_from_the_last_song_without_a_gap() {
    let fake = Fake::start();
    fake.lock().spotify.push(crate::fake::spotify_track("a", "A", "Neon Coast", 726, "X1"));
    let d = Device::online(&fake);
    *d.spotify.follow_on.lock().unwrap() = vec![row("b", "B"), row("c", "C")];
    let mut ear = Ear::on(&d, 44_100);
    wait(d.core.clone().hand_off("spotify:track:a".into(), 1, None)).unwrap();
    ear.hear(8192);
    until(4, "autoplay's songs", || d.core.queue().autoplay.len() == 2);
    // The queue goes on by itself until C, which asks again and gets nothing new.
    d.spotify.follow_on.lock().unwrap().clear();
    ear.hear_out(&d);
    assert!(ear.left.len() > 3 * CUTS[0] - 100);
    assert_eq!(d.playing(), "C");
}

#[test]
fn a_song_is_in_history_and_scrobbled_once_it_was_heard() {
    let fake = Fake::start();
    let d = Device::online(&fake);
    wait(d.core.clone().set_lastfm_key("key".into(), "secret".into()));
    let mut ear = Ear::on(&d, 44_100);
    let album = d.item(Shelf::UploadedAlbums, "Night Drive");
    d.play(Device::of(&album.id), None);
    // Six seconds long: half of one that short.
    ear.hear(44_100 * 2);
    assert!(d.core.plays().is_empty());
    ear.hear(44_100 * 2);
    until(4, "the song in History", || d.core.plays().iter().map(|p| p.track.title.as_str()).eq(["Neon Lights"]));
    let p = d.core.plays().remove(0);
    assert!(p.playable && p.device == "Mac");
    // Its album and artist come along on Home.
    until(4, "Home", || d.home().songs.len() == 1);
    let h = d.home();
    assert_eq!((h.albums[0].title.as_str(), h.artists[0].title.as_str()), ("Night Drive", "Neon Coast"));
    // Too short to scrobble by Last.fm's rule, and nobody was signed in anyway.
    assert!(fake.lock().lastfm.is_empty());
}

#[test]
fn without_a_network_a_page_says_so_in_words() {
    let fake = Fake::start();
    let d = Device::online(&fake);
    fake.lock().offline = true;
    let feed = wait(d.core.clone().page("spotify:album:never".into()));
    let why = wait(feed.refresh()).unwrap_err().to_string();
    assert_eq!(why, "No connection");
}
