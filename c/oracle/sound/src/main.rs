//! What the Rust core answers for a file, for the C to be compared with.
//!
//!   decode <file> <out.f32> [ms]    what comes out, interleaved; its rate, channels and frames
//!   tone <in.f32> <out.f32> <from> <to> [db peak]
//!   tonespeed <from> <to>           ms of processor for 20 s
//!   speed <file>                    how many times faster than it plays
//!   play <file> <seconds> <rate>    processor and memory, taken 4,096 frames at a time as a device does
//!   vectors <file>…                 for c/tests: name, rate, channels, frames, a hash of what's lossless, samples
//!   tags <file>…                    a line of JSON for each
#![allow(dead_code)]

#[path = "../../../../core/src/decode.rs"]
mod decode;
mod library;
#[path = "../../../../core/src/mp4.rs"]
mod mp4;
#[path = "../../../../core/src/output.rs"]
mod output;
#[path = "../../../../core/src/player.rs"]
mod player;
#[path = "../../../../core/src/queue.rs"]
mod queue;
#[path = "../../../../core/src/scan.rs"]
mod scan;
#[path = "../../../../core/src/tone.rs"]
mod tone;
mod types;

use std::path::Path;

use decode::{At, Decoder};

fn open(file: &str) -> anyhow::Result<Decoder> {
    Decoder::open(Box::new(std::fs::File::open(file)?), Path::new(file).extension().and_then(|e| e.to_str()))
}

fn bytes(samples: &[f32]) -> Vec<u8> {
    samples.iter().flat_map(|s| s.to_le_bytes()).collect()
}

fn floats(file: &str) -> Vec<f32> {
    std::fs::read(file).unwrap().as_chunks::<4>().0.iter().map(|b| f32::from_le_bytes(*b)).collect()
}

fn decode(file: &str, out: &str, ms: Option<u32>) -> anyhow::Result<()> {
    let mut d = open(file)?;
    if let Some(ms) = ms {
        d.seek(At::Ms(ms))?;
    }
    let (mut all, mut channels) = (vec![], 0);
    let ended = loop {
        match d.next() {
            Ok(Some((s, c, _))) => {
                channels = c;
                all.extend_from_slice(s);
            }
            Ok(None) => break String::new(),
            Err(e) => break format!(" then {e:#}"),
        }
    };
    std::fs::write(out, bytes(&all))?;
    println!("{} {} {}{ended}", d.rate, channels, all.len() / channels.max(1));
    Ok(())
}

fn tone(args: &[String]) {
    let input = floats(&args[0]);
    let (from, to) = (args[2].parse().unwrap(), args[3].parse().unwrap());
    let gain = match args.get(4..6) {
        Some([db, peak]) => tone::Gain::spotify(db.parse().unwrap(), peak.parse().unwrap()),
        _ => tone::Gain::NONE,
    };
    let mut t = tone::Tone::new(to);
    let mut out = t.song(from, gain).to_vec();
    for part in input.chunks(2304) {
        out.extend_from_slice(t.push(part, 2));
    }
    out.extend_from_slice(t.finish());
    std::fs::write(&args[1], bytes(&out)).unwrap();
}

struct One(String);

impl player::Supply for One {
    fn open(&self, _: &types::Track, _: &dyn Fn() -> bool) -> anyhow::Result<player::Opened> {
        let ext = Path::new(&self.0).extension().and_then(|e| e.to_str()).map(str::to_string);
        Ok(player::Opened { source: Box::new(std::fs::File::open(&self.0)?), ext, gain: tone::Gain::NONE })
    }
    fn prepare(&self, _: std::sync::Arc<types::Track>) {}
    fn starts_at(&self, _: &types::Track) -> u32 {
        0
    }
}

#[repr(C)]
#[derive(Default)]
struct Usage {
    user: [i64; 2],
    system: [i64; 2],
    rest: [i64; 14],
}

unsafe extern "C" {
    fn getrusage(who: i32, usage: *mut Usage) -> i32;
}

/// Milliseconds of processor, the most memory in bytes, and how often it slept.
fn usage() -> (f64, i64, i64) {
    let mut u = Usage::default();
    // SAFETY: as large as the system's struct.
    unsafe { getrusage(0, &mut u) };
    let ms = |t: [i64; 2]| t[0] as f64 * 1e3 + (t[1] & 0xffff_ffff) as f64 / 1e3;
    (ms(u.user) + ms(u.system), u.rest[0], u.rest[12])
}

