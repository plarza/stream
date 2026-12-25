//! What is measured, the same for both cores: through what the app calls, with a thread that takes
//! the sound at a device's pace and drops it. No audio device, network or account.
//!
//! `cargo run --release -p stream-bench -- <folder of long songs> [scene]…`, and the same in
//! bench/before. Prints a line of JSON for each scene.

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering::Relaxed};
use std::time::{Duration, Instant};

pub trait App: Send + Sync + 'static {
    fn open(at: &Path) -> Arc<Self>;
    fn folders(&self, all: &[PathBuf]);
    /// The library is read, and has this many songs.
    fn songs(&self) -> usize;
    fn scanning(&self) -> bool;
    fn rescan(&self);
    /// Plays the library in its order from this song on.
    fn play(&self, from: usize);
    fn toggle(&self);
    fn position(&self) -> u32;
    fn find(&self, words: &str) -> usize;
    fn render(&self, left: &mut [f32], right: &mut [f32]) -> usize;
}

#[derive(Clone, Copy)]
struct Used {
    cpu: f64,
    wakeups: u64,
    written: u64,
    footprint: u64,
}

/// What macOS charges this process with: processor time, how often it woke a processor, bytes it
/// had written, and the memory it answers for.
fn used() -> Used {
    let mut i: libc::rusage_info_v4 = unsafe { std::mem::zeroed() };
    let mut base = libc::mach_timebase_info { numer: 0, denom: 0 };
    // SAFETY: both fill what they're given.
    unsafe {
        libc::proc_pid_rusage(libc::getpid(), libc::RUSAGE_INFO_V4, (&raw mut i).cast());
        libc::mach_timebase_info(&mut base);
    }
    let cpu = (i.ri_user_time + i.ri_system_time) as f64 * f64::from(base.numer) / f64::from(base.denom) / 1e9;
    Used { cpu, wakeups: i.ri_interrupt_wkups, written: i.ri_diskio_byteswritten, footprint: i.ri_phys_footprint }
}

fn until(what: &str, mut f: impl FnMut() -> bool) {
    let end = Instant::now() + Duration::from_secs(120);
    while !f() {
        assert!(Instant::now() < end, "never: {what}");
        std::thread::sleep(Duration::from_millis(5));
    }
}

/// A thread that takes sound as a device would, this many frames at a time.
struct Device {
    on: Arc<AtomicBool>,
    pulls: Arc<AtomicU64>,
    silent: Arc<AtomicU64>,
    thread: Option<std::thread::JoinHandle<()>>,
}

impl Device {
    fn start<A: App>(app: &Arc<A>, frames: usize) -> Device {
        let (on, pulls, silent) = (Arc::new(AtomicBool::new(true)), Arc::new(AtomicU64::new(0)), Arc::new(AtomicU64::new(0)));
        let (app, o, p, s) = (app.clone(), on.clone(), pulls.clone(), silent.clone());
        let thread = std::thread::spawn(move || {
            let (mut l, mut r) = (vec![0.0; frames], vec![0.0; frames]);
            let (began, mut n) = (Instant::now(), 0u64);
            while o.load(Relaxed) {
                let real = app.render(&mut l, &mut r);
                s.fetch_add((frames - real) as u64, Relaxed);
                n += 1;
                p.store(n, Relaxed);
                let next = began + Duration::from_secs_f64((n * frames as u64) as f64 / 48_000.0);
                std::thread::sleep(next.saturating_duration_since(Instant::now()));
            }
        });
        Device { on, pulls, silent, thread: Some(thread) }
    }
}

impl Drop for Device {
    fn drop(&mut self) {
        self.on.store(false, Relaxed);
        drop(self.thread.take().map(|t| t.join()));
    }
}

fn load() -> f64 {
    let mut l = [0.0; 3];
    // SAFETY: room for three.
    unsafe { libc::getloadavg(l.as_mut_ptr(), 3) };
    l[0]
}

fn say(core: &str, scene: &str, mut v: serde_json::Value) {
    v["core"] = core.into();
    v["scene"] = scene.into();
    v["load"] = ((load() * 10.0).round() / 10.0).into();
    println!("{v}");
}

