//! Decoding, whatever the file: FLAC, ALAC, AAC, MP3, Vorbis, Opus, WAV and AIFF.

use std::sync::OnceLock;

use symphonia::core::codecs::audio::{AudioDecoder, AudioDecoderOptions};
use symphonia::core::codecs::registry::CodecRegistry;
use symphonia::core::errors::Error as Failure;
use symphonia::core::formats::probe::Hint;
use symphonia::core::formats::{FormatOptions, FormatReader, SeekMode, SeekTo, TrackType};
use symphonia::core::io::{MediaSource, MediaSourceStream};
use symphonia::core::meta::MetadataOptions;
use symphonia::core::units::Timestamp;

use crate::mp4::{self, Edges};

/// Symphonia's codecs, and libopus for Opus.
fn codecs() -> &'static CodecRegistry {
    static ALL: OnceLock<CodecRegistry> = OnceLock::new();
    ALL.get_or_init(|| {
        let mut r = CodecRegistry::new();
        symphonia::default::register_enabled_codecs(&mut r);
        r.register_audio_decoder::<symphonia_adapter_libopus::OpusDecoder>();
        r
    })
}

pub struct Decoder {
    format: Box<dyn FormatReader>,
    decoder: Box<dyn AudioDecoder>,
    track: u32,
    pub rate: u32,
    /// Seconds a tick of the file's own time takes.
    tick: f64,
    edges: Edges,
    /// The first frame wanted, counted as the file does, with its silence before the song.
    from: u64,
    samples: Vec<f32>,
}

/// Interleaved samples, how many channels they are of, and their rate.
pub type Samples<'a> = (&'a [f32], usize, u32);

/// A place in a song.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum At {
    Ms(u32),
    /// As many frames of the file's.
    Frame(u64),
}

impl Decoder {
    /// `ext` is the file's extension, a hint at its format.
    pub fn open(mut source: Box<dyn MediaSource>, ext: Option<&str>) -> anyhow::Result<Decoder> {
        let edges = match ext {
            Some("m4a" | "mp4" | "aac" | "alac") => mp4::edges(&mut *source).unwrap_or_default(),
            _ => Edges::default(),
        };
        let stream = MediaSourceStream::new(source, Default::default());
        let mut hint = Hint::new();
        if let Some(ext) = ext {
            hint.with_extension(ext);
        }
        let format = symphonia::default::get_probe().probe(&hint, stream, FormatOptions::default(), MetadataOptions::default()).map_err(plain)?;
        let track = format.default_track(TrackType::Audio).ok_or_else(|| anyhow::anyhow!("no audio in the file"))?;
        let params = track.codec_params.as_ref().and_then(|p| p.audio()).ok_or_else(|| anyhow::anyhow!("no audio in the file"))?;
        let rate = params.sample_rate.unwrap_or(48_000);
        let decoder = codecs().make_audio_decoder(params, &AudioDecoderOptions::default()).map_err(plain)?;
        let tick = track.time_base.map_or(1.0 / f64::from(rate), |t| f64::from(t.numer.get()) / f64::from(t.denom.get()));
        Ok(Decoder { track: track.id, rate, tick, from: edges.lead, edges, decoder, format, samples: vec![] })
    }

    /// To this place, on the frame. A seek that fails is an error: playing from the start would
    /// contradict where the app says it is.
    pub fn seek(&mut self, at: At) -> anyhow::Result<()> {
        let frame = match at {
            At::Ms(ms) => u64::from(ms) * u64::from(self.rate) / 1000,
            At::Frame(n) => n,
        };
        self.from = frame + self.edges.lead;
        let ts = Timestamp::new((self.from as f64 / (self.tick * f64::from(self.rate))) as i64);
        self.format.seek(SeekMode::Accurate, SeekTo::Timestamp { ts, track_id: self.track }).map_err(plain)?;
        self.decoder.reset();
        Ok(())
    }

