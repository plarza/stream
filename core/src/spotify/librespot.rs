//! The streaming session, on librespot: its connection, catalogue and audio files. Decoding is the
//! player's, as for every other song.

use std::io::{self, Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use anyhow::{Context, anyhow};
use futures_util::{StreamExt, stream};
use librespot_audio::{AudioDecrypt, AudioFile};
use librespot_core::authentication::Credentials;
use librespot_core::cache::Cache;
use librespot_core::config::SessionConfig;
use librespot_core::session::Session as Inner;
use librespot_core::{SpotifyId, SpotifyUri};
use librespot_metadata::audio::{AudioFileFormat as Format, AudioFiles, AudioItem};
use librespot_metadata::image::Images;
use librespot_metadata::{Episode, Metadata, Playlist, Show as SessionShow, Track as SessionTrack};
use librespot_protocol::authentication::AuthenticationType;
use librespot_protocol::autoplay_context_request::AutoplayContextRequest;
use serde_json::Value;
use symphonia::core::io::MediaSource;
use tokio::runtime::Handle;

use super::*;
use crate::player::Unreachable;
use crate::tone::Gain;
use crate::types::{ArtistCredit, ItemKind, Source};

/// Spotify's own header before the Ogg stream, with the song's loudness in it.
const HEADER: u64 = 0xa7;
const LOUDNESS: u64 = 144;
/// Best first; most podcasts only have the last few.
const FORMATS: [Format; 7] =
    [Format::OGG_VORBIS_320, Format::MP3_320, Format::MP3_256, Format::OGG_VORBIS_160, Format::MP3_160, Format::OGG_VORBIS_96, Format::MP3_96];
const IMAGES: &str = "https://i.scdn.co/image/";
const AUTOPLAY_SONGS: usize = 25;

pub struct Librespot {
    /// Where songs that were streamed are kept to play again, and how much of them.
    pub cache: PathBuf,
    pub most: u64,
}

impl Connect for Librespot {
    fn connect(&self, login: Login, device: String) -> Doing<'_, Result<(Arc<dyn Session>, String), Refusal>> {
        Box::pin(async move {
            let credentials = match login {
                Login::Token(t) => Credentials::with_access_token(t),
                Login::Saved(s) => serde_json::from_str(&s).map_err(|_| Refusal::Credentials)?,
            };
            let refused = |why: String| match why {
                w if w.contains("Bad credentials") || w.contains("Could not validate credentials") => Refusal::Credentials,
                w if w.contains("Premium") => Refusal::Premium,
                w => Refusal::Unreachable(w),
            };
            let config = SessionConfig { client_id: auth::PLAYBACK_CLIENT_ID.into(), device_id: device, ..Default::default() };
            let cache = Cache::new(None::<&Path>, None, Some(&self.cache), Some(self.most)).map_err(|e| refused(e.to_string()))?;
            let session = Inner::new(config, Some(cache));
            match tokio::time::timeout(Duration::from_secs(30), session.connect(credentials, false)).await {
                Err(_) => return Err(Refusal::Unreachable("timed out".into())),
                Ok(Err(e)) => return Err(refused(e.to_string())),
                Ok(Ok(())) => {}
            }
            let keep = Credentials {
                username: Some(session.username()),
                auth_type: AuthenticationType::AUTHENTICATION_STORED_SPOTIFY_CREDENTIALS,
                auth_data: session.auth_data(),
            };
            let it = Arc::new(Playback { session, http: reqwest::Client::new(), rt: Handle::current(), next: Arc::default() });
            Ok((it as Arc<dyn Session>, serde_json::to_string(&keep).unwrap_or_default()))
        })
    }
}

struct Playback {
    session: Inner,
    /// Spotify's own APIs turn away our name.
    http: reqwest::Client,
    rt: Handle,
    /// The song that's next, opened ahead.
    next: Arc<Mutex<Option<(String, Ready)>>>,
}

/// A file ready to be read, past Spotify's header.
struct Ready {
    file: AudioDecrypt<AudioFile>,
    start: u64,
    len: u64,
    format: Format,
    /// Decibels and peak.
    loudness: Option<(f32, f32)>,
}

fn plain(e: librespot_core::Error) -> anyhow::Error {
    anyhow!("{e}")
}

