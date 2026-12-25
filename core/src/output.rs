//! The way from the decoder to the device.
//!
//! The decoder writes interleaved stereo `f32` at the device's rate into a lock-free ring. The
//! device's own thread takes it out through [`stream_render`]: it never waits, allocates or makes
//! a system call. Frames are counted at both ends, so what is heard, and where it is in the song,
//! is known exactly while the next song is already being decoded.
//!
//! The ring holds about ten seconds. The decoder fills it, sleeps until it's half empty and fills
//! it again: a processor that wakes every few seconds instead of a hundred times each.

use std::cell::UnsafeCell;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering::*};
use std::sync::{Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

use rtrb::{Consumer, Producer, RingBuffer};

/// Frames the ring holds: 10.9 s at 48 kHz, 2.7 s at 192 kHz. 4 MiB.
pub const RING: usize = 1 << 19;
/// Frames a fade takes, so nothing clicks: pausing, resuming, jumping, the volume.
const FADE: f32 = 512.0;
/// The last frames heard, for what moves with the music: this many are looked at.
pub const HEARD: usize = 1 << 12;
/// And this many kept: a device may take 4,096 at once, long before they're heard.
const KEPT: usize = 1 << 14;

const NEVER: u64 = u64::MAX;

pub struct Output {
    producer: Mutex<Producer<f32>>,
    render: UnsafeCell<Render>,
    /// Someone is in `render`: there is one device, but its thread changes with the device.
    rendering: AtomicBool,

    /// Frames ever written, and ever taken out.
    written: AtomicU64,
    played: AtomicU64,
    /// From this frame on, up to `to`, nothing is to be heard any more. The device leaves it out
    /// when it gets there; `NEVER` when there's no such place.
    from: AtomicU64,
    to: AtomicU64,
    /// Leave now, not at the end of a song: fades out first.
    now: AtomicBool,
    /// Bumped on every jump: what an older one still decodes is thrown away.
    generation: AtomicU64,

    playing: AtomicBool,
    rate: AtomicU32,
    volume: AtomicU32,
    /// Frames of silence while playing with more to come.
    missed: AtomicU64,
    /// Nothing more comes after what's written.
    complete: AtomicBool,

    /// Somebody looks at `heard`.
    watched: AtomicBool,
    heard: Box<[AtomicU32]>,
    heard_count: AtomicU64,
    /// How many of them the device took last, and when, in nanoseconds since `began`.
    last_took: AtomicU64,
    last_at: AtomicU64,
    began: Instant,

    /// The decoder sleeps here while the ring is full or the player is paused.
    room: Condvar,
    sleeping: Mutex<()>,
}

struct Render {
    consumer: Consumer<f32>,
    level: f32,
}

// SAFETY: `render` is only touched by whoever holds `rendering`.
unsafe impl Sync for Output {}

fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

impl Default for Output {
    fn default() -> Self {
        let (producer, consumer) = RingBuffer::new(RING * 2);
        Output {
            producer: Mutex::new(producer),
            render: UnsafeCell::new(Render { consumer, level: 0.0 }),
            rendering: false.into(),
            written: 0.into(),
            played: 0.into(),
            from: NEVER.into(),
            to: 0.into(),
            now: false.into(),
            generation: 0.into(),
            playing: false.into(),
            rate: 48_000.into(),
            volume: 1f32.to_bits().into(),
            missed: 0.into(),
            complete: true.into(),
            watched: false.into(),
            heard: (0..KEPT).map(|_| AtomicU32::new(0)).collect(),
            heard_count: 0.into(),
            last_took: 0.into(),
            last_at: 0.into(),
            began: Instant::now(),
            room: Condvar::new(),
            sleeping: Mutex::new(()),
        }
    }
}

impl Output {
    pub fn generation(&self) -> u64 {
        self.generation.load(Acquire)
    }

    pub fn rate(&self) -> u32 {
        self.rate.load(Relaxed).max(1)
    }

    pub fn set_rate(&self, rate: u32) {
        self.rate.store(rate, Relaxed);
    }

    pub fn set_volume(&self, v: f32) {
        self.volume.store(v.clamp(0.0, 1.0).to_bits(), Relaxed);
    }

    pub fn set_playing(&self, on: bool) {
        self.playing.store(on, Release);
        self.wake();
    }

    pub fn is_playing(&self) -> bool {
        self.playing.load(Acquire)
    }

    pub fn played(&self) -> u64 {
        self.played.load(Acquire)
    }

    pub fn written(&self) -> u64 {
        self.written.load(Acquire)
    }

    pub fn missed(&self) -> u64 {
        self.missed.load(Relaxed)
    }

    /// Says whether what's written is the last there is.
    pub fn set_complete(&self, on: bool) {
        self.complete.store(on, Release);
    }

    /// Frames still to be heard.
    pub fn pending(&self) -> u64 {
        let (written, played) = (self.written(), self.played());
        let from = self.from.load(Acquire);
        let cut = if from == NEVER { 0 } else { self.to.load(Acquire).saturating_sub(from.max(played)) };
        written.saturating_sub(played).saturating_sub(cut)
    }

    /// Throws away all that wasn't heard yet and stops who is writing. Answers the new
    /// generation and the frame its audio starts at.
    pub fn flush(&self) -> (u64, u64) {
        self.cut(None)
    }

    /// Throws away what comes from `frame` on: the start of a song that isn't next any more.
    pub fn cut_from(&self, frame: u64) -> (u64, u64) {
        self.cut(Some(frame))
    }

    fn cut(&self, frame: Option<u64>) -> (u64, u64) {
        let generation = self.generation.fetch_add(1, AcqRel) + 1;
        self.wake();
        // Whoever holds this has written its last: it looks at the generation first.
        let _held = lock(&self.producer);
        let at = self.written();
        let pending = self.from.load(Acquire);
        self.to.store(at, Release);
        // An earlier cut that wasn't reached yet stays where it was.
        let from = frame.unwrap_or(0).min(pending);
        self.now.store(frame.is_none() || (pending != NEVER && self.now.load(Acquire)), Release);
        self.from.store(if at > self.played() { from } else { NEVER }, Release);
        self.complete.store(false, Release);
        // Stopped, the device won't come to take it out, and the new song needs the room.
        if !self.is_playing() && !self.rendering.swap(true, Acquire) {
            // SAFETY: as in `render`.
            let r = unsafe { &mut *self.render.get() };
            let (from, played) = (self.from.load(Acquire), self.played());
            if r.level == 0.0 && from != NEVER && played >= from {
                self.leave_out(r, from, played);
            }
            self.rendering.store(false, Release);
        }
        (generation, at)
    }

    /// Wakes the decoder to look at how things stand.
    pub fn wake(&self) {
        drop(lock(&self.sleeping));
        self.room.notify_all();
    }

    /// Sleeps until `ready`, a wake, or this long; `ready` is asked after every wake.
    pub fn sleep_until(&self, longest: Option<Duration>, ready: impl Fn() -> bool) {
        let mut held = lock(&self.sleeping);
        while !ready() {
            match longest {
                Some(t) => {
                    drop(self.room.wait_timeout(held, t));
                    return;
                }
                None => held = self.room.wait(held).unwrap_or_else(|e| e.into_inner()),
            }
        }
    }

    /// Writes frames, sleeping whenever the ring is full until it's half empty. `rested` is called
    /// after each sleep: the moment to do what can wait. False once a jump made this writer stale.
    pub fn write(&self, mut samples: &[f32], generation: u64, mut rested: impl FnMut()) -> bool {
        while !samples.is_empty() {
            let wrote = {
                let mut p = lock(&self.producer);
                if self.generation() != generation {
                    return false;
                }
                let n = p.slots().min(samples.len()) & !1;
                if n > 0 {
                    let (head, rest) = samples.split_at(n);
                    if let Ok(chunk) = p.write_chunk_uninit(n) {
                        chunk.fill_from_iter(head.iter().copied());
                    }
                    samples = rest;
                    self.written.fetch_add(n as u64 / 2, AcqRel);
                }
                n
            };
            if wrote == 0 {
                self.wait_for_room(generation);
                rested();
            }
        }
        self.generation() == generation
    }

    fn wait_for_room(&self, generation: u64) {
        let half = RING as u64 / 2;
        let held = || self.written().saturating_sub(self.played());
        while held() > half && self.generation() == generation {
            // Paused, nothing leaves the ring: whoever plays again wakes this.
            let until = self.is_playing().then(|| {
                let ms = (held() - half) * 1000 / u64::from(self.rate());
                Duration::from_millis(ms.max(16))
            });
            let playing = self.is_playing();
            self.sleep_until(until, || held() <= half || self.generation() != generation || self.is_playing() != playing);
        }
    }

    // ---- what moves with the music ------------------------------------------------------------

    /// Keeps the last frames heard while somebody looks at them; it costs nothing otherwise.
    pub fn watch(&self, on: bool) {
        self.watched.store(on, Relaxed);
    }

    /// The last `out.len()` frames heard as one channel, before the volume, oldest first.
    pub fn recent(&self, out: &mut [f32]) {
        let (count, took) = (self.heard_count.load(Acquire), self.last_took.load(Relaxed));
        // Taken all at once, heard one after the other.
        let since = (self.began.elapsed().as_nanos() as u64).saturating_sub(self.last_at.load(Relaxed));
        let end = (count - took + (since * u64::from(self.rate()) / 1_000_000_000).min(took)) as usize;
        let n = out.len().min(HEARD);
        for (i, o) in out[..n].iter_mut().enumerate() {
            *o = f32::from_bits(self.heard[(end + KEPT - n + i) % KEPT].load(Relaxed));
        }
    }

    // ---- the device's side --------------------------------------------------------------------

    /// Fills both channels; what isn't there is silence. Answers how many frames were real.
    pub fn render(&self, left: &mut [f32], right: &mut [f32]) -> usize {
        left.fill(0.0);
        right.fill(0.0);
        if self.rendering.swap(true, Acquire) {
            return 0;
        }
        // SAFETY: `rendering` was false, so nobody else is here until it is again.
        let n = self.fill(unsafe { &mut *self.render.get() }, left, right);
        self.rendering.store(false, Release);
        n
    }

    fn fill(&self, r: &mut Render, left: &mut [f32], right: &mut [f32]) -> usize {
        let (mut at, frames) = (0, left.len().min(right.len()));
        let playing = self.playing.load(Acquire);
        while at < frames {
            let played = self.played.load(Relaxed);
            let from = self.from.load(Acquire);
            let leaving = from != NEVER && self.now.load(Acquire);
            if from != NEVER && (played >= from && !(leaving && r.level > 0.0)) {
                self.leave_out(r, from, played);
                continue;
            }
            let target = if playing && !leaving { f32::from_bits(self.volume.load(Relaxed)) } else { 0.0 };
            if target == 0.0 && r.level == 0.0 && !playing {
                break;
            }
            let mut n = (r.consumer.slots() / 2).min(frames - at);
            if from != NEVER && !leaving {
                n = n.min((from - played) as usize);
            }
            if leaving {
                n = n.min((r.level * FADE).ceil() as usize);
            }
            let Ok(chunk) = r.consumer.read_chunk(n * 2) else { break };
            if n == 0 {
                if leaving {
                    // Nothing left to fade.
                    r.level = 0.0;
                    continue;
                }
                break;
            }
            let (a, b) = chunk.as_slices();
            let samples = a.as_chunks::<2>().0.iter().chain(b.as_chunks::<2>().0);
            let out = left[at..at + n].iter_mut().zip(&mut right[at..at + n]);
            if self.watched.load(Relaxed) {
                self.remember(a.as_chunks::<2>().0.iter().chain(b.as_chunks::<2>().0));
            }
            if r.level == target {
                for ((l, r), s) in out.zip(samples) {
                    (*l, *r) = (s[0] * target, s[1] * target);
                }
            } else {
                for ((l, rr), s) in out.zip(samples) {
                    r.level = if target > r.level { (r.level + 1.0 / FADE).min(target) } else { (r.level - 1.0 / FADE).max(target) };
                    (*l, *rr) = (s[0] * r.level, s[1] * r.level);
                }
            }
            chunk.commit_all();
            self.played.fetch_add(n as u64, Release);
            at += n;
        }
        if at < frames && playing && !self.complete.load(Relaxed) {
            self.missed.fetch_add((frames - at) as u64, Relaxed);
        }
        at
    }

    /// Takes out what a jump made stale.
    fn leave_out(&self, r: &mut Render, from: u64, played: u64) {
        let to = self.to.load(Acquire);
        let stale = (to.saturating_sub(played) as usize).min(r.consumer.slots() / 2);
        if let Ok(chunk) = r.consumer.read_chunk(stale * 2) {
            chunk.commit_all();
            self.played.fetch_add(stale as u64, Release);
        }
        // Unless it was moved meanwhile, that's done.
        if self.to.load(Acquire) <= self.played.load(Relaxed) {
            let _ = self.from.compare_exchange(from, NEVER, AcqRel, Acquire);
        }
    }

    fn remember<'a>(&self, frames: impl Iterator<Item = &'a [f32; 2]>) {
        let mut at = self.heard_count.load(Relaxed);
        let before = at;
        for f in frames {
            self.heard[at as usize % KEPT].store(((f[0] + f[1]) * 0.5).to_bits(), Relaxed);
            at += 1;
        }
        self.last_took.store(at - before, Relaxed);
        self.last_at.store(self.began.elapsed().as_nanos() as u64, Relaxed);
        self.heard_count.store(at, Release);
    }
}

