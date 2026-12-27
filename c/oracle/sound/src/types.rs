//! Of the core's types, what the player knows.

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum PlaybackStatus {
    #[default]
    Stopped,
    Playing,
    Paused,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Source {
    #[default]
    Local,
}

#[derive(Debug, Clone, PartialEq, Default)]
pub struct Track {
    pub id: String,
    pub source: Source,
    pub title: String,
    pub duration_ms: u32,
}

#[derive(Debug, Clone, PartialEq)]
pub struct QueueEntry {
    pub key: u64,
    pub track: Track,
}

#[derive(Debug, Clone, PartialEq, Default)]
pub struct QueueSnapshot {
    pub up_next: Vec<QueueEntry>,
    pub context: Vec<QueueEntry>,
    pub autoplay: Vec<QueueEntry>,
    pub context_title: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Default)]
pub struct PlayerState {
    pub status: PlaybackStatus,
    pub track: Option<Track>,
    pub position_ms: u32,
    pub at_ms: i64,
    pub waiting: bool,
    pub shuffle: bool,
    pub repeat: bool,
    pub queue_version: u64,
    pub context_title: Option<String>,
    pub context_id: Option<String>,
}

pub fn now() -> i64 {
    now_ms() / 1000
}

pub fn now_ms() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_millis() as i64)
}