async fn ready(session: &Inner, uri: &str) -> anyhow::Result<Ready> {
    let id = SpotifyUri::from_uri(uri).map_err(plain)?;
    let item = AudioItem::get_file(session, id).await.map_err(plain)?;
    let item = available(session, item).await.context("this song is unavailable on Spotify")?;
    let (format, file_id) = FORMATS.iter().find_map(|f| Some((*f, *item.files.get(f)?))).context("this song has no audio on Spotify")?;
    let per_second = match format {
        Format::OGG_VORBIS_320 | Format::MP3_320 => 40 * 1024,
        Format::MP3_256 => 32 * 1024,
        Format::OGG_VORBIS_160 | Format::MP3_160 => 20 * 1024,
        _ => 12 * 1024,
    };
    let track_id: SpotifyId = (&item.track_id).try_into().map_err(plain)?;
    // Some podcasts aren't encrypted: no key then, and none is needed.
    let (file, key) = tokio::join!(AudioFile::open(session, file_id, per_second), session.audio_key().request(track_id, file_id));
    if let Err(e) = &key
        && item.uri.starts_with("spotify:track:")
    {
        aza_rt::warn!("Spotify gave no audio key", why = aza_rt::kind(e));
        return Err(KeyRefused.into());
    }
    let file = file.map_err(plain)?;
    let control = file.get_stream_loader_controller().map_err(plain)?;
    let len = control.len() as u64;
    // A few big ranges in place of one request a read, of which Spotify allows 300 in 30 seconds.
    control.set_stream_mode();
    let ogg = AudioFiles::is_ogg_vorbis(format);
    tokio::task::spawn_blocking(move || {
        let mut file = AudioDecrypt::new(key.ok(), file);
        let mut loudness = None;
        if ogg {
            let mut b = [0; 8];
            file.seek(SeekFrom::Start(LOUDNESS))?;
            file.read_exact(&mut b)?;
            let n = |i: usize| f32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
            loudness = Some((n(0), n(4)));
        }
        let start = if ogg { HEADER } else { 0 };
        file.seek(SeekFrom::Start(start))?;
        Ok(Ready { file, start, len, format, loudness })
    })
    .await?
}

/// The item itself, or another release of it that can be played here.
async fn available(session: &Inner, item: AudioItem) -> Option<AudioItem> {
    if item.availability.is_err() {
        return None;
    }
    if !item.files.is_empty() {
        return Some(item);
    }
    let others = stream::iter(item.alternatives?.0).map(|id| AudioItem::get_file(session, id)).buffer_unordered(4);
    let mut others = std::pin::pin!(others.filter_map(|i| std::future::ready(i.ok().filter(|i| i.availability.is_ok() && !i.files.is_empty()))));
    others.next().await
}

/// The Ogg or MP3 stream inside Spotify's file.
struct Sound {
    file: AudioDecrypt<AudioFile>,
    start: u64,
    len: u64,
    at: u64,
    session: Inner,
}

impl Read for Sound {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        let n = self.file.read(buf).map_err(|e| match self.session.is_invalid() {
            true => io::Error::other(Unreachable("lost the connection to Spotify".into())),
            false => e,
        })?;
        self.at += n as u64;
        Ok(n)
    }
}

impl Seek for Sound {
    fn seek(&mut self, to: SeekFrom) -> io::Result<u64> {
        let at = match to {
            SeekFrom::Start(n) => Some(n),
            SeekFrom::End(n) => (self.len - self.start).checked_add_signed(n),
            SeekFrom::Current(n) => self.at.checked_add_signed(n),
        };
        let at = at.ok_or(io::ErrorKind::InvalidInput)?;
        self.file.seek(SeekFrom::Start(self.start + at))?;
        self.at = at;
        Ok(at)
    }
}

impl MediaSource for Sound {
    fn is_seekable(&self) -> bool {
        true
    }
    fn byte_len(&self) -> Option<u64> {
        Some(self.len - self.start)
    }
}

impl Session for Playback {
    fn is_live(&self) -> bool {
        !self.session.is_invalid()
    }