/// What the device's thread calls: fills `frames` of both channels and answers how many were real.
///
/// # Safety
/// `output` is an [`Output`] that lives until the device has stopped, and `left` and `right` hold
/// `frames` floats each.
pub unsafe extern "C" fn stream_render(output: *const Output, left: *mut f32, right: *mut f32, frames: u32) -> u32 {
    // SAFETY: the caller's word, above.
    let (output, l, r) = unsafe {
        (&*output, std::slice::from_raw_parts_mut(left, frames as usize), std::slice::from_raw_parts_mut(right, frames as usize))
    };
    output.render(l, r) as u32
}

#[cfg(test)]
mod tests {
    use super::*;

    fn play(o: &Output, n: usize) -> Vec<f32> {
        let (mut l, mut r) = (vec![0.0; n], vec![0.0; n]);
        o.render(&mut l, &mut r);
        assert_eq!(l, r);
        l
    }

    fn full(o: &Output, value: f32, frames: usize) {
        assert!(o.write(&vec![value; frames * 2], o.generation(), || {}));
    }

    fn steepest(all: &[f32]) -> f32 {
        all.windows(2).map(|w| (w[1] - w[0]).abs()).fold(0.0, f32::max)
    }

    #[test]
    fn samples_come_out_as_they_went_in() {
        let o = Output::default();
        let song: Vec<f32> = (0..4096).map(|i| (i as f32 * 0.37).sin()).collect();
        let stereo: Vec<f32> = song.iter().flat_map(|s| [*s, *s]).collect();
        full(&o, 0.0, 512);
        o.write(&stereo, 0, || {});
        o.set_playing(true);
        play(&o, 512); // the fade in
        assert_eq!(play(&o, 4096), song, "bit for bit at full volume");
    }

