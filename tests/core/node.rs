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