    fn open(&self, uri: &str, loudness: bool, still: &dyn Fn() -> bool) -> anyhow::Result<Opened> {
        let away = || Unreachable("lost the connection to Spotify".into());
        if !self.is_live() {
            return Err(away().into());
        }
        let next = self.next.lock().unwrap_or_else(|e| e.into_inner()).take();
        let r = match next {
            Some((u, r)) if u == uri => r,
            _ => {
                let (session, uri) = (self.session.clone(), uri.to_owned());
                match crate::files::wait(&self.rt, async move { ready(&session, &uri).await }, still) {
                    None => return Err(away().into()),
                    Some(Err(e)) if !self.is_live() => return Err(e.context(away())),
                    Some(r) => r?,
                }
            }
        };
        let gain = r.loudness.filter(|_| loudness).map_or(Gain::NONE, |(db, peak)| Gain::spotify(db, peak));
        let ext = if AudioFiles::is_ogg_vorbis(r.format) { "ogg" } else { "mp3" };
        let sound = Sound { file: r.file, start: r.start, len: r.len, at: 0, session: self.session.clone() };
        Ok(Opened { source: Box::new(sound), ext: Some(ext.into()), gain })
    }

    fn prepare(&self, uri: &str) {
        let (session, uri, next) = (self.session.clone(), uri.to_owned(), self.next.clone());
        self.rt.spawn(async move {
            if let Ok(r) = ready(&session, &uri).await {
                *next.lock().unwrap_or_else(|e| e.into_inner()) = Some((uri, r));
            }
        });
    }

    fn save(&self, uri: String, to: PathBuf, progress: Progress) -> Doing<'_, anyhow::Result<(f32, f32)>> {
        Box::pin(async move {
            let mut r = ready(&self.session, &uri).await?;
            anyhow::ensure!(AudioFiles::is_ogg_vorbis(r.format), "no Vorbis audio for this song");
            tokio::task::spawn_blocking(move || {
                let mut out = std::fs::File::create(&to)?;
                let (mut buf, mut got, all) = (vec![0; 1 << 16], 0u64, r.len - r.start);
                loop {
                    let n = r.file.read(&mut buf)?;
                    if n == 0 {
                        break;
                    }
                    anyhow::ensure!(got > 0 || buf[..n].starts_with(b"OggS"), "the download isn't a song");
                    io::Write::write_all(&mut out, &buf[..n])?;
                    got += n as u64;
                    progress(got as f32 / all.max(1) as f32);
                }
                anyhow::ensure!(got > 0 && got == all, "the download broke off");
                out.sync_all()?;
                Ok(r.loudness.unwrap_or((0.0, 1.0)))
            })
            .await?
        })
    }

    fn ask<'a>(&'a self, (name, hash): (&'a str, &'a str), variables: Value) -> Doing<'a, anyhow::Result<Value>> {
        Box::pin(async move {
            let token = self.session.login5().auth_token().await.map_err(plain)?;
            let client = self.session.spclient().client_token().await.map_err(plain)?;
            let body = serde_json::json!({
                "variables": variables, "operationName": name,
                "extensions": { "persistedQuery": { "version": 1, "sha256Hash": hash } },
            });
            let ask = self.http.post("https://api-partner.spotify.com/pathfinder/v2/query").bearer_auth(&token.access_token);
            let ask = ask.header("client-token", client).header("app-platform", "WebPlayer").json(&body);
            let v: Value = ask.send().await?.error_for_status()?.json().await?;
            anyhow::ensure!(!v["data"].is_null(), "Spotify didn't answer");
            Ok(v)
        })
    }

    fn lyrics(&self, uri: String) -> Doing<'_, Option<Value>> {
        Box::pin(async move {
            let id = SpotifyId::from_base62(uri.rsplit(':').next()?).ok()?;
            serde_json::from_slice(&self.session.spclient().get_lyrics(&id).await.ok()?).ok()
        })
    }

    fn follow_on(&self, context: String, recent: Vec<String>) -> Doing<'_, anyhow::Result<Vec<Streamed>>> {
        Box::pin(async move {
            let mut ask = AutoplayContextRequest::new();
            ask.set_context_uri(context);
            ask.recent_track_uri = recent.clone();
            let client = self.session.spclient();
            let found = client.get_autoplay_context(&ask).await.map_err(plain)?;
            let mut uris: Vec<String> = vec![];
            for page in &found.pages {
                let mut songs: Vec<String> = page.tracks.iter().map(|t| t.uri().to_string()).collect();
                // A page can come as only a link to its songs.
                if songs.is_empty() && !page.page_url().is_empty() {
                    let link = page.page_url().trim_start_matches("hm://context-resolve/v1/");
                    if let Ok(more) = client.get_context(link).await {
                        songs = more.pages.iter().flat_map(|p| p.tracks.iter().map(|t| t.uri().to_string())).collect();
                    }
                }
                uris.extend(songs.into_iter().filter(|u| u.starts_with("spotify:track:") && !recent.contains(u)));
                if uris.len() >= AUTOPLAY_SONGS {
                    break;
                }
            }
            uris.dedup();
            uris.truncate(AUTOPLAY_SONGS);
            Ok(self.songs(uris.iter().filter_map(|u| SpotifyUri::from_uri(u).ok()).collect()).await)
        })
    }

    fn show(&self, id: String) -> Doing<'_, anyhow::Result<Show>> {
        Box::pin(async move {
            let uri = SpotifyUri::from_uri(&id).map_err(plain)?;
            let show = SessionShow::get(&self.session, &uri).await.map_err(plain)?;
            let item = Item {
                id: id.clone(),
                kind: ItemKind::Show,
                source: Source::Spotify,
                title: show.name.clone(),
                subtitle: show.publisher.clone(),
                art: image(&show.covers),
                downloaded: false,
            };
            let ids: Vec<SpotifyUri> = show.episodes.iter().take(200).cloned().collect();
            let mut all: Vec<Episode> = stream::iter(ids)
                .map(|u| async move { Episode::get(&self.session, &u).await.ok() })
                .buffered(16)
                .filter_map(std::future::ready)
                .collect()
                .await;
            all.sort_by_key(|e| std::cmp::Reverse(e.publish_time.as_timestamp_ms()));
            let row = |e: &Episode| {
                let t = &e.publish_time;
                EpisodeRow {
                    row: Streamed {
                        id: e.id.to_uri().unwrap_or_default(),
                        title: e.name.clone(),
                        artist: item.title.clone(),
                        album: item.title.clone(),
                        album_id: Some(id.clone()),
                        art: image(&e.covers).or_else(|| item.art.clone()),
                        duration_ms: e.duration.max(0) as u32,
                        ..Default::default()
                    },
                    released: format!("{:04}-{:02}-{:02}", t.year(), u8::from(t.month()), t.day()),
                    description: e.description.clone(),
                    left: None,
                }
            };
            let episodes = all.iter().take(50).map(row).collect();
            Ok(Show { item, description: show.description.clone(), episodes })
        })
    }

    fn playlist(&self, id: String) -> Doing<'_, anyhow::Result<(String, Vec<Streamed>)>> {
        Box::pin(async move {
            let uri = SpotifyUri::from_uri(&id).map_err(plain)?;
            let list = Playlist::get(&self.session, &uri).await.map_err(plain)?;
            let songs = list.tracks().filter(|u| matches!(u, SpotifyUri::Track { .. })).take(300).cloned().collect();
            Ok((list.name().to_string(), self.songs(songs).await))
        })
    }
}

