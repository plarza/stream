//! Answers of the Rust core for the C one's tests.
#![allow(dead_code, unused_imports)]

uniffi::setup_scaffolding!("stream_oracle");

#[path = "../../../../core/src/account.rs"]
mod account;
#[path = "../../../../core/src/accounts.rs"]
mod accounts;
#[path = "../../../../core/src/api.rs"]
mod api;
#[path = "../../../../core/src/core.rs"]
mod core;
#[path = "../../../../core/src/decode.rs"]
mod decode;
#[path = "../../../../core/src/downloads.rs"]
mod downloads;
#[path = "../../../../core/src/files.rs"]
mod files;
#[path = "../../../../core/src/import.rs"]
mod import;
#[path = "../../../../core/src/lastfm.rs"]
mod lastfm;
#[path = "../../../../core/src/library.rs"]
mod library;
#[path = "../../../../core/src/lists.rs"]
mod lists;
#[path = "../../../../core/src/lyrics.rs"]
mod lyrics;
#[path = "../../../../core/src/matching.rs"]
mod matching;
#[path = "../../../../core/src/mp4.rs"]
mod mp4;
#[path = "../../../../core/src/old_node.rs"]
mod old_node;
#[path = "../../../../core/src/output.rs"]
mod output;
#[path = "../../../../core/src/pages.rs"]
mod pages;
#[path = "../../../../core/src/placed.rs"]
mod placed;
#[path = "../../../../core/src/player.rs"]
mod player;
#[path = "../../../../core/src/playlists.rs"]
mod playlists;
#[path = "../../../../core/src/queue.rs"]
mod queue;
#[path = "../../../../core/src/scan.rs"]
mod scan;
#[path = "../../../../core/src/search.rs"]
mod search;
#[path = "../../../../core/src/shared.rs"]
mod shared;
#[path = "../../../../core/src/soundcloud.rs"]
mod soundcloud;
#[path = "../../../../core/src/spotify/mod.rs"]
mod spotify;
#[path = "../../../../core/src/tone.rs"]
mod tone;
#[path = "../../../../core/src/types.rs"]
mod types;

mod rows;

use serde_json::{Value, json};
use types::*;

/// The same numbers every time.
struct Dice(u64);

impl Dice {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e3779b97f4a7c15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^ (z >> 31)
    }
    fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
    fn of<'a>(&mut self, all: &[&'a str]) -> &'a str {
        all[self.below(all.len())]
    }
}

const WORDS: &[&str] = &[
    "Neon", "Coast", "Tunnel", "Beyoncé", "BEYONCÉ", "Straße", "ŒUVRE", "K.ONE", "don't", "don’t", "Ada", "Field", "The", "a", "Live", "Remix", "remixed", "slowedNreverb",
    "Édith", "ÀÉÎÕÜÑÇÝ", "ﬁn", "ΣΑΣ", "ΟΔΟΣ", "東京", "сердце", "İstanbul", "2011", "20111", "Mix", "Radio", "Edit", "Loop", "looped", "x", "&", "and", "11", "Ａｄａ", "e\u{301}",
    "Night", "Drive", "🎵", "Kanye", "West", "kanye", "Wset", "Nihgt", "ß", "ǅ", "R&B", "AC/DC", "Jay\u{2010}Z", "vip", "Remastered", "tunnels", "coastal",
];
const BETWEEN: &[&str] = &[" ", " ", " ", " ", " ", "  ", " - ", ", ", " & ", " (feat. ", ") ", " [", "] ", " feat. ", " ft. ", " ft ", " with ", "; ", "/", " / ", " x ", "\u{a0}", " and ", "(", ")", " (with ", ".", "'"];

fn text(d: &mut Dice, most: usize) -> String {
    let mut s = String::new();
    for i in 0..d.below(most + 1) {
        if i > 0 {
            s += d.of(BETWEEN);
        }
        s += d.of(WORDS);
    }
    s
}