/// Processor time and wakeups over a while, the device's own wakeups apart.
fn over(secs: u64, d: Option<&Device>) -> serde_json::Value {
    let pulls = |d: Option<&Device>| d.map_or(0, |d| d.pulls.load(Relaxed));
    let silent = d.map_or(0, |d| d.silent.load(Relaxed));
    let (a, p, t) = (used(), pulls(d), Instant::now());
    std::thread::sleep(Duration::from_secs(secs));
    let (b, q, s) = (used(), pulls(d), t.elapsed().as_secs_f64());
    let r = |x: f64| (x * 1000.0).round() / 1000.0;
    serde_json::json!({
        "seconds": secs,
        "cpu ms per s": r((b.cpu - a.cpu) * 1000.0 / s),
        "wakeups per s": r((b.wakeups - a.wakeups) as f64 / s),
        "of those the device": r((q - p) as f64 / s),
        "written KB per min": r((b.written - a.written) as f64 / 1024.0 * 60.0 / s),
        "footprint MB": r(b.footprint as f64 / 1048576.0),
        "silent frames": d.map_or(0, |d| d.silent.load(Relaxed)) - silent,
    })
}

fn spread(mut v: Vec<f64>) -> serde_json::Value {
    v.sort_by(f64::total_cmp);
    let r = |x: f64| (x * 1000.0).round() / 1000.0;
    serde_json::json!({ "runs": v.len(), "median ms": r(v[v.len() / 2]), "min ms": r(v[0]), "p90 ms": r(v[v.len() * 9 / 10]), "max ms": r(v[v.len() - 1]) })
}

/// 1/16 s of sound in a WAV with a title, artist and album.
fn wav(title: &str, artist: &str, album: &str) -> Vec<u8> {
    let mut info = b"INFO".to_vec();
    for (k, v) in [("INAM", title), ("IART", artist), ("IPRD", album)] {
        info.extend(k.as_bytes());
        info.extend((v.len() as u32 + 1).to_le_bytes());
        info.extend(v.as_bytes());
        info.push(0);
        if v.len() % 2 == 0 {
            info.push(0);
        }
    }
    let data = 2756u32 * 2;
    let mut out = b"RIFF".to_vec();
    out.extend((36 + 8 + info.len() as u32 + data).to_le_bytes());
    out.extend(b"WAVEfmt \x10\0\0\0\x01\0\x01\0");
    out.extend(44_100u32.to_le_bytes());
    out.extend(88_200u32.to_le_bytes());
    out.extend(b"\x02\0\x10\0LIST");
    out.extend((info.len() as u32).to_le_bytes());
    out.extend(info);
    out.extend(b"data");
    out.extend(data.to_le_bytes());
    out.extend(std::iter::repeat_n([0x10u8, 0x00], data as usize / 2).flatten());
    out
}

/// This many invented songs, of 16 to an album.
fn many(at: &Path, n: usize) {
    const WORDS: [&str; 16] =
        ["Amber", "Harbour", "Glass", "Winter", "Signal", "Orchard", "Copper", "Lantern", "Meridian", "Paper", "Velvet", "Static", "Tidal", "Hollow", "Ember", "North"];
    std::fs::create_dir_all(at).unwrap();
    for i in 0..n {
        let title = format!("{} {} {i}", WORDS[i % 16], WORDS[i / 16 % 16]);
        let album = i / 16;
        let song = wav(&title, &format!("{} Players", WORDS[album / 4 % 16]), &format!("{} Album {album}", WORDS[album % 16]));
        std::fs::write(at.join(format!("{i:05}.wav")), song).unwrap();
    }
}