    #[test]
    fn nothing_clicks_when_pausing_jumping_or_turning_it_down() {
        let o = Output::default();
        full(&o, 1.0, 65_536);
        o.set_playing(true);
        let mut all = play(&o, 1000);
        o.set_playing(false);
        all.extend(play(&o, 1000));
        let paused_at = o.played();
        assert_eq!(play(&o, 1000), vec![0.0; 1000]);
        assert_eq!(o.played(), paused_at, "paused, the song stays where it is");
        o.set_playing(true);
        all.extend(play(&o, 2000));
        o.set_volume(0.25);
        all.extend(play(&o, 2000));
        assert_eq!(all.last(), Some(&0.25));
        o.flush();
        full(&o, 1.0, 4096);
        all.extend(play(&o, 2000));
        assert!(steepest(&all) < 1.0 / 500.0, "{}", steepest(&all));
    }

    #[test]
    fn a_jump_throws_away_what_was_buffered_and_who_was_writing() {
        let o = Output::default();
        full(&o, 0.5, 10_000);
        o.set_playing(true);
        play(&o, 2000);
        let (generation, at) = o.flush();
        assert!(!o.write(&[1.0; 64], generation - 1, || {}));
        assert_eq!((at, o.pending()), (10_000, 0));
        full(&o, -0.5, 4000);
        assert_eq!(o.pending(), 4000);
        let after = play(&o, 3000);
        assert!(after[..500].iter().all(|s| *s >= 0.0) && after[600..].iter().all(|s| *s <= 0.0));
        assert_eq!(after.last(), Some(&-0.5));
    }

