//! The real node and the real client, over HTTP: the app's own `connect`.

use std::sync::Arc;

use aza::aza_app::AzaApp;
use aza_kit::AzaClient;
use stream_core::*;

use crate::device::{Device, Ear, until, wait};
use crate::fake::Fake;

async fn node() -> String {
    node_with(1 << 33).await
}

async fn node_with(files: u64) -> String {
    let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
    let url = format!("http://{}", listener.local_addr().unwrap());
    let mut config = aza_node::Config::new(&url);
    config.file_quota = files;
    let dir = tempfile::tempdir().unwrap().keep();
    config.db = Some(dir.join("node.db").display().to_string());
    tokio::spawn(aza_node::serve(config, listener));
    url
}

async fn signed_in(app: &mut AzaApp) -> Arc<AzaClient> {
    let scopes = ["sign-in", "read", "write"].map(String::from).to_vec();
    let c = AzaClient::new("stream.aza.network".into(), scopes, "https://stream.aza.network/aza".into(), None).unwrap();
    let back = app.approve_url(&c.approve_url().unwrap()).await.unwrap();
    c.receive(back).await.unwrap();
    c
}

#[test]
fn a_library_goes_through_the_real_node_and_plays_from_it() {
    let (mac, phone) = (Device::mac(), Device::phone());
    let app = wait(async {
        let url = node().await;
        let mut app = AzaApp::create(&url, "A", 6).await.unwrap();
        mac.core.clone().connect(Arc::into_raw(signed_in(&mut app).await) as u64).await.unwrap();
        phone.core.clone().connect(Arc::into_raw(signed_in(&mut app).await) as u64).await.unwrap();
        app
    });
    until(32, "the files to be sent", || mac.status().to_send == 0 && wait(mac.core.all_sent()));
    until(32, "the songs", || phone.songs(SongList::Uploads).len() == 8);
    let mut ear = Ear::on(&phone, 44_100);
    phone.play(SongList::These { ids: vec![phone.song("Tunnel").id] }, None);
    ear.hear_out(&phone);
    assert!(phone.events.said().is_empty(), "{:?}", phone.events.said());
    assert_eq!(ear.left.len(), 6 * 44_100);
    drop(app);
}

#[test]
fn a_full_account_says_so_and_every_song_stays_and_plays() {
    let mac = Device::mac();
    let folder = crate::device::library();
    let files = || -> std::collections::BTreeMap<_, _> { walkdir(&folder).into_iter().map(|f| (f.clone(), std::fs::metadata(&f).unwrap().len())).collect() };
    let before = files();
    let app = wait(async {
        let mut app = AzaApp::create(&node_with(before.values().sum::<u64>() / 2).await, "A", 6).await.unwrap();
        mac.core.clone().connect(Arc::into_raw(signed_in(&mut app).await) as u64).await.unwrap();
        app
    });
    until(32, "the account to be full", || mac.status().full);
    let s = mac.status();
    assert!(s.to_send > 0 && s.to_send < 8 && s.problem.is_none() && s.lost.is_empty(), "{s:?}");
    assert_eq!(files(), before);
    let mut ear = Ear::on(&mac, 44_100);
    mac.play(SongList::Uploads, None);
    ear.hear_out(&mac);
    assert!(mac.events.said().is_empty(), "{:?}", mac.events.said());
    assert!(mac.status().full, "still, after everything else went on");
    drop(app);
}

#[test]
fn a_song_no_updated_device_has_sent_comes_from_the_node_of_before() {
    let fake = Fake::start();
    let mac = Device::new(crate::device::Setup { fake: Some(&fake), ..Default::default() });
    mac.scan();
    let phone = Device::new(crate::device::Setup { fake: Some(&fake), phone: true, ..Default::default() });
    // The Mac's records are there, and its files only on the old node.
    let node = aza_sync::fake::Node::new(crate::downloads::now(), 1 << 23);
    mac.join(&node, 1);
    until(16, "the files", || node.files() >= 8);
    for f in walkdir(&crate::device::library()) {
        let bytes = std::fs::read(&f).unwrap();
        fake.lock().node_files.insert(sha(&bytes), bytes);
    }
    mac.core.unfollow();
    node.lose_files();
    phone.join(&node, 2);
    until(16, "the songs", || phone.songs(SongList::Uploads).len() == 8);
    phone.core.use_old_node(Arc::new(Me));
    let mut ear = Ear::on(&phone, 44_100);
    phone.play(SongList::These { ids: vec![phone.song("Dew").id] }, None);
    ear.hear_out(&phone);
    assert!(phone.events.said().is_empty(), "{:?}", phone.events.said());
    assert!(ear.left.len() > 5 * 44_100);
    assert_eq!(fake.requests("/node/v1/session"), 1, "signed in once");
}

