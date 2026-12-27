//! `device-oracle <data folder> <client, hex> [music folder]`: Stream on the Rust core, signed in, told what to do a line at
//! a time. Answers `ok` and what was asked, or `no` and why. Titles are joined with `|`.
use std::io::BufRead;
use std::sync::Arc;
use std::time::Duration;

use stream_core::*;

struct Nobody;

impl Listener for Nobody {
    fn player_changed(&self, _: PlayerState) {}
    fn account_changed(&self, _: AccountState) {}
    fn downloads_changed(&self, _: DownloadStatus) {}
    fn files_changed(&self) {}
    fn signed_out(&self) {}
    fn settings_changed(&self) {}
    fn message(&self, text: String) {
        eprintln!("the Rust device says: {text}");
    }
    fn open_url(&self, _: String) {}
    fn secret(&self, _: String) -> Option<String> {
        None
    }
    fn set_secret(&self, _: String, _: Option<String>) {}
}

fn joined<T>(all: Vec<T>, title: impl Fn(&T) -> String) -> String {
    all.iter().map(title).collect::<Vec<_>>().join("|")
}

fn songs(core: &StreamCore, list: SongList) -> Vec<Track> {
    core.listed(list, SongOrder::default()).into_iter().map(|(_, t)| t).collect()
}

fn named(core: &StreamCore, titles: &str) -> SongList {
    let all = songs(core, SongList::Uploads);
    SongList::These { ids: titles.split('|').filter_map(|t| all.iter().find(|s| s.title == t)).map(|s| s.id.clone()).collect() }
}

fn playlist(core: &StreamCore, name: &str) -> String {
    core.covers(Shelf::Playlists, "").into_iter().find(|p| p.title == name).map(|p| p.id).unwrap_or_default()
}

async fn answer(core: &Arc<StreamCore>, line: &str) -> Result<String, CoreError> {
    let words: Vec<&str> = line.split('\t').collect();
    Ok(match words[0] {
        "songs" => joined(songs(core, SongList::Uploads), |t| t.title.clone()),
        "playlists" => joined(core.covers(Shelf::Playlists, ""), |i| i.title.clone()),
        "in" => joined(songs(core, SongList::Of { id: playlist(core, words[1]) }), |t| t.title.clone()),
        "pins" => joined(core.home_now().await.pins, |i| i.title.clone()),
        "plays" => joined(core.plays(), |p| p.track.title.clone()),
        "make" => core.clone().create_playlist(words[1].into(), vec![], Some(named(core, words[2]))).await?.title,
        "add" => {
            core.clone().add_songs(playlist(core, words[1]), named(core, words[2])).await?;
            String::new()
        }
        "delete" => {
            core.delete(playlist(core, words[1])).await;
            String::new()
        }
        "pin" => {
            let item = core.item(playlist(core, words[1])).await.ok_or(CoreError::NotFound)?;
            core.set_pinned(item, true).await;
            String::new()
        }
        "scrobbling" => {
            core.clone().set_preferences(Preferences { scrobbling: words[1] == "on", ..core.preferences() }).await;
            String::new()
        }
        "scrobbles" => core.preferences().scrobbling.to_string(),
        "sent" => (core.files_status().await.to_send == 0 && core.all_sent().await).to_string(),
        "download" => {
            core.clone().download(SongList::Uploads).await?;
            String::new()
        }
        "downloaded" => songs(core, SongList::Uploads).iter().filter(|t| t.downloaded).count().to_string(),
        other => return Err(CoreError::Failed { message: format!("what is {other}?") }),
    })
}

#[tokio::main]
async fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let saved = (0..args[1].len()).step_by(2).map(|i| u8::from_str_radix(&args[1][i..i + 2], 16).expect("hex")).collect();
    let names = ["spotify-accounts", "spotify", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node"];
    let config = Config {
        data: format!("{}/data", args[0]),
        cache: format!("{}/cache", args[0]),
        phone: args.len() < 3,
        instead: names.into_iter().map(|n| (n.to_owned(), "http://127.0.0.1:9".to_owned())).collect(),
        ..Config::default()
    };
    let core = StreamCore::open(config, Arc::new(Nobody)).await.expect("it opens");
    core.clone().start().await;
    if let Some(music) = args.get(2) {
        core.clone().set_music_folders(vec![music.clone()]).await;
    }
    let client = aza_kit::AzaClient::load(saved).expect("a client");
    core.clone().connect(Arc::into_raw(client) as u64).await.expect("connected");
    for line in std::io::stdin().lock().lines() {
        match tokio::time::timeout(Duration::from_secs(16), answer(&core, &line.expect("a line"))).await {
            Ok(Ok(a)) => println!("ok {a}"),
            Ok(Err(e)) => println!("no {e:?}"),
            Err(_) => println!("no answer in time"),
        }
    }
    std::process::exit(0);
}