    #[test]
    fn a_song_that_is_no_longer_next_is_left_out_on_the_frame() {
        let o = Output::default();
        full(&o, 0.25, 5000);
        full(&o, 0.5, 5000); // was next
        o.set_playing(true);
        play(&o, 1000);
        o.cut_from(5000);
        full(&o, 0.75, 5000); // is now
        assert_eq!(o.pending(), 9000);
        let rest = play(&o, 9000);
        assert!(rest[..4000].iter().all(|s| *s == 0.25));
        assert!(rest[4000..].iter().all(|s| *s == 0.75));
        // Twice before it got there.
        full(&o, 0.1, 100);
        let at = o.written();
        full(&o, 0.2, 100);
        o.cut_from(at);
        full(&o, 0.3, 100);
        o.cut_from(at);
        full(&o, 0.4, 100);
        assert_eq!(play(&o, 200), [vec![0.1; 100], vec![0.4; 100]].concat());
        assert_eq!(o.pending(), 0);
    }

    #[test]
    fn silence_is_counted_only_while_more_should_come() {
        let o = Output::default();
        o.set_playing(true);
        o.set_complete(false);
        play(&o, 100);
        assert_eq!(o.missed(), 100);
        o.set_complete(true);
        play(&o, 100);
        o.set_playing(false);
        play(&o, 100);
        assert_eq!(o.missed(), 100);
    }

    #[test]
    fn a_full_ring_sleeps_until_half_and_a_paused_one_until_told() {
        let o = std::sync::Arc::new(Output::default());
        full(&o, 0.1, RING);
        let rests = std::sync::Arc::new(AtomicU64::new(0));
        let (o2, r2) = (o.clone(), rests.clone());
        let t = std::thread::spawn(move || o2.write(&[0.2; 2048], 0, || {
            r2.fetch_add(1, Relaxed);
        }));
        std::thread::sleep(Duration::from_millis(100));
        assert_eq!(rests.load(Relaxed), 0, "paused: asleep for good");
        o.set_rate(48_000);
        o.set_playing(true);
        for _ in 0..RING / 2 / 4096 + 1 {
            play(&o, 4096);
        }
        o.wake();
        assert!(t.join().unwrap());
        assert_eq!(rests.load(Relaxed), 1);
    }
}
