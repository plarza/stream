//! Songs being brought here to keep, one at a time, and how far along that is. What's asked for is
//! noted in the library, so it goes on after the app was gone.

use std::collections::{HashSet, VecDeque};
use std::sync::Arc;
use std::time::{Duration, Instant};

use anyhow::Context;

use crate::core::{StreamCore, held, lock};
use crate::spotify::KeyRefused;
use crate::types::*;

#[derive(Default)]
pub(crate) struct Queue {
    waiting: VecDeque<String>,
    current: Option<String>,
    progress: f32,
    done: u32,
    total: u32,
    started: Option<Instant>,
    running: bool,
    /// Taken off while on their way.
    cancelled: HashSet<String>,
}

impl Queue {
    pub fn status(&self) -> DownloadStatus {
        let done = self.done as f32 + self.progress;
        let left = self.started.filter(|t| done > 0.0 && t.elapsed().as_secs() >= 1);
        DownloadStatus {
            current: self.current.clone(),
            progress: self.progress,
            queued: self.waiting.iter().cloned().collect(),
            done: self.done,
            total: self.total,
            seconds_left: left.map(|t| (t.elapsed().as_secs_f32() / done * (self.total as f32 - done)).max(0.0).ceil() as u32),
        }
    }
}

impl StreamCore {
    fn tell_downloads(&self) {
        let status = lock(&self.downloads).status();
        self.listener.downloads_changed(status);
    }

    /// Queues songs that aren't here yet and can be: Spotify's, and your files on other devices.
    pub(crate) fn download_songs(self: &Arc<Self>, ids: Vec<String>) -> Result<(), CoreError> {
        let songs: Vec<Track> =
            self.lib.tracks(ids).into_iter().filter(|t| !t.downloaded && (t.id.starts_with("spotify:track:") || t.remote)).collect();
        let signed_in = held(&self.session).is_some() || self.listener.secret(crate::core::SPOTIFY_PLAYBACK.into()).is_some();
        if !songs.is_empty() && !signed_in && songs.iter().all(|t| t.source == Source::Spotify) {
            return Err(CoreError::NotSignedIn);
        }
        let ids: Vec<String> = songs.into_iter().map(|t| t.id).collect();
        let noted = ids.clone();
        self.lib.write(move |tx| noted.iter().try_for_each(|id| tx.run("UPDATE tracks SET kept = '' WHERE id = ?1 AND kept IS NULL", [id]).map(drop)));
        self.enqueue(ids);
        Ok(())
    }

    /// Those asked for before the app was gone.
    pub(crate) fn resume_downloads(self: &Arc<Self>) {
        let left = self.lib.read(|db| db.query("SELECT id FROM tracks WHERE kept = '' ORDER BY n", (), |r| r.get(0)));
        if !left.is_empty() {
            self.enqueue(left);
        }
    }

    fn enqueue(self: &Arc<Self>, ids: Vec<String>) {
        let start = {
            let mut q = lock(&self.downloads);
            let has: HashSet<String> = q.waiting.iter().chain(&q.current).cloned().collect();
            for id in ids {
                q.cancelled.remove(&id);
                if !has.contains(&id) {
                    q.waiting.push_back(id);
                    q.total += 1;
                }
            }
            !q.waiting.is_empty() && !std::mem::replace(&mut q.running, true)
        };
        self.tell_downloads();
        if start {
            let me = self.clone();
            self.rt.spawn(async move { me.run_downloads().await });
        }
    }

    /// Takes songs off the queue, and off this device; they still stream.
    pub(crate) fn remove_downloads(&self, ids: Vec<String>) {
        {
            let mut q = lock(&self.downloads);
            let before = q.waiting.len();
            q.waiting.retain(|w| !ids.contains(w));
            q.total -= (before - q.waiting.len()) as u32;
            if let Some(c) = q.current.clone().filter(|c| ids.contains(c)) {
                q.cancelled.insert(c);
            }
        }
        let names = self.lib.write(move |tx| {
            let mut names: Vec<String> = vec![];
            for id in &ids {
                names.extend(tx.one("SELECT kept FROM tracks WHERE id = ?1", [id], |r| r.get::<_, Option<String>>(0))?.flatten());
                tx.run("UPDATE tracks SET kept = NULL WHERE id = ?1 AND kept IS NOT NULL", [id])?;
            }
            Ok(names)
        });
        names.iter().for_each(|n| self.files.drop_kept(n));
        self.tell_downloads();
    }

