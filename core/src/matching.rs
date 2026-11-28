//! Is this the same song? For keeping your playlists the same on every service and showing each
//! song once in search: the same ISRC settles it; otherwise the title, the artist and the length
//! have to agree, and so does the version (a remix, a live take or an edit is another song).

use std::collections::HashSet;

/// What's known about a song, from any service.
#[derive(Debug, Clone, Default)]
pub struct Tags {
    pub title: String,
    pub artist: String,
    pub duration_ms: u32,
    pub isrc: Option<String>,
}

impl Tags {
    pub fn of(t: &crate::types::Track, isrc: Option<String>) -> Self {
        Self { title: t.title.clone(), artist: t.artist.clone(), duration_ms: t.duration_ms, isrc }
    }
}

/// At least this, and it's the same song.
pub const SAME: f32 = 0.75;

/// Words that make a different recording of the same song.
const VERSIONS: &[&str] = &[
    "remix", "rmx", "live", "acoustic", "instrumental", "edit", "extended", "slowed", "sped", "nightcore", "cover", "karaoke",
    "demo", "flip", "bootleg", "mashup", "vip", "dub", "reprise", "unplugged", "orchestral", "reverb", "loop", "looped",
];

/// Words that say nothing about which recording it is.
const NOISE: &[&str] = &["the", "a", "an", "and", "original", "mix", "version", "radio", "remastered", "remaster", "explicit", "clean", "mono", "stereo", "official", "audio", "video"];

/// A song's tags read once, to compare with many others.
pub struct Prepared {
    isrc: Option<String>,
    duration_ms: u32,
    /// As tagged, and for an upload titled "Artist - Title", as that.
    readings: Vec<Reading>,
}

struct Reading {
    title: HashSet<String>,
    versions: Vec<&'static str>,
    artists: HashSet<String>,
    /// The first credited artist: features are credited every which way.
    first: HashSet<String>,
    /// Every word that could name an artist: the artists' and the title's.
    named: HashSet<String>,
}

impl Prepared {
    pub fn new(t: &Tags) -> Self {
        let mut readings = vec![Reading::new(&t.title, &t.artist)];
        // Uploads are often titled "Artist - Title" under someone else's name.
        if let Some((artist, title)) = t.title.split_once(" - ") {
            readings.push(Reading::new(title, &format!("{} {artist}", t.artist)));
        }
        Self { isrc: t.isrc.clone(), duration_ms: t.duration_ms, readings }
    }

    /// How sure, from 0 to 1, that the two are one song. The same either way round.
    pub fn score(&self, other: &Prepared) -> f32 {
        if let (Some(x), Some(y)) = (&self.isrc, &other.isrc)
            && x.eq_ignore_ascii_case(y)
        {
            return 1.0;
        }
        let best = self.readings.iter().flat_map(|a| other.readings.iter().map(move |b| pair(a, b))).fold(0.0, f32::max);
        best * length(self.duration_ms, other.duration_ms)
    }
}

impl Reading {
    fn new(title: &str, artist: &str) -> Self {
        let (title, versions) = words(title);
        let artists = words(artist).0;
        let first = words(artist.split([',', '&', ';']).next().unwrap_or("")).0;
        let named = artists.union(&title).cloned().collect();
        Self { title, versions, artists, first, named }
    }
}

fn pair(a: &Reading, b: &Reading) -> f32 {
    if a.title.is_empty() || b.title.is_empty() {
        return 0.0;
    }
    let title = overlap(&a.title, &b.title);
    let artist = credit(a, b).max(credit(b, a));
    let version = if a.versions == b.versions { 1.0 } else { 0.5 };
    (0.55 * title + 0.45 * artist) * version
}

/// How far `b` credits `a`'s artists: its first is enough.
fn credit(a: &Reading, b: &Reading) -> f32 {
    if !a.first.is_empty() && a.first.is_subset(&b.named) { 1.0 } else { overlap(&a.artists, &b.named) }
}

/// Shared words over the smaller set, so extra words on one side cost less than missing ones.
fn overlap(a: &HashSet<String>, b: &HashSet<String>) -> f32 {
    if a.is_empty() || b.is_empty() {
        return 0.0;
    }
    let shared = a.intersection(b).count() as f32;
    let small = a.len().min(b.len()) as f32;
    let large = a.len().max(b.len()) as f32;
    0.8 * shared / small + 0.2 * shared / large
}

fn length(a: u32, b: u32) -> f32 {
    if a == 0 || b == 0 {
        return 0.9;
    }
    match a.abs_diff(b) {
        0..=2_000 => 1.0,
        2_001..=5_000 => 0.95,
        5_001..=15_000 => 0.8,
        _ => 0.4,
    }
}

