//! Stream's core through what the iPhone and Mac apps call. Each device is a real core with its
//! own library, over the small library in tests/library. Devices of one person share a journal in
//! memory that behaves as the aza node does; one test uses the real node. Spotify, SoundCloud,
//! Last.fm and LRCLIB are invented (fake.rs), as is Spotify's streaming (session.rs). There's no
//! audio device: a test pulls the sound itself.

mod device;
mod downloads;
mod fake;
mod importing;
mod library;
mod node;
mod playing;
mod playlists;
mod services;
mod session;
mod sharing;
