//! The transport: what plays, and where it is.
//!
//! One thread decodes the queue into the output, song after song, about ten seconds ahead of what
//! is heard; another sleeps until the next thing that matters (a song begins, counts as heard,
//! ends) and tells the app. Which song is audible, and where, comes from the device's own count of
//! frames. While music plays neither wakes more than once every few seconds, and paused never.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, Weak};
use std::time::{Duration, Instant};

use symphonia::core::io::MediaSource;

use crate::decode::{At, Decoder};
use crate::output::Output;
use crate::queue::{Entry, Queue, Saved};
use crate::tone::{Gain, Tone};
use crate::types::*;

/// Where the player gets songs, and what it has to know of them.
pub trait Supply: Send + Sync {
    /// A song's sound. Blocks while it's on its way, as long as `still` holds.
    fn open(&self, track: &Track, still: &dyn Fn() -> bool) -> anyhow::Result<Opened>;
    /// This song is next, in about a minute.
    fn prepare(&self, track: Arc<Track>);
    /// Where a song starts when nothing says otherwise: a podcast episode where it was left.
    fn starts_at(&self, track: &Track) -> u32;
}

pub struct Opened {
    pub source: Box<dyn MediaSource>,
    /// The file's extension.
    pub ext: Option<String>,
    pub gain: Gain,
}

/// The song is fine and the way to it isn't: no network, or a connection that broke.
#[derive(Debug, Clone, thiserror::Error)]
#[error("{0}")]
pub struct Unreachable(pub String);

pub enum Event {
    /// The status, the song or the queue changed.
    Changed,
    /// Another song is heard.
    Began(Arc<Track>),
    /// Ten seconds of it were heard, or half of a shorter one: History counts it.
    Counted { track: Arc<Track>, began: i64 },
    /// Half of it was heard, or four minutes: Last.fm's rule.
    Heard { track: Arc<Track>, began: i64 },
    /// The queue's songs changed.
    Queue(Saved),
    /// Where it is, to go on from after the app is gone: an index in the queue and a time.
    Place { index: u32, ms: u32, track: Arc<Track> },
    /// It was heard to its end.
    Finished(Arc<Track>),
    Failed(String),
}

pub type Tell = Arc<dyn Fn(Event) + Send + Sync>;

/// Sound from `frame` on is this song, from `ms`.
#[derive(Clone, Copy, Debug)]
struct Segment {
    frame: u64,
    key: u64,
    ms: u32,
    /// All of the song is decoded: what comes after this in `segments` means it was heard to its end.
    whole: bool,
}

/// What was heard of the song playing, over jumps and pauses.
#[derive(Clone, Copy, Default)]
struct Heard {
    key: Option<u64>,
    /// In earlier segments, and in this one.
    before: u64,
    here: u64,
    began: i64,
    counted: bool,
    scrobbled: bool,
    prepared: bool,
}

#[derive(Default)]
struct State {
    queue: Queue,
    status: PlaybackStatus,
    segments: VecDeque<Segment>,
    /// Where it stands while nothing of it is buffered.
    rest: u32,
    /// The song being decoded, by its key; none when there's nobody decoding.
    feeding: Option<u64>,
    /// Everything there is has been decoded.
    done: bool,
    /// The segment last told of.
    told: Option<(u64, u64)>,
    heard: Heard,
    waiting: bool,
}

pub struct Player {
    pub out: Arc<Output>,
    state: Mutex<State>,
    supply: Arc<dyn Supply>,
    tell: Tell,
    bell: Arc<Bell>,
    /// One place at a time: an older one is never noted after a newer.
    placing: Mutex<()>,
    /// From the device's buffers to the ear, in milliseconds: long over AirPlay.
    latency: AtomicU32,
}

/// Wakes the clock.
#[derive(Default)]
struct Bell {
    rung: Mutex<bool>,
    changed: Condvar,
}

impl Bell {
    fn ring(&self) {
        *self.rung.lock().unwrap_or_else(|e| e.into_inner()) = true;
        self.changed.notify_all();
    }