pub fn run<A: App>(core: &str) {
    let mut args = std::env::args().skip(1);
    let music = PathBuf::from(args.next().expect("a folder of long songs"));
    let picked: Vec<String> = args.collect();
    let want = |s: &str| picked.is_empty() || picked.iter().any(|p| p == s);
    let secs: u64 = std::env::var("SECONDS").ok().and_then(|s| s.parse().ok()).unwrap_or(32);
    let runs: usize = std::env::var("RUNS").ok().and_then(|s| s.parse().ok()).unwrap_or(32);

    if want("play") || want("pause") || want("tap") {
        let dir = tempfile::tempdir().unwrap();
        let app = A::open(dir.path());
        app.folders(std::slice::from_ref(&music));
        until("the songs", || !app.scanning() && app.songs() > 2);
        std::thread::sleep(Duration::from_secs(2));
        if want("play") {
            // 512 frames at a time is what a Mac's device takes unless it's asked for more.
            for frames in [512, 4096] {
                let d = Device::start(&app, frames);
                app.play(0);
                until("sound", || app.position() > 500);
                // Past the first filling.
                std::thread::sleep(Duration::from_secs(8));
                say(core, &format!("play, {frames} at a time"), over(secs, Some(&d)));
                app.toggle();
                std::thread::sleep(Duration::from_millis(500));
            }
        }
        if want("pause") {
            if app.position() == 0 {
                let d = Device::start(&app, 512);
                app.play(0);
                until("sound", || app.position() > 500);
                app.toggle();
                std::thread::sleep(Duration::from_millis(500));
                drop(d);
            }
            // The app stops the device while nothing plays.
            say(core, "paused", over(secs, None));
        }
        if want("tap") {
            let (mut l, mut r) = ([0f32; 128], [0f32; 128]);
            let mut all = vec![];
            for i in 0..runs {
                let t = Instant::now();
                app.play(i % 3);
                // The last song is still fading out: this one begins after that, from its first frame.
                until("the song", || {
                    app.render(&mut l, &mut r);
                    app.position() < 100 && l.iter().any(|x| *x != 0.0)
                });
                all.push(t.elapsed().as_secs_f64() * 1000.0);
                app.toggle();
                for _ in 0..64 {
                    app.render(&mut l, &mut r);
                }
                std::thread::sleep(Duration::from_millis(100));
            }
            say(core, "tap to sound", spread(all));
        }
    }

    if want("library") {
        const SONGS: usize = 1 << 13;
        let dir = tempfile::tempdir().unwrap();
        let folder = dir.path().join("music");
        many(&folder, SONGS);
        let app = A::open(&dir.path().join("app"));
        let (t, before) = (Instant::now(), used());
        app.folders(std::slice::from_ref(&folder));
        until("the library", || !app.scanning() && app.songs() == SONGS);
        let (took, after) = (t.elapsed().as_secs_f64(), used());
        say(
            core,
            "read 8,192 songs",
            serde_json::json!({ "s": (took * 100.0).round() / 100.0, "cpu s": ((after.cpu - before.cpu) * 100.0).round() / 100.0,
                "written MB": (after.written - before.written) >> 20, "footprint MB": after.footprint >> 20 }),
        );
        std::thread::sleep(Duration::from_secs(4));
        let (mut found, mut cost, mut wrote) = (vec![], 0.0, 0);
        for i in 0..runs {
            let name = format!("Zephyrine{i}");
            std::fs::write(folder.join(format!("new{i}.wav")), wav(&name, "Newcomer", "Just In")).unwrap();
            let (t, a) = (Instant::now(), used());
            app.rescan();
            while app.find(&name) == 0 {
                assert!(t.elapsed().as_secs() < 60, "never found");
                std::thread::sleep(Duration::from_micros(500));
            }
            found.push(t.elapsed().as_secs_f64() * 1000.0);
            until("rest", || !app.scanning());
            std::thread::sleep(Duration::from_millis(200));
            let b = used();
            (cost, wrote) = (cost + b.cpu - a.cpu, wrote + b.written - a.written);
        }
        let mut v = spread(found);
        v["cpu ms each"] = ((cost * 1e5 / runs as f64).round() / 100.0).into();
        v["written KB each"] = (wrote / 1024 / runs as u64).into();
        say(core, "a new song can be found", v);
        let mut all = vec![];
        for q in ["ember", "amber har", "tidal 77", "north album", "copper players", "zeph"].iter().cycle().take(runs * 6) {
            let t = Instant::now();
            assert!(app.find(q) > 0, "{q}");
            all.push(t.elapsed().as_secs_f64() * 1000.0);
        }
        say(core, "search as typed", spread(all));
    }
}