/// A title's words (without features, remaster notes and punctuation) and its version words.
fn words(s: &str) -> (HashSet<String>, Vec<&'static str>) {
    let lower = s.to_lowercase().replace('&', " and ").replace('’', "'");
    words_of(&without_features(&lower))
}

/// "(feat. X)", "ft. X", "with X" credit other artists; they don't make another recording.
fn without_features(s: &str) -> String {
    let mut out = String::new();
    let mut rest = s;
    while let Some(i) = rest.find(['(', '[']) {
        let Some(len) = rest[i..].find([')', ']']) else { break };
        let inner = rest[i + 1..i + len].trim_start();
        out.push_str(&rest[..i]);
        if !(inner.starts_with("feat") || inner.starts_with("ft.") || inner.starts_with("ft ") || inner.starts_with("with ")) {
            out.push(' ');
            out.push_str(inner);
            out.push(' ');
        }
        rest = &rest[i + len + 1..];
    }
    out.push_str(rest);
    for marker in [" feat. ", " feat ", " ft. ", " featuring "] {
        if let Some(i) = out.find(marker) {
            out.truncate(i);
        }
    }
    out
}

fn words_of(s: &str) -> (HashSet<String>, Vec<&'static str>) {
    let tokens: Vec<String> = s.split(|c: char| !c.is_alphanumeric()).filter(|w| !w.is_empty()).map(fold).collect();
    // A long version word starts a word too: "slowedNreverb", "remixed".
    let is = |t: &str, v: &str| t == v || (v.len() >= 5 && t.starts_with(v));
    let mut versions: Vec<&'static str> = VERSIONS.iter().copied().filter(|v| tokens.iter().any(|t| is(t, v))).collect();
    versions.sort_unstable();
    // A year on its own is a remaster's, not the song's.
    let kept = tokens.into_iter().filter(|t| !NOISE.contains(&t.as_str()) && !(t.len() == 4 && t.chars().all(|c| c.is_ascii_digit()))).collect();
    (kept, versions)
}

/// Without accents: "beyoncé" is "beyonce".
pub(crate) fn fold(w: &str) -> String {
    w.chars()
        .map(|c| match c {
            'à' | 'á' | 'â' | 'ã' | 'ä' | 'å' => 'a',
            'è' | 'é' | 'ê' | 'ë' => 'e',
            'ì' | 'í' | 'î' | 'ï' => 'i',
            'ò' | 'ó' | 'ô' | 'õ' | 'ö' | 'ø' => 'o',
            'ù' | 'ú' | 'û' | 'ü' => 'u',
            'ñ' => 'n',
            'ç' => 'c',
            'ý' | 'ÿ' => 'y',
            c => c,
        })
        .collect()
}

/// The best of `candidates` for `want`, if any is the same song.
pub fn best<'a, T>(want: &Tags, candidates: &'a [(Tags, T)]) -> Option<&'a T> {
    let want = Prepared::new(want);
    candidates
        .iter()
        .map(|(tags, v)| (want.score(&Prepared::new(tags)), v))
        .filter(|(s, _)| *s >= SAME)
        .max_by(|a, b| a.0.total_cmp(&b.0))
        .map(|(_, v)| v)
}

/// How good a copy sounds, from its quality label ("FLAC 24/96", "OGG 320", "MP3 128"): any
/// lossless copy beats every lossy one, more bits and a higher rate beating fewer; among lossy
/// ones the bitrate, with Ogg, AAC and Opus worth a quarter more than MP3 at the same rate.
pub fn quality(label: &str) -> u32 {
    let mut parts = label.split_whitespace();
    let codec = parts.next().unwrap_or("").to_ascii_uppercase();
    let detail = parts.next().unwrap_or("");
    match codec.as_str() {
        "FLAC" | "ALAC" | "WAV" | "AIFF" => {
            let (bits, khz) = detail.split_once('/').unwrap_or(("16", "44.1"));
            let bits: u32 = bits.parse().unwrap_or(16);
            let khz: f32 = khz.parse().unwrap_or(44.1);
            10_000 + bits * 100 + khz as u32
        }
        _ => {
            let kbps: u32 = detail.parse().unwrap_or(128);
            match codec.as_str() {
                "MP3" => kbps * 4,
                _ => kbps * 5,
            }
        }
    }
}

/// Which copy of the same song to play, best first: your files (here or on the Stream node) and
/// Spotify, the best sounding first, then SoundCloud, whose songs download whole before they play.
pub fn rank(t: &crate::types::Track) -> (bool, std::cmp::Reverse<u32>) {
    (t.source == crate::types::Source::SoundCloud, std::cmp::Reverse(quality(&t.quality)))
}