#[test]
fn songs_only_the_old_node_has_are_brought_into_the_account() {
    let fake = Fake::start();
    let node = aza_sync::fake::Node::new(crate::downloads::now(), 1 << 23);
    let read = |f: &str| std::fs::read(format!("{}/Neon Coast - Night Drive/{f}", crate::device::library())).unwrap();
    let cover = read("cover.jpg");
    // As the app of before left them: known to the account, their files on the old node only.
    for (f, title) in [("01 Neon Lights.flac", "Neon Lights"), ("02 Tunnel.flac", "Tunnel")] {
        let bytes = read(f);
        let item = serde_json::json!({ "path": f, "size": bytes.len(), "title": title, "artist": "Neon Coast", "album": "Night Drive", "durationMs": 6000, "quality": "FLAC 16/44.1", "art": sha(&cover) });
        node.item(&format!("songs/{}", sha(&bytes)), item.to_string().as_bytes());
        fake.lock().node_files.insert(sha(&bytes), bytes);
    }
    // One that nobody has any more: it's passed by.
    node.item(&format!("songs/{}", "a".repeat(64)), serde_json::json!({ "path": "gone.flac", "size": 9, "title": "Gone", "artist": "Neon Coast", "album": "" }).to_string().as_bytes());
    fake.lock().node_files.insert(sha(&cover), cover.clone());
    let mac = Device::new(crate::device::Setup { fake: Some(&fake), ..Default::default() });
    mac.core.use_old_node(Arc::new(Me));
    mac.join(&node, 1);
    until(16, "two songs and their cover", || node.files() == 3 && mac.status().to_send == 0);
    // The old node is gone, and so is the Mac.
    drop(mac);
    fake.lock().node_files.clear();
    let phone = Device::new(crate::device::Setup { phone: true, ..Default::default() });
    phone.join(&node, 2);
    until(16, "the songs", || phone.songs(SongList::Uploads).len() == 3);
    let mut ear = Ear::on(&phone, 44_100);
    phone.play(SongList::These { ids: vec![phone.song("Neon Lights").id, phone.song("Tunnel").id] }, None);
    ear.hear_out(&phone);
    assert!(phone.events.said().is_empty(), "{:?}", phone.events.said());
    assert_eq!(ear.left.len(), 12 * 44_100);
    let at = std::path::Path::new(&wait(phone.core.folders()).covers).join(phone.song("Tunnel").art.unwrap());
    until(8, "the cover", || std::fs::read(&at).is_ok_and(|b| b == cover));
}

struct Me;
impl Proves for Me {
    fn prove(&self, challenge: Vec<u8>) -> spotify::Doing<'_, anyhow::Result<(Vec<u8>, Vec<u8>)>> {
        assert_eq!(challenge, b"challenge");
        Box::pin(async { Ok((b"me".to_vec(), b"proof".to_vec())) })
    }
}

fn sha(bytes: &[u8]) -> String {
    use sha2::Digest;
    sha2::Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}

pub fn walkdir(dir: &str) -> Vec<std::path::PathBuf> {
    walkdir::WalkDir::new(dir).into_iter().flatten().filter(|e| e.file_type().is_file()).map(|e| e.into_path()).collect()
}

/// The real node and app library of before, built from their own commits: `STREAM_THEN` is the folder with `stream-node`
/// and `then`. Without it there is nothing to check here.
struct Then(std::process::Child, String, tempfile::TempDir);

impl Drop for Then {
    fn drop(&mut self) {
        let _ = self.0.kill();
    }
}

fn then(what: &[&str]) -> Vec<String> {
    let out = std::process::Command::new(format!("{}/then", std::env::var("STREAM_THEN").unwrap())).args(what).output().unwrap();
    assert!(out.status.success(), "{}", String::from_utf8_lossy(&out.stderr));
    String::from_utf8(out.stdout).unwrap().lines().map(str::to_owned).collect()
}

fn old_node() -> Then {
    let port = std::net::TcpListener::bind("127.0.0.1:0").unwrap().local_addr().unwrap().port();
    let dir = tempfile::tempdir().unwrap();
    let child = std::process::Command::new(format!("{}/stream-node", std::env::var("STREAM_THEN").unwrap()))
        .env("STREAM_PORT", port.to_string())
        .env("STREAM_DATA", dir.path())
        .env("STREAM_QUOTA", "1GB")
        .spawn()
        .unwrap();
    let url = format!("http://127.0.0.1:{port}");
    until(16, "the old node", || std::net::TcpStream::connect(("127.0.0.1", port)).is_ok());
    Then(child, url, dir)
}

fn unhex(s: &str) -> Vec<u8> {
    (0..s.len()).step_by(2).map(|i| u8::from_str_radix(&s[i..i + 2], 16).unwrap()).collect()
}

