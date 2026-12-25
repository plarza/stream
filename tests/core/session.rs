//! Spotify's streaming, invented: every song is a short Ogg file, and the connection breaks when
//! a test says so.

use std::collections::HashMap;
use std::io::{Read, Seek, SeekFrom};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering::SeqCst};
use std::sync::{Arc, Mutex};

use serde_json::Value;
use stream_core::spotify::*;
use stream_core::*;

#[derive(Default)]
pub struct Spotify {
    pub live: AtomicBool,
    /// Logins so far, and whether they're let in.
    pub logins: AtomicU32,
    pub shut: AtomicBool,
    /// Bytes a song gives before its connection breaks; 0: it doesn't.
    pub breaks_after: AtomicU64,
    /// Songs whose key is turned down so many times still.
    pub refusals: AtomicU32,
    pub opened: Mutex<Vec<String>>,
    pub prepared: Mutex<Vec<String>>,
    pub follow_on: Mutex<Vec<Streamed>>,
    pub answers: Mutex<HashMap<String, Value>>,
    pub lyrics: Mutex<Option<Value>>,
}

pub fn sound() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../tests/library/Gapless/ogg1.ogg")
}

pub fn row(id: &str, title: &str) -> Streamed {
    Streamed { id: format!("spotify:track:{id}"), title: title.into(), artist: "Neon Coast".into(), duration_ms: 726, ..Default::default() }
}

/// The connector and every session it makes are one thing here.
#[derive(Clone)]
pub struct Line(pub Arc<Spotify>);

impl Connect for Line {
    fn connect(&self, login: Login, _: String) -> Doing<'_, Result<(Arc<dyn Session>, String), Refusal>> {
        Box::pin(async move {
            if self.0.shut.load(SeqCst) {
                return Err(Refusal::Unreachable("no network".into()));
            }
            if matches!(&login, Login::Saved(s) if s == "revoked") {
                return Err(Refusal::Credentials);
            }
            self.0.logins.fetch_add(1, SeqCst);
            self.0.live.store(true, SeqCst);
            Ok((Arc::new(self.clone()) as Arc<dyn Session>, "kept".into()))
        })
    }
}

struct Breaking {
    file: std::fs::File,
    left: Option<u64>,
    line: Arc<Spotify>,
}

impl Read for Breaking {
    fn read(&mut self, buf: &mut [u8]) -> std::io::Result<usize> {
        let most = self.left.unwrap_or(u64::MAX).min(buf.len() as u64) as usize;
        if most == 0 {
            self.line.breaks_after.store(0, SeqCst);
            self.line.live.store(false, SeqCst);
            return Err(std::io::Error::other(Unreachable("lost the connection to Spotify".into())));
        }
        let n = self.file.read(&mut buf[..most])?;
        if let Some(l) = &mut self.left {
            *l -= n as u64;
        }
        Ok(n)
    }
}

impl Seek for Breaking {
    fn seek(&mut self, to: SeekFrom) -> std::io::Result<u64> {
        self.file.seek(to)
    }
}

impl symphonia::core::io::MediaSource for Breaking {
    fn is_seekable(&self) -> bool {
        true
    }
    fn byte_len(&self) -> Option<u64> {
        Some(self.file.metadata().unwrap().len())
    }
}

impl Session for Line {
    fn is_live(&self) -> bool {
        self.0.live.load(SeqCst)
    }

    fn open(&self, uri: &str, _: bool, _: &dyn Fn() -> bool) -> anyhow::Result<Opened> {
        if !self.is_live() {
            return Err(Unreachable("lost the connection to Spotify".into()).into());
        }
        self.0.opened.lock().unwrap().push(uri.into());
        let left = Some(self.0.breaks_after.load(SeqCst)).filter(|n| *n > 0);
        let source = Breaking { file: std::fs::File::open(sound())?, left, line: self.0.clone() };
        Ok(Opened { source: Box::new(source), ext: Some("ogg".into()), gain: Gain::NONE })
    }

    fn prepare(&self, uri: &str) {
        self.0.prepared.lock().unwrap().push(uri.into());
    }

    fn save(&self, _: String, to: PathBuf, progress: Progress) -> Doing<'_, anyhow::Result<(f32, f32)>> {
        Box::pin(async move {
            if self.0.refusals.load(SeqCst) > 0 {
                self.0.refusals.fetch_sub(1, SeqCst);
                return Err(KeyRefused.into());
            }
            std::fs::copy(sound(), to)?;
            progress(1.0);
            Ok((-6.0, 0.9))
        })
    }

    fn ask<'a>(&'a self, (name, _): (&'a str, &'a str), _: Value) -> Doing<'a, anyhow::Result<Value>> {
        Box::pin(async move { self.0.answers.lock().unwrap().get(name).cloned().ok_or_else(|| anyhow::anyhow!("no answer to {name}")) })
    }

    fn lyrics(&self, _: String) -> Doing<'_, Option<Value>> {
        Box::pin(async move { self.0.lyrics.lock().unwrap().clone() })
    }

    fn follow_on(&self, _: String, recent: Vec<String>) -> Doing<'_, anyhow::Result<Vec<Streamed>>> {
        assert!(!recent.is_empty());
        Box::pin(async move { Ok(self.0.follow_on.lock().unwrap().clone()) })
    }

    fn show(&self, _: String) -> Doing<'_, anyhow::Result<Show>> {
        Box::pin(async move { anyhow::bail!("no shows") })
    }

    fn playlist(&self, _: String) -> Doing<'_, anyhow::Result<(String, Vec<Streamed>)>> {
        Box::pin(async move { Ok(("Made for you".into(), vec![row("mix1", "First Mix"), row("mix2", "Second Mix")])) })
    }
}