fn play(file: &str, seconds: u64, rate: u32) {
    let p = player::Player::new(std::sync::Arc::new(One(file.into())), std::sync::Arc::new(|_| {}));
    let tracks = (0..64).map(|_| std::sync::Arc::new(types::Track { duration_ms: 20_000, ..Default::default() })).collect();
    p.set_device(rate, 0);
    p.play(tracks, 0, None, None, false);
    std::thread::sleep(std::time::Duration::from_millis(512));
    let (mut l, mut r) = ([0f32; 4096], [0f32; 4096]);
    let (start, before) = (std::time::Instant::now(), usage());
    for i in 0..seconds * u64::from(rate) / 4096 {
        p.out.render(&mut l, &mut r);
        let next = std::time::Duration::from_micros((i + 1) * 4096 * 1_000_000 / u64::from(rate));
        std::thread::sleep(next.saturating_sub(start.elapsed()));
    }
    let after = usage();
    println!("{:.1} ms of processor in {seconds} s, {} wakes, {:.1} MiB at the most, {} frames missed", after.0 - before.0, after.2 - before.2, after.1 as f64 / 1048576.0, p.out.missed());
}

const POINTS: usize = 16;

/// Every sample in a hash where there's one right answer; where rounding differs, some of them.
fn vector(file: &str) -> anyhow::Result<String> {
    let mut d = open(file)?;
    let (mut all, mut channels) = (vec![], 1);
    while let Some((s, c, _)) = d.next()? {
        channels = c;
        all.extend_from_slice(s);
    }
    let name = Path::new(file).file_name().unwrap().to_str().unwrap();
    let exact = ["flac", "wav", "aiff", "aifc"].iter().any(|e| name.ends_with(e)) || name.contains("alac");
    let hash = bytes(&all).iter().fold(0xcbf2_9ce4_8422_2325u64, |h, b| (h ^ u64::from(*b)).wrapping_mul(0x100_0000_01b3));
    let points: Vec<String> = (0..POINTS).map(|i| all[all.len() / POINTS * i + all.len() / POINTS / 2].to_string()).collect();
    Ok(format!("{name} {} {channels} {} {:016x} {}", d.rate, all.len() / channels, if exact { hash } else { 0 }, points.join(" ")))
}

fn tone_speed(from: u32, to: u32) {
    let input: Vec<f32> = (0..from as usize * 40).map(|i| (i as f32 * 0.05).sin() * 0.5).collect();
    let mut best = f64::MAX;
    for _ in 0..8 {
        let mut t = tone::Tone::new(to);
        t.song(from, tone::Gain::NONE);
        let began = std::time::Instant::now();
        let mut frames = 0;
        for part in input.chunks(8192) {
            frames += t.push(part, 2).len();
        }
        std::hint::black_box(frames);
        best = best.min(began.elapsed().as_secs_f64());
    }
    println!("{:.2} ms", best * 1000.0);
}

fn speed(file: &str) -> anyhow::Result<()> {
    let mut best = f64::MAX;
    let mut seconds = 0.0;
    for _ in 0..4 {
        let began = std::time::Instant::now();
        let mut d = open(file)?;
        let mut frames = 0;
        while let Some((s, c, _)) = d.next()? {
            frames += s.len() / c;
        }
        best = best.min(began.elapsed().as_secs_f64());
        seconds = frames as f64 / f64::from(d.rate);
    }
    println!("{:.0}", seconds / best);
    Ok(())
}

fn tags(file: &str) -> serde_json::Value {
    let new = scan::New { path: file.into(), rel: file.into(), mtime: 0, size: 0 };
    let cover = std::cell::RefCell::new(None);
    let keep = |b: Vec<u8>| {
        *cover.borrow_mut() = Some(b.clone());
        Some(String::new())
    };
    // Only what is in the file, not the picture beside it.
    let mut folders = scan::FolderCovers::new();
    folders.insert(Path::new(file).parent().unwrap().into(), None);
    match scan::read(&new, &mut folders, &keep) {
        Err(_) => serde_json::Value::Null,
        Ok(s) => serde_json::json!({
            "title": s.title, "artist": s.artist, "album_artist": s.album_artist, "album": s.album, "track": s.track_no, "disc": s.disc_no,
            "year": s.year, "ms": s.duration_ms, "quality": s.quality, "gain": s.gain, "peak": s.peak,
            "cover": cover.borrow().as_ref().map(|b| b.len()),
        }),
    }
}

fn main() -> anyhow::Result<()> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    match args.first().map(String::as_str) {
        Some("decode") => decode(&args[1], &args[2], args.get(3).map(|a| a.parse().unwrap()))?,
        Some("tone") => tone(&args[1..]),
        Some("tonespeed") => tone_speed(args[1].parse()?, args[2].parse()?),
        Some("speed") => speed(&args[1])?,
        Some("play") => play(&args[1], args[2].parse()?, args[3].parse()?),
        Some("vectors") => args[1..].iter().try_for_each(|f| vector(f).map(|v| println!("{v}")))?,
        Some("tags") => args[1..].iter().for_each(|f| println!("{}", tags(f))),
        _ => anyhow::bail!("decode, tone, speed or tags"),
    }
    Ok(())
}