impl Playback {
    async fn songs(&self, ids: Vec<SpotifyUri>) -> Vec<Streamed> {
        let all = stream::iter(ids).map(|u| async move { SessionTrack::get(&self.session, &u).await.ok() }).buffered(16);
        all.filter_map(|t| std::future::ready(t.as_ref().map(song))).collect().await
    }
}

fn song(t: &SessionTrack) -> Streamed {
    let credit = |a: &librespot_metadata::Artist| Some(ArtistCredit { id: a.id.to_uri().ok()?, name: a.name.clone() });
    Streamed {
        id: t.id.to_uri().unwrap_or_default(),
        title: t.name.clone(),
        artist: t.artists.iter().map(|a| a.name.clone()).collect::<Vec<_>>().join(", "),
        artist_id: t.artists.first().and_then(|a| a.id.to_uri().ok()),
        artists: t.artists.iter().filter_map(credit).collect(),
        album: t.album.name.clone(),
        album_id: t.album.id.to_uri().ok(),
        art: image(&t.album.covers),
        duration_ms: t.duration.max(0) as u32,
        track_no: t.number.max(0) as u32,
        disc_no: t.disc_number.max(0) as u32,
        isrc: t.external_ids.iter().find(|e| e.external_type == "isrc").map(|e| e.id.to_uppercase()),
    }
}

fn image(all: &Images) -> Option<String> {
    let widest = all.iter().max_by_key(|i| i.width)?;
    Some(format!("{IMAGES}{}", widest.id.to_base16().ok()?))
}
