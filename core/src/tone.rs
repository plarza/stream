//! From what a decoder gives to what the device takes: stereo, at its rate, at the song's gain.

use rubato::{FftFixedInOut, Resampler as _};

/// How loud a song is to be.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Gain {
    pub factor: f32,
    /// Spotify lets a quiet song grow past full scale and holds its peaks down.
    pub limited: bool,
}

impl Gain {
    pub const NONE: Gain = Gain { factor: 1.0, limited: false };

    /// ReplayGain: in decibels, and never above what the song's peak leaves room for.
    pub fn replay(db: Option<f32>, peak: Option<f32>) -> Gain {
        let Some(db) = db.filter(|d| d.is_finite()) else { return Gain::NONE };
        let room = peak.filter(|p| *p > 0.0).map_or(f32::MAX, |p| 1.0 / p);
        Gain { factor: 10f32.powf(db / 20.0).min(room), limited: false }
    }

    /// Spotify's own: the same decibels, with a limiter where the peaks would come near full scale.
    pub fn spotify(db: f32, peak: f32) -> Gain {
        if !db.is_finite() {
            return Gain::NONE;
        }
        let factor = 10f32.powf(db / 20.0);
        // Under this the limiter does nothing at all.
        Gain { factor, limited: factor * peak > 10f32.powf((THRESHOLD - KNEE / 2.0) / 20.0) }
    }
}

const THRESHOLD: f32 = -2.0;
const KNEE: f32 = 5.0;

/// A feed-forward limiter in decibels, after Giannoulis, Massberg and Reiss (JAES 60, 2012), as
/// Spotify's players have it: 5 ms to act, 100 ms to let go, both channels alike.
#[derive(Clone)]
struct Limiter {
    attack: f32,
    release: f32,
    held: [f32; 2],
    peak: [f32; 2],
}

impl Limiter {
    fn new(rate: u32) -> Limiter {
        let per = |ms: f32| (-1.0 / (ms / 1000.0 * rate as f32)).exp();
        Limiter { attack: per(5.0), release: per(100.0), held: [0.0; 2], peak: [0.0; 2] }
    }

    fn run(&mut self, stereo: &mut [f32]) {
        for frame in stereo.as_chunks_mut::<2>().0 {
            for (c, s) in frame.iter_mut().enumerate() {
                let over = 20.0 * s.abs().max(f32::MIN_POSITIVE).log10() - THRESHOLD;
                let down = if 2.0 * over < -KNEE {
                    0.0
                } else if (2.0 * over).abs() <= KNEE {
                    (2.0 * over + KNEE).powi(2) / (8.0 * KNEE)
                } else {
                    over
                };
                self.held[c] = down.max(self.release * self.held[c] + (1.0 - self.release) * down);
                self.peak[c] = self.attack * self.peak[c] + (1.0 - self.attack) * self.held[c];
                *s *= 10f32.powf(-self.peak[0].max(self.peak[1]) / 20.0);
            }
        }
    }
}

/// Turns one song after another into frames for the device. A run of songs at one rate goes
/// through one resampler, so an album without gaps has none, whatever the device's rate.
pub struct Tone {
    to: u32,
    from: u32,
    resampler: Option<Stereo>,
    gain: Gain,
    limiter: Option<Limiter>,
    scratch: Vec<f32>,
    out: Vec<f32>,
}

impl Tone {
    pub fn new(to: u32) -> Tone {
        Tone { to, from: 0, resampler: None, gain: Gain::NONE, limiter: None, scratch: vec![], out: vec![] }
    }

    /// The next song. Answers what's left of the last one, when it can't run on into this.
    pub fn song(&mut self, rate: u32, gain: Gain) -> &[f32] {
        self.out.clear();
        if rate != self.from {
            if let Some(mut old) = self.resampler.take() {
                old.finish(&mut self.out);
            }
            self.from = rate;
            self.resampler = (rate != self.to).then(|| Stereo::new(rate, self.to));
        }
        self.limiter = gain.limited.then(|| Limiter::new(rate));
        self.gain = gain;
        &self.out
    }

    /// Frames still inside: what's put in now is heard this many frames after what has come out.
    pub fn behind(&self) -> u64 {
        self.resampler.as_ref().map_or(0, Stereo::behind)
    }