    /// The next samples; `None` at the end. Damage inside a song is skipped; a source that breaks
    /// is an error, not the end.
    pub fn next(&mut self) -> anyhow::Result<Option<Samples<'_>>> {
        loop {
            let packet = match self.format.next_packet() {
                Ok(Some(p)) => p,
                Ok(None) => return Ok(None),
                Err(Failure::IoError(e)) if e.kind() == std::io::ErrorKind::UnexpectedEof => return Ok(None),
                Err(Failure::ResetRequired) => {
                    self.decoder.reset();
                    continue;
                }
                Err(e) => return Err(plain(e)),
            };
            if packet.track_id != self.track {
                continue;
            }
            let starts = packet.pts.get();
            let decoded = match self.decoder.decode(&packet) {
                Ok(d) => d,
                Err(Failure::DecodeError(_)) => continue,
                Err(e) => return Err(plain(e)),
            };
            let channels = decoded.spec().channels().count().max(1);
            self.samples.resize(decoded.samples_interleaved(), 0.0);
            decoded.copy_to_slice_interleaved(&mut self.samples);
            // The rate a stream turns out to have, where its header said another.
            self.rate = decoded.spec().rate();
            // Of these frames, those of the song and after the place asked for.
            let starts = (starts as f64 * self.tick * f64::from(self.rate)).round().max(0.0) as u64;
            let frames = (self.samples.len() / channels) as u64;
            let early = self.from.saturating_sub(starts).min(frames);
            let end = self.edges.count.map_or(u64::MAX, |n| n + self.edges.lead);
            let late = (starts + frames).saturating_sub(end).min(frames - early);
            if early + late == frames {
                if starts >= end {
                    return Ok(None);
                }
                continue;
            }
            return Ok(Some((&self.samples[early as usize * channels..(frames - late) as usize * channels], channels, self.rate)));
        }
    }
}

/// The source's own error, when it's the source that failed.
fn plain(e: Failure) -> anyhow::Error {
    match e {
        Failure::IoError(e) => anyhow::Error::new(e),
        e => anyhow::anyhow!("{e}"),
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    const FORMATS: [(&str, &str); 8] =
        [("flac", "flac"), ("alac", "m4a"), ("wav", "wav"), ("aiff", "aiff"), ("mp3", "mp3"), ("aac", "m4a"), ("ogg", "ogg"), ("opus", "opus")];

    pub fn fixture(name: &str) -> std::path::PathBuf {
        std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../tests/library/Gapless").join(name)
    }

    pub fn open(name: &str) -> Decoder {
        let ext = name.rsplit('.').next();
        Decoder::open(Box::new(std::fs::File::open(fixture(name)).unwrap()), ext).unwrap()
    }

    /// The recording the fixtures were cut from: the left channel's frame `i`.
    pub fn wave(i: usize, rate: u32) -> f32 {
        let t = i as f64 / f64::from(rate) * std::f64::consts::TAU;
        (0.3 * (443.0 * t).sin() + 0.2 * (997.0 * t + 0.5).sin()) as f32
    }

    fn left(d: &mut Decoder) -> Vec<f32> {
        let mut out = vec![];
        while let Some((s, channels, _)) = d.next().unwrap() {
            assert_eq!(channels, 2);
            out.extend(s.iter().step_by(2));
        }
        out
    }

    #[test]
    fn three_songs_of_one_recording_are_the_recording_again_in_every_format() {
        for (name, ext) in FORMATS {
            let mut all = vec![];
            let mut cuts = vec![];
            for n in 1..=3 {
                let mut d = open(&format!("{name}{n}.{ext}"));
                assert_eq!(d.rate, if name == "opus" { 48_000 } else { 44_100 });
                all.extend(left(&mut d));
                cuts.push(all.len());
            }
            let rate = if name == "opus" { 48_000 } else { 44_100 };
            println!("{name}: {cuts:?}");
            assert_eq!(cuts, [32_003, 60_001, 2 * rate as usize], "{name}: as long as they were");
            // Lossless to the bit it was cut to; lossy within what such a codec does anywhere.
            let most = if ["flac", "alac", "wav", "aiff"].contains(&name) { 1.0 / 32_000.0 } else { 0.06 };
            let off = |i: usize| (all[i] - wave(i, rate)).abs();
            for cut in &cuts[..2] {
                let worst = (cut - 256..cut + 256).map(off).fold(0.0, f32::max);
                println!("{name}: {worst} at the cut");
                assert!(worst <= most, "{name}: {worst} at a cut");
            }
        }
    }

    #[test]
    fn a_seek_lands_on_the_frame() {
        for (name, ext) in FORMATS {
            let rate = if name == "opus" { 48_000 } else { 44_100 };
            for ms in [1, 250, 333, 501] {
                let mut d = open(&format!("{name}1.{ext}"));
                d.seek(At::Ms(ms)).unwrap();
                let got = left(&mut d);
                let from = ms as usize * rate as usize / 1000;
                assert_eq!(got.len(), 32_003 - from, "{name} at {ms} ms");
                // A lossy codec needs a moment to be itself again.
                let worst = (2048..4096).map(|i| (got[i] - wave(from + i, rate)).abs()).fold(0.0, f32::max);
                assert!(worst < 0.05, "{name} at {ms} ms: {worst}");
            }
        }
    }
}