fn names(d: &mut Dice) -> Value {
    let one = |d: &mut Dice| {
        let (s, owner) = (text(d, 6), text(d, 2));
        json!([s, owner, library::sorting(&s), scan::artist_key(&s), scan::primary_artist(&s), scan::credited_artist(&s, Some(&owner)), library::local_album(&owner, &s), library::local_artist(&s)])
    };
    let long = "Neon Coast 東京 ".repeat(400);
    let hashes: Vec<Value> = [0, 1, 63, 64, 65, 1023, 1024, 1025, 2048, 2049, 3072, 4097, 7000].iter().map(|n| json!([n, blake3::hash(&long.as_bytes()[..*n]).to_hex().to_string()])).collect();
    json!({ "names": (0..768).map(|_| one(d)).collect::<Vec<_>>(), "long": long, "blake3": hashes })
}

fn matches(d: &mut Dice) -> Value {
    let song = |d: &mut Dice| {
        let ms = [0, 180_000, 181_999, 182_001, 185_001, 196_000, 100_000][d.below(7)];
        let isrc = [None, None, None, None, Some("USNC10000002"), Some("usnc10000002")][d.below(6)].map(str::to_owned);
        matching::Tags { title: text(d, 5), artist: text(d, 3), duration_ms: ms, isrc }
    };
    let as_json = |t: &matching::Tags| json!([t.title, t.artist, t.duration_ms, t.isrc]);
    let mut out = vec![];
    for _ in 0..1024 {
        let a = song(d);
        let mut b = song(d);
        // Nearly the same, or nothing in common is all there would be.
        match d.below(4) {
            0 => b.title = format!("{}{}{}", a.title, d.of(BETWEEN), d.of(WORDS)),
            1 => (b.title, b.artist) = (format!("{} - {}", a.artist, a.title), d.of(WORDS).into()),
            2 => (b.title, b.artist) = (a.title.to_lowercase(), format!("{}{}{}", a.artist, d.of(BETWEEN), d.of(WORDS))),
            _ => {}
        }
        let score = matching::Prepared::new(&a).score(&matching::Prepared::new(&b));
        out.push(json!([as_json(&a), as_json(&b), score.to_bits()]));
    }
    let labels = ["FLAC 24/96", "FLAC 16/44.1", "ALAC", "alac 24/192", "WAV x/y", "AIFF 32/48", "MP3 320", "mp3 128", "MP3", "OGG 320", "AAC 256", "AAC 160", "OPUS 96", "", "AUDIO", "FLAC 24", "ogg x"];
    json!({ "scores": out, "quality": labels.iter().map(|l| json!([l, matching::quality(l)])).collect::<Vec<_>>() })
}

fn ranks(d: &mut Dice) -> Value {
    let mut out = vec![];
    for _ in 0..384 {
        let query = match d.below(3) {
            0 => format!("{} {}", d.of(WORDS), &d.of(WORDS).chars().take(3).collect::<String>()),
            1 => text(d, 3),
            _ => ["kanye wset", "neon coast tunel", "k.one", "beyonce", "nihgt drive"][d.below(5)].into(),
        };
        let lists: Vec<Vec<Item>> = (0..1 + d.below(3))
            .map(|_| {
                let some = (0..d.below(12)).map(|_| {
                    let (label, by) = (d.of(&["Song · ", "Album · ", "Podcast", "", "Artist", "Playlist · "]), text(d, 2));
                    let title = text(d, 3);
                    Item { id: format!("spotify:track:{}", d.below(40)), kind: ItemKind::Track, source: Source::Spotify, title, subtitle: format!("{label}{by}"), art: None, downloaded: false }
                });
                some.collect()
            })
            .collect();
        let shown: Vec<Value> = lists.iter().map(|l| l.iter().map(|i| json!([i.id, i.title, i.subtitle])).collect()).collect();
        // Songs whose numbers are eight apart are the same.
        let n = |i: &Item| i.id.rsplit(':').next().unwrap().parse::<u32>().unwrap() % 8;
        let ranked = search::rank(&query, lists, |a, b| n(a) == n(b) && n(a) < 4);
        out.push(json!([query, shown, ranked.iter().map(|c| c.iter().map(|i| i.id.clone()).collect::<Vec<_>>()).collect::<Vec<_>>()]));
    }
    Value::Array(out)
}

fn main() {
    let to = std::path::PathBuf::from(std::env::args().nth(1).expect("where to"));
    let write = |name: &str, v: Value| std::fs::write(to.join(name), v.to_string()).unwrap();
    write("names.json", names(&mut Dice(1)));
    write("matching.json", matches(&mut Dice(2)));
    write("ranking.json", ranks(&mut Dice(3)));
    rows::write(&to);
}