#[test]
fn updated_devices_stay_signed_in_and_play_what_only_the_old_node_has() {
    use base64::{Engine, engine::general_purpose::STANDARD as B64};
    if std::env::var("STREAM_THEN").is_err() {
        return;
    }
    let old = old_node();
    // The account takes no files at all: as full as it can be.
    let node = wait(node_with(1));
    let made = tokio_free(move || then(&["clients", &node, "3"]));
    let saved: Vec<Arc<AzaClient>> = made[1..].iter().map(|s| AzaClient::load(unhex(s)).unwrap()).collect();
    for c in &saved {
        assert_eq!(wait(c.identity()).as_deref(), Some(made[0].as_str()), "nobody signs in again");
    }
    // One song is on the old node.
    let http = reqwest::Client::new();
    let song = std::fs::read(format!("{}/Neon Coast - Night Drive/02 Tunnel.flac", crate::device::library())).unwrap();
    wait(async {
        let v: serde_json::Value = http.get(format!("{}/v1/challenge", old.1)).send().await.unwrap().json().await.unwrap();
        let challenge = v["challenge"].as_str().unwrap();
        let s = saved[2].sign_in(B64.decode(challenge).unwrap()).await.unwrap();
        let body = serde_json::json!({ "certificate": B64.encode(s.certificate), "proof": B64.encode(s.proof), "challenge": challenge });
        let v: serde_json::Value = http.post(format!("{}/v1/session", old.1)).json(&body).send().await.unwrap().json().await.unwrap();
        let put = http.put(format!("{}/v1/files/{}", old.1, sha(&song))).bearer_auth(v["token"].as_str().unwrap()).body(song);
        assert_eq!(put.send().await.unwrap().status(), 201);
    });
    let mac = Device::mac();
    wait(mac.core.clone().connect(Arc::into_raw(saved[0].clone()) as u64)).unwrap();
    until(32, "the account to be full", || mac.status().full);
    let phone = Device::new(crate::device::Setup { phone: true, old_node: Some(old.1.clone()), ..Default::default() });
    wait(phone.core.clone().connect(Arc::into_raw(saved[1].clone()) as u64)).unwrap();
    until(32, "the songs", || phone.songs(SongList::Uploads).len() == 8);
    drop(mac);
    let mut ear = Ear::on(&phone, 44_100);
    phone.play(SongList::These { ids: vec![phone.song("Tunnel").id] }, None);
    ear.hear_out(&phone);
    assert!(phone.events.said().is_empty(), "{:?}", phone.events.said());
    assert_eq!(ear.left.len(), 6 * 44_100, "all of it");
    // Kept on the phone, it plays without either node.
    wait(phone.core.clone().download(SongList::These { ids: vec![phone.song("Tunnel").id] })).unwrap();
    until(16, "the download", || phone.titles(SongList::Downloaded) == ["Tunnel"]);
    // One that is nowhere says so, and stays in the library.
    phone.play(SongList::These { ids: vec![phone.song("Kettle").id] }, None);
    let mut ear = Ear::on(&phone, 44_100);
    ear.hear_out(&phone);
    assert!(phone.events.said()[0].contains("hasn't sent it yet"), "{:?}", phone.events.said());
    assert_eq!(phone.songs(SongList::Uploads).len(), 8);
}

#[test]
fn a_mac_signs_in_through_the_old_node() {
    if std::env::var("STREAM_THEN").is_err() {
        return;
    }
    let old = old_node();
    let node = wait(node_with(1 << 30));
    let http = reqwest::Client::new();
    // The aza app of before and the one of now approve it.
    for before in [true, false] {
        let scopes = ["sign-in", "read", "write"].map(String::from).to_vec();
        let mac = AzaClient::new("stream.aza.network".into(), scopes, "https://stream.aza.network/aza".into(), Some("Mac".into())).unwrap();
        let ask = mac.approve_url().unwrap();
        wait(async {
            let r = http.post(format!("{}/aza/request", old.1)).json(&serde_json::json!({ "approve": ask })).send().await.unwrap();
            assert_eq!(r.status(), 200);
            let qr = r.json::<serde_json::Value>().await.unwrap()["qr"].as_str().unwrap().to_owned();
            let (url, hash) = aza::certificate::parse_qr_payload(&qr).unwrap();
            let bytes = http.get(url.replace("https://stream.aza.network", &old.1)).send().await.unwrap().bytes().await.unwrap();
            assert_eq!(aza::crypto::sha256(&bytes), hash);
            let back = if before {
                let (node, ask) = (node.clone(), ask.clone());
                tokio::task::spawn_blocking(move || then(&["approve", &node, &ask])[1].clone()).await.unwrap()
            } else {
                AzaApp::create(&node, "iPhone", 6).await.unwrap().approve_url(&ask).await.unwrap()
            };
            let certificate = aza::certificate::certificate_from_return_url(&back).unwrap();
            // As the Mac asks: with a wish to wait, which this node doesn't know.
            let collect = format!("{}/aza/certificate/{}?wait=32", old.1, mac.fingerprint().await);
            assert_eq!(http.get(&collect).send().await.unwrap().status(), 204);
            assert_eq!(http.post(format!("{}/aza", old.1)).body(certificate.to_bytes()).send().await.unwrap().status(), 204);
            let answer: serde_json::Value = http.get(&collect).send().await.unwrap().json().await.unwrap();
            mac.receive(answer["url"].as_str().unwrap().into()).await.unwrap();
            assert!(mac.identity().await.is_some());
        });
    }
}

/// Runs what blocks beside the runtime the nodes are on.
fn tokio_free<T: Send + 'static>(f: impl FnOnce() -> T + Send + 'static) -> T {
    std::thread::spawn(f).join().unwrap()
}
