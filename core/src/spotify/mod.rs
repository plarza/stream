//! Spotify, in two halves. The Web API (`api`, `auth`), through your own developer app, is for the
//! library, playlists and search. Playback, and what the Web API doesn't give, comes over a
//! streaming session, which rests on an unofficial client: it is behind [`Session`], so nothing
//! else depends on it, and your own files never do.

pub mod api;
pub mod auth;
pub mod librespot;

use std::path::PathBuf;
use std::pin::Pin;
use std::sync::Arc;

use serde_json::Value;

use crate::player::Opened;
use crate::types::{Item, Streamed};

pub type Doing<'a, T> = Pin<Box<dyn Future<Output = T> + Send + 'a>>;
pub type Progress = Arc<dyn Fn(f32) + Send + Sync>;

/// A connection to Spotify's streaming servers, signed in with Premium.
pub trait Session: Send + Sync {
    /// Whether the connection is up. Once it isn't, it never is again.
    fn is_live(&self) -> bool;

    /// A song's or episode's sound, arriving while it plays. Blocks for its first bytes. A
    /// connection that breaks is an [`Unreachable`](crate::player::Unreachable), here or from a read.
    fn open(&self, uri: &str, loudness: bool, still: &dyn Fn() -> bool) -> anyhow::Result<Opened>;

    /// Fetches the start of a song that's next.
    fn prepare(&self, uri: &str);

    /// Writes a song as a plain Ogg Vorbis file. Answers its loudness: decibels and peak.
    fn save(&self, uri: String, to: PathBuf, progress: Progress) -> Doing<'_, anyhow::Result<(f32, f32)>>;

    /// One of the Spotify apps' own GraphQL queries, by its name and hash.
    fn ask<'a>(&'a self, query: (&'a str, &'a str), variables: Value) -> Doing<'a, anyhow::Result<Value>>;

    /// A song's lyrics as Spotify gives them.
    fn lyrics(&self, uri: String) -> Doing<'_, Option<Value>>;

    /// What Spotify plays when `context` runs out.
    fn follow_on(&self, context: String, recent: Vec<String>) -> Doing<'_, anyhow::Result<Vec<Streamed>>>;

    /// A podcast and its newest episodes, and a playlist and its songs: those the Web API keeps
    /// to itself.
    fn show(&self, id: String) -> Doing<'_, anyhow::Result<Show>>;
    fn playlist(&self, id: String) -> Doing<'_, anyhow::Result<(String, Vec<Streamed>)>>;
}

/// A podcast as Spotify describes it.
pub struct Show {
    pub item: Item,
    pub description: String,
    pub episodes: Vec<EpisodeRow>,
}

/// An episode, when it came out, what it's about, and where Spotify has it left off.
#[derive(Clone, Debug)]
pub struct EpisodeRow {
    pub row: Streamed,
    pub released: String,
    pub description: String,
    pub left: Option<(u32, bool)>,
}

/// How a session is made.
pub trait Connect: Send + Sync {
    /// `credentials`: from [`Login::saved`]. Answers the session and credentials to keep.
    fn connect(&self, login: Login, device: String) -> Doing<'_, Result<(Arc<dyn Session>, String), Refusal>>;
}

#[derive(Clone, Debug)]
pub enum Login {
    /// Straight from an approval.
    Token(String),
    /// Kept from an earlier session.
    Saved(String),
}

/// Why the streaming servers didn't take a login.
#[derive(Clone, Debug, PartialEq)]
pub enum Refusal {
    /// The credentials are no good any more: approve again.
    Credentials,
    Premium,
    /// Couldn't get through.
    Unreachable(String),
}

impl Refusal {
    pub fn message(&self) -> String {
        match self {
            Refusal::Credentials => "Spotify didn't accept the playback sign-in. Sign in again to approve playback.".into(),
            Refusal::Premium => "Playback needs Spotify Premium.".into(),
            Refusal::Unreachable(why) if why.contains("Try another access point") => {
                "Spotify's streaming servers turned the app away. Try again in a minute.".into()
            }
            Refusal::Unreachable(why) => format!("Couldn't reach Spotify's streaming servers ({why})."),
        }
    }
}

/// Spotify turned down the key to a song's audio, as it does for a while after many songs in a
/// row: the same song goes through if asked for later.
#[derive(Debug, thiserror::Error)]
#[error("Spotify turned down the audio key")]
pub struct KeyRefused;