    /// Interleaved samples as decoded, to frames for the device.
    pub fn push(&mut self, samples: &[f32], channels: usize) -> &[f32] {
        self.scratch.clear();
        let g = self.gain.factor;
        match channels {
            0 => {}
            1 => self.scratch.extend(samples.iter().flat_map(|s| [s * g; 2])),
            2 => self.scratch.extend(samples.iter().map(|s| s * g)),
            n => self.scratch.extend(samples.chunks_exact(n).flat_map(|f| fold(f).map(|s| s * g))),
        }
        if let Some(l) = &mut self.limiter {
            l.run(&mut self.scratch);
        }
        match &mut self.resampler {
            None => &self.scratch,
            Some(r) => {
                self.out.clear();
                r.push(&self.scratch, &mut self.out);
                &self.out
            }
        }
    }

    /// The end of the last song.
    pub fn finish(&mut self) -> &[f32] {
        self.out.clear();
        if let Some(mut r) = self.resampler.take() {
            r.finish(&mut self.out);
        }
        self.from = 0;
        &self.out
    }
}

/// Surround to stereo by ITU-R BS.775, in the order FLAC, WAV and ALAC keep channels (front left
/// and right, centre, bass, then the back), turned down so it can't overflow. Bass is left out.
fn fold(f: &[f32]) -> [f32; 2] {
    const HALF: f32 = std::f32::consts::FRAC_1_SQRT_2;
    let (centre, back) = match f.len() {
        3 => (f[2], [0.0; 2]),
        4 => (0.0, [f[2], f[3]]),
        5 => (f[2], [f[3], f[4]]),
        n => (f[2], [f[4], f[5.min(n - 1)]]),
    };
    let all = 1.0 / (1.0 + 2.0 * HALF);
    [(f[0] + HALF * (centre + back[0])) * all, (f[1] + HALF * (centre + back[1])) * all]
}

/// Frames in, frames out: a fixed FFT resampler and what it still holds.
struct Stereo {
    inner: FftFixedInOut<f32>,
    /// Planar input not yet a whole block, and one block of output.
    waiting: [Vec<f32>; 2],
    block: Vec<Vec<f32>>,
    /// Output frames still to drop: the resampler's own delay.
    delay: usize,
    ratio: f64,
    taken: u64,
    given: u64,
}

impl Stereo {
    fn new(from: u32, to: u32) -> Stereo {
        let inner = FftFixedInOut::<f32>::new(from as usize, to as usize, 1024, 2).expect("rates above zero");
        Stereo {
            waiting: [vec![], vec![]],
            block: inner.output_buffer_allocate(true),
            delay: inner.output_delay(),
            ratio: f64::from(to) / f64::from(from),
            taken: 0,
            given: 0,
            inner,
        }
    }

    fn behind(&self) -> u64 {
        ((self.taken as f64 * self.ratio).round() as u64).saturating_sub(self.given)
    }

    fn push(&mut self, stereo: &[f32], out: &mut Vec<f32>) {
        for f in stereo.as_chunks::<2>().0 {
            self.waiting[0].push(f[0]);
            self.waiting[1].push(f[1]);
        }
        self.taken += stereo.len() as u64 / 2;
        let need = self.inner.input_frames_next();
        let mut at = 0;
        while self.waiting[0].len() - at >= need {
            let input = [&self.waiting[0][at..at + need], &self.waiting[1][at..at + need]];
            if let Ok((_, n)) = self.inner.process_into_buffer(&input, &mut self.block, None) {
                self.give(n, out);
            }
            at += need;
        }
        for w in &mut self.waiting {
            w.drain(..at);
        }
    }

    fn give(&mut self, n: usize, out: &mut Vec<f32>) {
        let skip = self.delay.min(n);
        self.delay -= skip;
        out.extend(self.block[0][skip..n].iter().zip(&self.block[1][skip..n]).flat_map(|(l, r)| [*l, *r]));
        self.given += (n - skip) as u64;
    }

