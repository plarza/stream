//! `bench-oracle <scene> <data folder> [music folder]`: a line of JSON. The same scenes as c/bench/bench.c.
use std::sync::Arc;
use std::time::{Duration, Instant};

use stream_core::*;

struct Nobody;

impl Listener for Nobody {
    fn player_changed(&self, _: PlayerState) {}
    fn account_changed(&self, _: AccountState) {}
    fn downloads_changed(&self, _: DownloadStatus) {}
    fn files_changed(&self) {}
    fn signed_out(&self) {}
    fn settings_changed(&self) {}
    fn message(&self, _: String) {}
    fn open_url(&self, _: String) {}
    fn secret(&self, _: String) -> Option<String> {
        None
    }
    fn set_secret(&self, _: String, _: Option<String>) {}
}

fn ms(since: Instant) -> f64 {
    since.elapsed().as_secs_f64() * 1000.0
}

fn cpu() -> f64 {
    // SAFETY: a zeroed rusage is one, and the call fills it in.
    unsafe {
        let mut u: libc::rusage = std::mem::zeroed();
        libc::getrusage(libc::RUSAGE_SELF, &mut u);
        let s = |t: libc::timeval| t.tv_sec as f64 + t.tv_usec as f64 / 1e6;
        s(u.ru_utime) + s(u.ru_stime)
    }
}

/// What Activity Monitor calls memory, in MB.
fn footprint() -> f64 {
    // SAFETY: as above.
    unsafe {
        let mut i: libc::rusage_info_v4 = std::mem::zeroed();
        libc::proc_pid_rusage(libc::getpid(), libc::RUSAGE_INFO_V4, (&raw mut i).cast());
        i.ri_phys_footprint as f64 / 1048576.0
    }
}

fn median(mut all: Vec<f64>) -> f64 {
    all.sort_by(f64::total_cmp);
    all[all.len() / 2]
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let rt = tokio::runtime::Builder::new_multi_thread().enable_all().build().unwrap();
    let names = ["spotify-accounts", "spotify", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node"];
    let config = Config {
        data: format!("{}/data", args[1]),
        cache: format!("{}/cache", args[1]),
        instead: names.into_iter().map(|n| (n.to_owned(), "http://127.0.0.1:9".to_owned())).collect(),
        ..Config::default()
    };
    let began = Instant::now();
    let core = rt.block_on(StreamCore::open(config, Arc::new(Nobody))).unwrap();
    let opened = ms(began);
    match args[0].as_str() {
        "open" => {
            let home = rt.block_on(core.home_now());
            let shelf = core.placed_items(Shelf::Playlists, String::new());
            let rows = shelf.rows(0, 32);
            println!("{{\"open_ms\":{opened:.2},\"first_screen_ms\":{:.2},\"home\":{},\"rows\":{}}}", ms(began), home.recents.len() + home.pins.len(), rows.len());
        }
        "lists" => {
            let mut all = vec![];
            let mut songs = 0;
            for _ in 0..32 {
                let t = Instant::now();
                songs = core.listed(SongList::Uploads, SongOrder::default()).len();
                all.push(ms(t));
            }
            println!("{{\"list_ms\":{:.3},\"songs\":{songs}}}", median(all));
        }
        "search" => {
            let (mut all, mut found) = (vec![], 0);
            for _ in 0..4 {
                for word in ["kanye west", "midnight", "radiohead creep", "the sound of"] {
                    for n in 1..=word.len() {
                        let t = Instant::now();
                        found += rt.block_on(core.search_library(word[..n].into(), SearchFilter::All)).len();
                        all.push(ms(t));
                    }
                }
            }
            let worst = all.iter().copied().fold(0.0, f64::max);
            println!("{{\"key_ms\":{:.3},\"worst_ms\":{worst:.3},\"found\":{found}}}", median(all));
        }
        _ => {
            rt.block_on(core.clone().start());
            rt.block_on(core.clone().set_music_folders(vec![args[2].clone()]));
            while core.listed(SongList::Uploads, SongOrder::default()).is_empty() || rt.block_on(core.files_status()).scanning {
                std::thread::sleep(Duration::from_millis(16));
            }
            let sound = core.sound();
            sound.set_device(48_000, 0);
            rt.block_on(core.clone().play(SongList::Uploads, SongOrder::default(), None, None, false)).unwrap();
            // SAFETY: what `Sound` says these are.
            let render: unsafe extern "C" fn(*const u8, *mut f32, *mut f32, u32) -> u32 = unsafe { std::mem::transmute(sound.render() as usize) };
            let (mut l, mut r) = (vec![0f32; 4096], vec![0f32; 4096]);
            let mut real = 0u64;
            let mut began = Instant::now();
            let mut before = cpu();
            // The first second is starting up.
            for i in 0..(17 * 48_000 / 4096) {
                if i == 48_000 / 4096 {
                    (began, before) = (Instant::now(), cpu());
                }
                real += u64::from(unsafe { render(sound.address() as *const u8, l.as_mut_ptr(), r.as_mut_ptr(), 4096) });
                std::thread::sleep(Duration::from_micros(4096 * 1_000_000 / 48_000));
            }
            let took = began.elapsed().as_secs_f64();
            println!("{{\"cpu_percent\":{:.3},\"memory_mb\":{:.1},\"frames\":{real},\"missed\":{}}}", (cpu() - before) / took * 100.0, footprint(), sound.missed());
        }
    }
    std::process::exit(0);
}
