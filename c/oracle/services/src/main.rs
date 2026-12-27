//! Answers of the Rust core for the C one's tests.
#![allow(dead_code, unused_imports)]

uniffi::setup_scaffolding!("services_oracle");

#[path = "../made/core/account.rs"]
mod account;
#[path = "../made/core/accounts.rs"]
mod accounts;
#[path = "../made/core/api.rs"]
mod api;
#[path = "../made/core/core.rs"]
mod core;
#[path = "../made/core/decode.rs"]
mod decode;
#[path = "../made/core/downloads.rs"]
mod downloads;
#[path = "../made/core/files.rs"]
mod files;
#[path = "../made/core/import.rs"]
mod import;
#[path = "../made/core/lastfm.rs"]
mod lastfm;
#[path = "../made/core/library.rs"]
mod library;
#[path = "../made/core/lists.rs"]
mod lists;
#[path = "../made/core/lyrics.rs"]
mod lyrics;
#[path = "../made/core/matching.rs"]
mod matching;
#[path = "../made/core/mp4.rs"]
mod mp4;
#[path = "../made/core/old_node.rs"]
mod old_node;
#[path = "../made/core/output.rs"]
mod output;
#[path = "../made/core/pages.rs"]
mod pages;
#[path = "../made/core/placed.rs"]
mod placed;
#[path = "../made/core/player.rs"]
mod player;
#[path = "../made/core/playlists.rs"]
mod playlists;
#[path = "../made/core/queue.rs"]
mod queue;
#[path = "../made/core/scan.rs"]
mod scan;
#[path = "../made/core/search.rs"]
mod search;
#[path = "../made/core/shared.rs"]
mod shared;
#[path = "../made/core/soundcloud.rs"]
mod soundcloud;
#[path = "../made/core/tone.rs"]
mod tone;
#[path = "../made/core/types.rs"]
mod types;
#[path = "../made/core/spotify/mod.rs"]
mod spotify;

mod told;
mod tour;
mod vectors;

pub use old_node::Proves;
use types::*;

fn main() {
    let words: Vec<String> = std::env::args().collect();
    match words.get(1).map(String::as_str) {
        Some("vectors") => vectors::write(words[2].parse().unwrap()),
        Some("tour") => tour::go(),
        Some("time") => tour::time(),
        _ => panic!("vectors <count>, tour, or time"),
    }
}