    /// Pushes silence through until every frame that went in has come out.
    fn finish(&mut self, out: &mut Vec<f32>) {
        let end = (self.taken as f64 * self.ratio).round() as u64;
        let need = self.inner.input_frames_next();
        while self.given < end {
            let before = self.given;
            let taken = self.taken;
            let rest = need - self.waiting[0].len().min(need);
            self.push(&vec![0.0; rest.max(1) * 2], out);
            self.taken = taken;
            if self.given == before && self.delay == 0 {
                break;
            }
        }
        let extra = self.given.saturating_sub(end) as usize;
        out.truncate(out.len().saturating_sub(extra * 2));
        self.given = self.given.min(end);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn wave(from: usize, n: usize, hz: f64, rate: f64) -> Vec<f32> {
        (from..from + n).flat_map(|i| [(i as f64 * hz * std::f64::consts::TAU / rate).sin() as f32 * 0.5; 2]).collect()
    }

    /// How far `got` is from the tone it should be, in decibels under it.
    fn clean(got: &[f32], from: f64, hz: f64, rate: f64) -> f64 {
        let want: Vec<f32> = (0..got.len() / 2).flat_map(|i| [((i as f64 + from) * hz * std::f64::consts::TAU / rate).sin() as f32 * 0.5; 2]).collect();
        let (mut noise, mut signal) = (0f64, 0f64);
        for (g, w) in got.iter().zip(&want) {
            noise += f64::from(g - w).powi(2);
            signal += f64::from(*w).powi(2);
        }
        10.0 * (signal / noise.max(1e-30)).log10()
    }

    #[test]
    fn at_the_devices_rate_nothing_is_touched() {
        let song = wave(0, 5000, 440.0, 48_000.0);
        let mut t = Tone::new(48_000);
        t.song(48_000, Gain::NONE);
        assert_eq!(t.push(&song, 2), song);
        assert!(t.finish().is_empty());
    }

    #[test]
    fn two_songs_of_one_recording_join_without_a_seam_at_another_rate() {
        let all = wave(0, 88_200, 997.0, 44_100.0);
        let mut t = Tone::new(48_000);
        let mut out = vec![];
        for (i, song) in [&all[..70_002], &all[70_002..]].into_iter().enumerate() {
            out.extend_from_slice(t.song(44_100, Gain::NONE));
            if i == 1 {
                let starts = out.len() as u64 / 2 + t.behind();
                assert_eq!(starts, (35_001f64 * 48.0 / 44.1).round() as u64);
            }
            for part in song.chunks(1152 * 2) {
                out.extend_from_slice(t.push(part, 2));
            }
        }
        out.extend_from_slice(t.finish());
        assert_eq!(out.len() / 2, 96_000, "as long as it was");
        // Cut or not, it's the same to the bit.
        let mut t = Tone::new(48_000);
        t.song(44_100, Gain::NONE);
        let mut whole = t.push(&all, 2).to_vec();
        whole.extend_from_slice(t.finish());
        assert!(whole == out);
        // And the tone it should be: the filter puts it a part of a frame off, always the same.
        let off = |d: f64| clean(&out[4096..out.len() - 4096], 2048.0 + d, 997.0, 48_000.0);
        let (mut at, mut step) = (0.0, 0.5);
        while step > 1e-7 {
            at = [at - step, at, at + step].into_iter().max_by(|a, b| off(*a).total_cmp(&off(*b))).unwrap();
            step /= 2.0;
        }
        let best = off(at);
        assert!(best > 90.0, "{best} dB");
    }

    #[test]
    fn a_change_of_rate_ends_the_old_song_whole() {
        let mut t = Tone::new(48_000);
        t.song(44_100, Gain::NONE);
        let mut n = t.push(&wave(0, 44_100, 300.0, 44_100.0), 2).len();
        n += t.song(96_000, Gain::NONE).len();
        assert_eq!(n / 2, 48_000);
        n = t.push(&wave(0, 9_600, 300.0, 96_000.0), 2).len();
        n += t.finish().len();
        assert_eq!(n / 2, 4_800);
    }

    #[test]
    fn gain_never_clips_and_spotifys_limiter_only_works_when_it_must() {
        assert_eq!(Gain::replay(None, Some(1.0)), Gain::NONE);
        assert!((Gain::replay(Some(-6.0), None).factor - 0.501).abs() < 1e-3);
        assert_eq!(Gain::replay(Some(12.0), Some(0.8)).factor, 1.25);
        assert!(!Gain::spotify(-8.0, 1.0).limited);
        let loud = Gain::spotify(6.0, 0.9);
        assert!(loud.limited);
        let mut t = Tone::new(44_100);
        t.song(44_100, loud);
        let out = t.push(&[0.9; 88_200], 2);
        assert!(out[8820..].iter().all(|s| s.abs() <= 0.81), "held under -2 dB");
    }

    #[test]
    fn mono_and_surround_become_stereo() {
        let mut t = Tone::new(48_000);
        t.song(48_000, Gain::NONE);
        assert_eq!(t.push(&[0.5, -0.5], 1), [0.5, 0.5, -0.5, -0.5]);
        let full = t.push(&[1.0; 6], 6).to_vec();
        assert!((full[0] - 1.0).abs() < 1e-6 && full[0] == full[1]);
        let centre = t.push(&[0.0, 0.0, 1.0, 0.0, 0.0, 0.0], 6).to_vec();
        assert!(centre[0] > 0.28 && centre[0] == centre[1], "a voice in the centre isn't lost");
    }
}