    fn wait(&self, longest: Option<Duration>) {
        let mut rung = self.rung.lock().unwrap_or_else(|e| e.into_inner());
        while !*rung {
            rung = match longest {
                Some(t) => {
                    let (mut r, late) = self.changed.wait_timeout(rung, t).unwrap_or_else(|e| e.into_inner());
                    *r |= late.timed_out();
                    r
                }
                None => self.changed.wait(rung).unwrap_or_else(|e| e.into_inner()),
            };
        }
        *rung = false;
    }
}

impl Drop for Player {
    fn drop(&mut self) {
        self.out.flush();
        self.out.set_playing(false);
        self.bell.ring();
    }
}

/// This long before a song ends the next is fetched.
const PREPARE_MS: u64 = 65_536;
/// Silence for this long is said to be waiting.
const PATIENCE: Duration = Duration::from_millis(512);
/// Without a way to the song and with nothing left to hear, it's paused after this.
const GIVE_UP: Duration = Duration::from_secs(32);
/// Songs in a row that can't be played before it stops.
const FAILURES: usize = 5;

enum End {
    Finished,
    /// A jump: somebody else plays now.
    Stale,
    /// No way to the song: it stands at this place.
    Stuck(u32, String),
}

impl Player {
    pub fn new(supply: Arc<dyn Supply>, tell: Tell) -> Arc<Player> {
        let p = Arc::new(Player {
            out: Arc::default(),
            state: Mutex::default(),
            supply,
            tell,
            bell: Arc::default(),
            placing: Mutex::default(),
            latency: AtomicU32::new(0),
        });
        let (weak, bell): (Weak<Player>, _) = (Arc::downgrade(&p), p.bell.clone());
        let run = move || {
            let mut stuck = (0, Duration::ZERO);
            while let Some(p) = weak.upgrade() {
                let wait = p.tick(&mut stuck);
                drop(p);
                bell.wait(wait);
            }
        };
        std::thread::Builder::new().name("stream-clock".into()).spawn(run).expect("a thread");
        p
    }