    pub(crate) fn cancel_downloads(&self) {
        let all = {
            let q = lock(&self.downloads);
            q.waiting.iter().chain(&q.current).cloned().collect()
        };
        self.remove_downloads(all);
    }

    async fn run_downloads(self: Arc<Self>) {
        loop {
            let next = {
                let mut q = lock(&self.downloads);
                q.current = q.waiting.pop_front();
                q.progress = 0.0;
                q.started.get_or_insert_with(Instant::now);
                if q.current.is_none() {
                    *q = Queue::default();
                }
                q.current.clone()
            };
            self.tell_downloads();
            self.pages_moved();
            let Some(id) = next else { return };
            let got = self.bring_patiently(&id).await;
            let cancelled = {
                let mut q = lock(&self.downloads);
                q.current = None;
                q.progress = 0.0;
                q.done += 1;
                q.cancelled.remove(&id)
            };
            match got {
                Ok(name) if cancelled => self.files.drop_kept(&name),
                Ok(name) => self.lib.keep(&id, Some(&name)),
                Err(_) if cancelled => {}
                Err(_) => {
                    self.lib.keep(&id, None);
                    let title = self.lib.track(&id).map(|t| t.title).unwrap_or_default();
                    self.say(format!("Couldn’t download “{title}”"));
                }
            }
        }
    }

    /// One song. Where there's no way to it, or Spotify turns down its key as it does after many
    /// in a row, it waits (1 s, then 32 s, doubling, about a quarter of an hour in all) rather
    /// than fail it and everything behind it.
    async fn bring_patiently(self: &Arc<Self>, id: &str) -> anyhow::Result<String> {
        let gone = || lock(&self.downloads).cancelled.contains(id);
        let mut waits = [1, 32, 64, 128, 256, 512].into_iter();
        loop {
            let got = self.bring(id).await;
            let Err(e) = &got else { return got };
            let later = e.is::<KeyRefused>() || e.is::<crate::player::Unreachable>() || e.chain().any(|c| c.is::<reqwest::Error>());
            let Some(wait) = waits.next().filter(|_| later && !gone()) else { return got };
            let until = tokio::time::Instant::now() + Duration::from_secs(wait);
            while tokio::time::Instant::now() < until && !gone() {
                // A new session, or the app coming forward, ends the wait.
                tokio::select! {
                    () = tokio::time::sleep(Duration::from_secs(1)) => {}
                    () = self.download_added.notified() => break,
                }
            }
        }
    }

    async fn bring(self: &Arc<Self>, id: &str) -> anyhow::Result<String> {
        let weak = Arc::downgrade(self);
        let progress: Arc<dyn Fn(f32) + Send + Sync> = Arc::new(move |p: f32| {
            let Some(me) = weak.upgrade() else { return };
            // A notice for each hundredth is plenty to draw a ring.
            let mut q = lock(&me.downloads);
            if (p - q.progress).abs() >= 0.01 {
                q.progress = p.clamp(0.0, 1.0);
                drop(q);
                me.tell_downloads();
            }
        });
        let t = self.lib.track(id).context("an unknown song")?;
        let place = self.lib.place(id).unwrap_or_default();
        if t.source == Source::Local {
            let (hash, rel) = (place.hash.context("the song isn't in your account")?, place.rel.unwrap_or_default());
            let file = self.files.take(&hash, &rel, place.size, progress).await?;
            return self.files.keep(&file, &rel);
        }
        let Some(session) = held(&self.session).filter(|s| s.is_live()) else {
            self.reconnect();
            return Err(crate::player::Unreachable("not connected to Spotify".into()).into());
        };
        let part = self.files.downloads().join(format!(".{}.part", id.replace(':', "-")));
        std::fs::create_dir_all(self.files.downloads())?;
        let clean = |s: &str| s.chars().map(|c| if c == '/' || c == ':' || c.is_control() { '_' } else { c }).collect::<String>();
        let name = format!("Spotify/{} - {} [{}].ogg", clean(&t.artist), clean(&t.title), id.trim_start_matches("spotify:track:"));
        let got = session.save(id.to_owned(), part.clone(), progress).await;
        let kept = got.and_then(|(gain, peak)| {
            self.lib.set_loudness(id, gain, peak);
            self.files.keep(&part, &name)
        });
        let _ = std::fs::remove_file(part);
        kept
    }
}
