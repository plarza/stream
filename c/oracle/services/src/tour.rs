//! The Rust client among the C test's stand-in servers: everything a session does, once, as `tour` in services.c.

use std::io::Read;

use serde_json::json;
use sha2::Digest;

use crate::spotify::librespot::Librespot;
use crate::spotify::*;
use crate::told;

fn uri(kind: &str, number: u32) -> String {
    let mut gid = [0u8; 16];
    gid[0] = 7;
    gid[12..].copy_from_slice(&number.to_be_bytes());
    format!("spotify:{kind}:{}", librespot_core::SpotifyId::from_raw(&gid).unwrap().to_base62().unwrap())
}

fn song(s: &std::sync::Arc<dyn Session>, kind: &str, number: u32) {
    let mut opened = match s.open(&uri(kind, number), true, &|| true) {
        Ok(o) => o,
        Err(e) => return println!("{kind} {number}: {e:#}"),
    };
    let length = opened.source.byte_len().unwrap();
    let mut bytes = vec![];
    opened.source.read_to_end(&mut bytes).unwrap();
    println!("{kind} {number}: {} {length} {}", opened.ext.unwrap(), crate::types::hex(&sha2::Sha256::digest(&bytes)));
}

pub fn go() {
    let rt = tokio::runtime::Runtime::new().unwrap();
    let dir = std::path::PathBuf::from(format!("made/cache-{}", std::process::id()));
    let s = rt.block_on(async {
        let connect = Librespot { cache: dir.clone(), most: 1 << 24 };
        let (s, saved) = connect.connect(Login::Token("good".into()), "a-device".into()).await.map_err(|r| r.message()).unwrap();
        assert_eq!(saved, r#"{"username":"aiden","auth_type":1,"auth_data":"AXNhdmVkAGJsb2I="}"#);
        // The country comes behind the welcome.
        tokio::time::sleep(std::time::Duration::from_millis(500)).await;
        s
    });
    song(&s, "track", 1);
    song(&s, "track", 2);
    song(&s, "episode", 1000);
    rt.block_on(async {
        let found = s.follow_on("spotify:playlist:37i9dQZF1DWSw8liJZcPOI".into(), vec![uri("track", 100)]).await.unwrap();
        println!("{}", told::rows(&found));
        let show = s.show(uri("show", 50)).await.unwrap();
        let episodes: Vec<String> = show.episodes.iter().map(|e| told::episode(e).to_string()).collect();
        println!("{},{},{}", told::item(&show.item), json!(show.description), episodes.join(","));
        let (name, songs) = s.playlist("spotify:user:me:playlist:37i9dQZF1DWSw8liJZcPOI".into()).await.unwrap();
        println!("{},{}", json!(name), told::rows(&songs));
        let v = s.ask(api::SEARCH_DESKTOP, json!({ "searchTerm": "é", "limit": 10 })).await.unwrap();
        let l = s.lyrics(uri("track", 1)).await.unwrap();
        println!("{v},{l}");
    });
    drop(s);
    let _ = std::fs::remove_dir_all(dir);
}

/// As `time_songs` in services.c.
pub fn time() {
    const SONGS: u32 = 24;
    let rt = tokio::runtime::Runtime::new().unwrap();
    let dir = std::path::PathBuf::from(format!("made/cache-{}", std::process::id()));
    let connect = Librespot { cache: dir.clone(), most: 1 << 30 };
    let (s, _) = rt.block_on(connect.connect(Login::Token("good".into()), "a-device".into())).map_err(|r| r.message()).unwrap();
    std::thread::sleep(std::time::Duration::from_millis(500));
    let (mut opening, mut whole) = (0.0, 0.0);
    let mut piece = vec![0; 1 << 15];
    for i in 0..SONGS {
        let since = std::time::Instant::now();
        let mut opened = s.open(&uri("track", 300 + i), true, &|| true).unwrap();
        opening += since.elapsed().as_secs_f64();
        // It fails now and then where the rest came in the same moment, and goes on.
        while opened.source.read(&mut piece).unwrap_or(1) > 0 {}
        whole += since.elapsed().as_secs_f64();
    }
    println!("Rust: {:.1} ms until a song can be read, {:.1} ms until it's whole", opening * 1000.0 / SONGS as f64, whole * 1000.0 / SONGS as f64);
    drop(s);
    let _ = std::fs::remove_dir_all(dir);
}