    fn lock(&self) -> MutexGuard<'_, State> {
        self.state.lock().unwrap_or_else(|e| e.into_inner())
    }

    fn say(&self, e: Event) {
        (self.tell)(e);
    }

    /// Opens on the song the app was left on, paused where it was.
    pub fn restore(&self, saved: Saved, index: usize, ms: u32, track: impl Fn(&str) -> Option<Arc<Track>>) {
        let mut s = self.lock();
        s.queue.restore(saved, index, track);
        if !s.queue.entries.is_empty() {
            s.rest = ms;
            s.status = PlaybackStatus::Paused;
        }
    }

    // ---- where it is --------------------------------------------------------------------------

    fn audible(&self, s: &State) -> Option<Segment> {
        let played = self.out.played();
        s.segments.iter().rev().find(|g| g.frame <= played).copied()
    }

    fn position(&self, s: &State) -> u32 {
        let Some(g) = self.audible(s) else { return s.rest };
        let ms = u64::from(g.ms) + (self.out.played() - g.frame) * 1000 / u64::from(self.out.rate());
        let end = s.queue.current().map_or(0, |e| e.track.duration_ms);
        (ms as u32).min(if end == 0 { u32::MAX } else { end })
    }

    /// Where the song is as it's heard, in milliseconds.
    pub fn position_ms(&self) -> u32 {
        let s = self.lock();
        let ms = self.position(&s);
        if s.status == PlaybackStatus::Playing { ms.saturating_sub(self.latency.load(Ordering::Relaxed)) } else { ms }
    }

    pub fn state(&self) -> PlayerState {
        let position_ms = self.position_ms();
        let s = self.lock();
        PlayerState {
            status: s.status,
            track: s.queue.current().map(|e| (*e.track).clone()),
            position_ms,
            at_ms: now_ms(),
            waiting: s.waiting,
            shuffle: s.queue.shuffle,
            repeat: s.queue.repeat,
            queue_version: s.queue.version,
            context_title: s.queue.context_title.clone(),
            context_id: s.queue.context_id.clone(),
        }
    }

    pub fn status(&self) -> PlaybackStatus {
        self.lock().status
    }

    pub fn current(&self) -> Option<Arc<Track>> {
        self.lock().queue.current().map(|e| e.track.clone())
    }

    pub fn queue<T>(&self, f: impl FnOnce(&Queue) -> T) -> T {
        f(&self.lock().queue)
    }

    // ---- transport ----------------------------------------------------------------------------

    /// Plays these songs from `start`.
    pub fn play(self: &Arc<Self>, tracks: Vec<Arc<Track>>, start: usize, title: Option<String>, id: Option<String>, shuffle: bool) {
        if tracks.is_empty() {
            return;
        }
        let saved = {
            let mut s = self.lock();
            s.queue.set(tracks, start, title, id, shuffle);
            let at = s.queue.current;
            self.start(&mut s, at, 0, true);
            s.queue.save()
        };
        self.say(Event::Queue(saved));
        self.changed();
    }

    /// Starts entry `index` at `ms`, throwing away what's buffered; paused if not `playing`.
    fn start(self: &Arc<Self>, s: &mut State, index: usize, ms: u32, playing: bool) {
        let Some(e) = s.queue.entries.get(index).cloned() else { return self.stop(s) };
        let ms = if ms == 0 { self.supply.starts_at(&e.track) } else { ms };
        let (generation, _) = self.out.flush();
        s.segments.clear();
        (s.queue.current, s.rest, s.done, s.waiting, s.told) = (index, ms, false, false, None);
        s.status = if playing { PlaybackStatus::Playing } else { PlaybackStatus::Paused };
        self.feed(s, generation, e.key, ms);
        self.out.set_playing(playing);
    }

    fn feed(self: &Arc<Self>, s: &mut State, generation: u64, key: u64, ms: u32) {
        (s.feeding, s.done) = (Some(key), false);
        self.out.set_complete(false);
        let me = self.clone();
        std::thread::Builder::new().name("stream-decode".into()).spawn(move || me.decode(generation, key, ms)).expect("a thread");
    }

    fn stop(&self, s: &mut State) {
        self.out.flush();
        self.out.set_playing(false);
        s.segments.clear();
        (s.status, s.rest, s.feeding, s.done, s.waiting) = (PlaybackStatus::Stopped, 0, None, false, false);
    }

    fn changed(&self) {
        self.bell.ring();
        self.keep_place();
        self.say(Event::Changed);
    }

    fn keep_place(&self) {
        let _one = self.placing.lock().unwrap_or_else(|e| e.into_inner());
        let place = {
            let s = self.lock();
            s.queue.current().map(|e| Event::Place { index: s.queue.current as u32, ms: self.position(&s), track: e.track.clone() })
        };
        if let Some(p) = place {
            self.say(p);
        }
    }

    pub fn pause(&self) {
        {
            let mut s = self.lock();
            if s.status != PlaybackStatus::Playing {
                return;
            }
            (s.status, s.waiting) = (PlaybackStatus::Paused, false);
            self.out.set_playing(false);
        }
        self.changed();
    }

    pub fn resume(self: &Arc<Self>) {
        {
            let mut s = self.lock();
            let (at, has) = (s.queue.current, !s.queue.entries.is_empty());
            match s.status {
                PlaybackStatus::Playing => return,
                PlaybackStatus::Paused if s.feeding.is_some() || self.out.pending() > 0 => {
                    s.status = PlaybackStatus::Playing;
                    self.out.set_playing(true);
                }
                _ if !has => return,
                status => {
                    let ms = if status == PlaybackStatus::Paused { self.position(&s) } else { 0 };
                    self.start(&mut s, at, ms, true);
                }
            }
        }
        self.changed();
    }

    pub fn toggle(self: &Arc<Self>) {
        if self.status() == PlaybackStatus::Playing { self.pause() } else { self.resume() }
    }

    pub fn next(self: &Arc<Self>) {
        {
            let mut s = self.lock();
            match s.queue.skip() {
                Some(i) => self.start(&mut s, i, 0, true),
                None => self.stop(&mut s),
            }
        }
        self.changed();
    }

    /// The songs a swipe goes to: the one before and the one after.
    pub fn beside(&self) -> (Option<Arc<Track>>, Option<Arc<Track>>) {
        let s = self.lock();
        let at = |i: Option<usize>| i.and_then(|i| s.queue.entries.get(i)).map(|e| e.track.clone());
        (at(s.queue.current.checked_sub(1)), at(s.queue.skip()))
    }

    /// The song before, wherever this one is.
    pub fn back(self: &Arc<Self>) {
        {
            let mut s = self.lock();
            let at = s.queue.current.saturating_sub(1);
            self.start(&mut s, at, 0, true);
        }
        self.changed();
    }

    /// The start of the song, or the one before within its first three seconds.
    pub fn previous(self: &Arc<Self>) {
        {
            let mut s = self.lock();
            let at = s.queue.current;
            let back = self.position(&s) <= 3000 && at > 0;
            self.start(&mut s, at - usize::from(back), 0, true);
        }
        self.changed();
    }

    pub fn seek(self: &Arc<Self>, ms: u32) {
        {
            let mut s = self.lock();
            let (at, playing) = (s.queue.current, s.status == PlaybackStatus::Playing);
            if s.queue.entries.is_empty() {
                return;
            }
            let end = s.queue.current().map_or(0, |e| e.track.duration_ms);
            // Not `0`, which means wherever an episode was left.
            self.start(&mut s, at, ms.min(end.saturating_sub(1).max(1)).max(1), playing);
        }
        self.changed();
    }

    pub fn jump(self: &Arc<Self>, key: u64) {
        {
            let mut s = self.lock();
            let Some(i) = s.queue.index_of(key) else { return };
            self.start(&mut s, i, 0, true);
        }
        self.changed();
    }

    /// Puts a song up paused at `ms`, as if the app had been left on it there.
    pub fn cue(&self, track: Arc<Track>, ms: u32) {
        let saved = {
            let mut s = self.lock();
            self.stop(&mut s);
            s.queue.set(vec![track], 0, None, None, false);
            (s.status, s.rest, s.told) = (PlaybackStatus::Paused, ms, None);
            s.queue.save()
        };
        self.say(Event::Queue(saved));
        self.changed();
    }

    /// The device's rate, and how long its sound takes to the ear. What's buffered at another rate
    /// is decoded again, so it plays at the right pitch.
    pub fn set_device(self: &Arc<Self>, rate: u32, latency_ms: u32) {
        self.latency.store(latency_ms, Ordering::Relaxed);
        if rate == 0 || self.out.rate() == rate {
            return;
        }
        let mut s = self.lock();
        let ms = self.position(&s);
        let buffered = s.feeding.is_some() || self.out.pending() > 0;
        self.out.set_rate(rate);
        if buffered && s.status != PlaybackStatus::Stopped {
            let (at, playing) = (s.queue.current, s.status == PlaybackStatus::Playing);
            self.start(&mut s, at, ms.max(1), playing);
        }
    }

    /// Changes the queue. What's decoded already of a song that isn't next any more is left out,
    /// however close it is.
    pub fn edit(self: &Arc<Self>, f: impl FnOnce(&mut Queue)) {
        let saved = {
            let mut s = self.lock();
            let before = s.queue.version;
            f(&mut s.queue);
            if s.queue.version == before {
                s.queue.version += 1;
            }
            if s.status != PlaybackStatus::Stopped {
                self.follow(&mut s);
            }
            s.queue.save()
        };
        self.say(Event::Queue(saved));
        self.bell.ring();
        self.say(Event::Changed);
    }

    /// Checks what's decoded after the audible song against the queue.
    fn follow(self: &Arc<Self>, s: &mut State) {
        let played = self.out.played();
        let mut at = match self.audible(s) {
            Some(g) => s.queue.index_of(g.key),
            None => Some(s.queue.current),
        };
        let ahead = s.segments.iter().position(|g| g.frame > played).unwrap_or(s.segments.len());
        // With nothing audible yet, the first segment is the current song itself.
        let ahead = if s.segments.front().is_some_and(|g| g.frame > played) { ahead + 1 } else { ahead };
        for i in ahead..s.segments.len() {
            let next = at.and_then(|a| s.queue.after(a));
            if next.map(|n| s.queue.entries[n].key) != Some(s.segments[i].key) {
                let (generation, _) = self.out.cut_from(s.segments[i].frame);
                s.segments.truncate(i);
                return self.go_on(s, generation, next);
            }
            at = next;
        }
        // The one being fetched, of which there's nothing yet.
        let last = s.segments.back().map(|g| g.key);
        match s.feeding {
            Some(key) if Some(key) != last && !s.segments.is_empty() => {
                let next = at.and_then(|a| s.queue.after(a));
                if next.map(|n| s.queue.entries[n].key) != Some(key) {
                    let (generation, _) = self.out.cut_from(self.out.written());
                    self.go_on(s, generation, next);
                }
            }
            None if s.done => {
                if let Some(n) = at.and_then(|a| s.queue.after(a)) {
                    let generation = self.out.generation();
                    self.go_on(s, generation, Some(n));
                }
            }
            _ => {}
        }
    }

    fn go_on(self: &Arc<Self>, s: &mut State, generation: u64, next: Option<usize>) {
        match next.map(|n| s.queue.entries[n].key) {
            Some(key) => self.feed(s, generation, key, 0),
            None => {
                (s.feeding, s.done) = (None, true);
                self.out.set_complete(true);
            }
        }
    }

    // ---- decoding -----------------------------------------------------------------------------

    fn entry(&self, key: u64) -> Option<Entry> {
        let s = self.lock();
        s.queue.index_of(key).map(|i| s.queue.entries[i].clone())
    }

    fn decode(self: Arc<Self>, generation: u64, mut key: u64, mut ms: u32) {
        let mut tone = Tone::new(self.out.rate());
        let mut failures = 0;
        while let Some(e) = self.entry(key) {
            if ms == 0 {
                ms = self.supply.starts_at(&e.track);
            }
            match self.song(generation, &mut tone, &e, ms) {
                Ok(End::Stale) => return,
                Ok(End::Finished) => {
                    failures = 0;
                    let mut s = self.lock();
                    if self.out.generation() != generation {
                        return;
                    }
                    if let Some(g) = s.segments.iter_mut().rev().find(|g| g.key == key) {
                        g.whole = true;
                    }
                }
                Ok(End::Stuck(at, why)) => {
                    let mut s = self.lock();
                    if self.out.generation() != generation {
                        return;
                    }
                    // It stands where the sound stopped, and Play tries again from there.
                    s.segments.clear();
                    if let Some(i) = s.queue.index_of(key) {
                        s.queue.current = i;
                    }
                    (s.status, s.rest, s.feeding, s.waiting) = (PlaybackStatus::Paused, at, None, false);
                    self.out.set_playing(false);
                    drop(s);
                    self.say(Event::Failed(cant_play(&e.track, &why)));
                    return self.changed();
                }
                Err(_) if self.out.generation() != generation => return,
                Err(why) => {
                    self.say(Event::Failed(cant_play(&e.track, &format!("{why:#}"))));
                    failures += 1;
                }
            }
            let mut s = self.lock();
            if self.out.generation() != generation {
                return;
            }
            let next = s.queue.index_of(key).and_then(|i| s.queue.after(i)).filter(|_| failures < FAILURES);
            match next {
                Some(n) => {
                    key = s.queue.entries[n].key;
                    s.feeding = Some(key);
                }
                None => break,
            }
            ms = 0;
        }
        if self.out.write(tone.finish(), generation, || {}) {
            let mut s = self.lock();
            if self.out.generation() == generation {
                (s.feeding, s.done) = (None, true);
                self.out.set_complete(true);
            }
        }
        self.bell.ring();
    }

    /// One song into the output, from `ms`. A source that breaks off is opened again where it got
    /// to, while what's buffered goes on.
    fn song(&self, generation: u64, tone: &mut Tone, e: &Entry, ms: u32) -> anyhow::Result<End> {
        let still = || self.out.generation() == generation;
        // Where decoding got to, and whether any of it was written.
        let (mut at, mut begun, mut place) = (At::Ms(ms), false, ms);
        let mut broken: Option<(Instant, u32)> = None;
        loop {
            let from = at;
            let why = match self.stretch(generation, tone, e, &mut at, &mut place, &mut begun) {
                Ok(true) => return Ok(End::Finished),
                Ok(false) => return Ok(End::Stale),
                Err(e) => e,
            };
            if !still() {
                return Ok(End::Stale);
            }
            let away = why.chain().any(|c| c.is::<Unreachable>() || c.downcast_ref::<std::io::Error>().is_some_and(unreachable));
            // A file that isn't there won't be in a second; a read that failed halfway may go.
            let again = begun && why.chain().any(|c| c.is::<std::io::Error>());
            if !away && !again {
                return Err(why);
            }
            // Some of it came: that's a new break, not the same one.
            let (since, tries) = broken.filter(|_| at == from).unwrap_or((Instant::now(), 0));
            broken = Some((since, tries + 1));
            if !away && tries >= 3 {
                return Err(why);
            }
            if away && self.out.pending() == 0 && since.elapsed() >= GIVE_UP {
                return Ok(End::Stuck(place, format!("{why:#}")));
            }
            let wait = Duration::from_secs(1 << tries.min(3));
            let until = Instant::now() + wait;
            while still() && (Instant::now() < until || !self.out.is_playing()) {
                let rest = self.out.is_playing().then(|| until.saturating_duration_since(Instant::now()));
                self.out.sleep_until(rest, || !still() || rest.is_none() && self.out.is_playing());
            }
        }
    }

    /// Opens the song at `at` and writes it, moving `at` and `place`, the same in ms, along. True at its end, false when a jump
    /// made this stale.
    fn stretch(&self, generation: u64, tone: &mut Tone, e: &Entry, at: &mut At, place: &mut u32, begun: &mut bool) -> anyhow::Result<bool> {
        let still = || self.out.generation() == generation;
        let opened = self.supply.open(&e.track, &still)?;
        let mut d = Decoder::open(opened.source, opened.ext.as_deref())?;
        if *at != At::Ms(0) {
            d.seek(*at)?;
        }
        let first = match *at {
            At::Ms(ms) => u64::from(ms) * u64::from(d.rate) / 1000,
            At::Frame(n) => n,
        };
        // The rate `tone` was told of; none before this song's first sound.
        let mut rate = 0;
        let mut frames = 0u64;
        while let Some((samples, channels, now)) = d.next()? {
            if now != rate {
                rate = now;
                let left = tone.song(rate, opened.gain);
                if !self.out.write(left, generation, || {}) {
                    return Ok(false);
                }
            }
            if !std::mem::replace(begun, true) {
                let mut s = self.lock();
                if !still() {
                    return Ok(false);
                }
                s.segments.push_back(Segment { frame: self.out.written() + tone.behind(), key: e.key, ms: *place, whole: false });
                drop(s);
                self.bell.ring();
            }
            if !self.out.write(tone.push(samples, channels), generation, || self.keep_place()) {
                return Ok(false);
            }
            frames += samples.len() as u64 / channels.max(1) as u64;
            // To the frame, so that taking it up again after a break isn't heard.
            *at = At::Frame(first + frames);
            *place = ((first + frames) * 1000 / u64::from(rate.max(1))) as u32;
        }
        Ok(true)
    }

    // ---- the clock ----------------------------------------------------------------------------

    /// Tells of what happened, and answers how long until something else can. `stuck`: the frame
    /// it was at last time and how long it then waited, for a device that isn't taking any.
    fn tick(self: &Arc<Self>, stuck: &mut (u64, Duration)) -> Option<Duration> {
        let mut events = vec![];
        let wait = self.look(&mut events, stuck);
        for e in events {
            self.say(e);
        }
        wait
    }

    fn look(&self, events: &mut Vec<Event>, stuck: &mut (u64, Duration)) -> Option<Duration> {
        let mut s = self.lock();
        if s.status != PlaybackStatus::Playing {
            return None;
        }
        let (rate, pending) = (u64::from(self.out.rate()), self.out.pending());
        if s.done && pending == 0 {
            // The queue ran out, and all of it was heard.
            if let Some(g) = s.segments.back().filter(|g| g.whole).copied() {
                events.extend(s.queue.index_of(g.key).map(|i| Event::Finished(s.queue.entries[i].track.clone())));
            }
            s.segments.clear();
            (s.status, s.rest, s.done, s.waiting) = (PlaybackStatus::Stopped, 0, false, false);
            self.out.set_playing(false);
            events.push(Event::Changed);
            return None;
        }
        let played = self.out.played();
        // Frames until something is due.
        let mut due = vec![];
        if let Some(g) = self.audible(&s) {
            let id = (g.key, g.frame);
            if s.told.replace(id) != Some(id) {
                // The same song from its start again, once it counted, is another play.
                let again = s.heard.key == Some(g.key) && !(g.ms <= 1 && s.heard.counted);
                s.heard = if again {
                    Heard { before: s.heard.before + s.heard.here, here: 0, ..s.heard }
                } else {
                    Heard { key: Some(g.key), began: now(), ..Heard::default() }
                };
                if let Some(i) = s.queue.index_of(g.key) {
                    s.queue.current = i;
                }
                while let Some(f) = s.segments.front().filter(|f| f.frame < g.frame).copied() {
                    s.segments.pop_front();
                    if f.whole {
                        events.extend(s.queue.index_of(f.key).map(|i| Event::Finished(s.queue.entries[i].track.clone())));
                    }
                }
                if let Some(e) = s.queue.current().filter(|_| !again) {
                    events.push(Event::Began(e.track.clone()));
                }
                events.push(Event::Changed);
            }
            let here = (played - g.frame) * 1000 / rate;
            s.heard.here = here;
            let track = s.queue.current().map(|e| e.track.clone());
            if let Some(track) = track {
                let (length, heard, began) = (u64::from(track.duration_ms), s.heard.before + here, s.heard.began);
                let mut mark = |at: u64, done: &mut bool| {
                    if *done {
                        return false;
                    }
                    if heard < at {
                        due.push((at - heard) * rate / 1000);
                        return false;
                    }
                    *done = true;
                    true
                };
                if mark(10_000.min(length / 2 + 1), &mut s.heard.counted) {
                    events.push(Event::Counted { track: track.clone(), began });
                }
                if length > 30_000 && mark((length / 2).min(240_000), &mut s.heard.scrobbled) {
                    events.push(Event::Heard { track: track.clone(), began });
                }
                let left = length.saturating_sub(u64::from(g.ms) + here);
                if !s.heard.prepared {
                    if left > PREPARE_MS {
                        due.push((left - PREPARE_MS) * rate / 1000);
                    } else {
                        s.heard.prepared = true;
                        if let Some(n) = s.queue.after(s.queue.current).filter(|_| !s.queue.repeat) {
                            let next = s.queue.entries[n].track.clone();
                            drop(s);
                            self.supply.prepare(next);
                            s = self.lock();
                        }
                    }
                }
            }
        }
        if let Some(next) = s.segments.iter().map(|g| g.frame).find(|f| *f > played) {
            due.push(next - played);
        }
        let ran_dry = pending == 0;
        if s.waiting && !ran_dry {
            s.waiting = false;
            events.push(Event::Changed);
        }
        if !ran_dry {
            due.push(pending);
        }
        let soon = due.into_iter().min().unwrap_or(0);
        let mut wait = Duration::from_millis(soon * 1000 / rate + 4);
        if ran_dry || stuck.0 == played {
            // Nothing moves: the song is on its way, or the device is.
            let waited = if stuck.0 == played { stuck.1 } else { Duration::ZERO };
            if ran_dry && !s.waiting && waited >= PATIENCE {
                s.waiting = true;
                events.push(Event::Changed);
            }
            wait = match ran_dry {
                true if !s.waiting => PATIENCE,
                true => Duration::from_secs(1),
                false => wait.max(waited.clamp(Duration::from_millis(32), Duration::from_secs(1))),
            };
            stuck.1 = waited + wait;
        } else {
            stuck.1 = Duration::ZERO;
        }
        stuck.0 = played;
        Some(wait)
    }
}

/// Said to people: which song, then why.
fn cant_play(t: &Track, why: &str) -> String {
    let name = format!("“{}”", t.title);
    if why.contains(&name) { format!("Couldn’t play: {why}") } else { format!("Couldn’t play {name}: {why}") }
}

/// Whether an error is of the way to a file rather than of the file.
fn unreachable(e: &std::io::Error) -> bool {
    use std::io::ErrorKind as K;
    matches!(e.kind(), K::TimedOut | K::ConnectionReset | K::ConnectionAborted | K::NotConnected | K::BrokenPipe | K::HostUnreachable | K::NetworkUnreachable | K::NetworkDown)
        || e.get_ref().is_some_and(|i| i.is::<Unreachable>())
}
