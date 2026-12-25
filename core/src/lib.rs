//! Stream without its screens: the player, the library, search, the services, playlists,
//! downloads, lyrics and what your devices share. The apps draw what's here (`api.rs`) and give
//! it an audio device.

uniffi::setup_scaffolding!("stream_bindings");

mod account;
mod accounts;
mod api;
mod core;
mod decode;
mod downloads;
mod files;
mod import;
mod lastfm;
mod library;
mod lists;
mod lyrics;
mod matching;
mod mp4;
mod old_node;
mod placed;
mod output;
mod pages;
mod player;
mod playlists;
mod queue;
mod scan;
mod search;
mod shared;
mod soundcloud;
pub mod spotify;
mod tone;
mod types;

pub use api::{HomeFeed, PageFeed, Sound};
pub use core::{Config, Listener, StreamCore};
pub use old_node::{OldNode, Proves};
pub use output::Output;
pub use player::{Event, Opened, Player, Supply, Unreachable};
pub use queue::{Queue, Saved};
pub use tone::Gain;
pub use types::*;
