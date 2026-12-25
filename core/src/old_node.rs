//! The Stream node of before (stream.aza.network), which held your files until your account did.
//! Only read, and only for files no updated device has given to the account yet: those are played from it, and
//! brought over, so that it can go. This file goes with it.

use std::sync::{Arc, Mutex};

use anyhow::{Context, Result, bail};
use base64::Engine;
use base64::engine::general_purpose::STANDARD;
use serde_json::{Value, json};

use crate::core::{StreamCore, lock};

pub const URL: &str = "https://stream.aza.network";

/// Proves to a server who this device is, for a challenge of its: certificate and signature.
pub trait Proves: Send + Sync {
    fn prove(&self, challenge: Vec<u8>) -> crate::spotify::Doing<'_, Result<(Vec<u8>, Vec<u8>)>>;
}

impl Proves for aza_kit::AzaClient {
    fn prove(&self, challenge: Vec<u8>) -> crate::spotify::Doing<'_, Result<(Vec<u8>, Vec<u8>)>> {
        Box::pin(async move {
            let s = self.sign_in(challenge).await?;
            Ok((s.certificate, s.proof))
        })
    }
}

pub struct OldNode {
    http: reqwest::Client,
    base: String,
    who: Arc<dyn Proves>,
    token: Mutex<Option<String>>,
}

impl OldNode {
    pub fn new(http: reqwest::Client, base: String, who: Arc<dyn Proves>) -> OldNode {
        OldNode { http, base, who, token: Mutex::default() }
    }

    async fn token(&self, refused: Option<&str>) -> Result<String> {
        let held = self.token.lock().unwrap_or_else(|e| e.into_inner()).clone().filter(|t| Some(t.as_str()) != refused);
        if let Some(t) = held {
            return Ok(t);
        }
        let v: Value = self.http.get(format!("{}/v1/challenge", self.base)).send().await?.error_for_status()?.json().await?;
        let challenge = v["challenge"].as_str().context("no challenge")?.to_string();
        let (certificate, proof) = self.who.prove(STANDARD.decode(&challenge)?).await?;
        let body = json!({ "certificate": STANDARD.encode(certificate), "proof": STANDARD.encode(proof), "challenge": challenge });
        let v: Value = self.http.post(format!("{}/v1/session", self.base)).json(&body).send().await?.error_for_status()?.json().await?;
        let t = v["token"].as_str().context("no token")?.to_string();
        *self.token.lock().unwrap_or_else(|e| e.into_inner()) = Some(t.clone());
        Ok(t)
    }

    /// Part of a file.
    pub async fn read(&self, hash: &str, at: u64, len: usize) -> Result<Vec<u8>> {
        let mut refused = None;
        for _ in 0..2 {
            let token = self.token(refused.as_deref()).await?;
            let ask = self.http.get(format!("{}/v1/files/{hash}", self.base)).bearer_auth(&token);
            let r = ask.header("range", format!("bytes={at}-{}", at + len as u64 - 1)).send().await?;
            match r.status().as_u16() {
                206 => return Ok(r.bytes().await?.to_vec()),
                // The whole file, from one that doesn't do parts.
                200 => {
                    let all = r.bytes().await?;
                    let from = (at as usize).min(all.len());
                    return Ok(all[from..(from + len).min(all.len())].to_vec());
                }
                401 => refused = Some(token),
                404 => bail!("the device that has this song hasn't sent it yet"),
                s => bail!("the Stream node answered {s}"),
            }
        }
        bail!("the Stream node doesn't let this device in")
    }
}

/// How long a phone leaves it to the Macs, which have the files and the wires: about 18 hours.
const PHONE_WAITS: i64 = 1 << 16;

impl StreamCore {
    /// Gives the account the songs and covers that are only on the old node, one at a time.
    pub(crate) async fn bring_over(&self) {
        let Some(old) = self.files.old.read().unwrap_or_else(|e| e.into_inner()).clone() else { return };
        if self.config.phone {
            let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_or(0, |d| d.as_secs() as i64);
            let since = self.lib.get("old_node.since").and_then(|t| t.parse::<i64>().ok()).unwrap_or_else(|| {
                self.lib.set("old_node.since", &now.to_string());
                now
            });
            if now - since < PHONE_WAITS || self.metered.load(std::sync::atomic::Ordering::Relaxed) {
                return;
            }
        }
        let covers = self.lib.read(|db| db.query("SELECT DISTINCT art FROM songs WHERE art IS NOT NULL", (), |r| r.get::<_, String>(0)));
        for hash in covers {
            if !self.nowhere(&hash).await {
                continue;
            }
            match old.read(&hash, 0, 1 << 24).await {
                Ok(bytes) if sha(&bytes) == hash => drop(self.lib.sync.add_bytes(bytes).await),
                Ok(_) => aza_rt::warn!("a cover on the old node is damaged"),
                Err(e) if e.is::<reqwest::Error>() => return,
                Err(_) => {}
            }
        }
        // What this device has of its own is given from where it is.
        let songs = self.lib.read(|db| {
            let sql = "SELECT t.hash, ifnull(t.rel, ''), ifnull(t.size, 0), ifnull(t.kept, '') FROM tracks t JOIN songs s ON s.id = t.hash WHERE t.path IS NULL";
            db.query(sql, (), |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?, r.get::<_, i64>(2)? as u64, r.get::<_, String>(3)?)))
        });
        let mut left = vec![];
        for s in songs {
            if s.2 > 0 && self.nowhere(&s.0).await {
                left.push(s);
            }
        }
        let mut bytes: u64 = left.iter().map(|s| s.2).sum();
        let mut count = left.len() as u32;
        for (hash, rel, size, kept) in left {
            *lock(&self.to_give) = (count, bytes);
            self.listener.files_changed();
            // Another device may have brought it meanwhile.
            if self.nowhere(&hash).await {
                let here = match self.files.kept(Some(&kept)) {
                    Some(p) => Ok(p),
                    None => self.files.take(&hash, &rel, size, Arc::new(|_| {})).await,
                };
                match here {
                    Ok(path) => {
                        let _ = self.lib.sync.add_file_at(&path).await;
                        // One at a time: this device's disk holds no more of them than it plays.
                        while self.lib.sync.outgoing().await.is_ok_and(|o| o.files > 0) {
                            if self.lib.sync.status().problem == Some(aza_sync::Error::Full.to_string()) {
                                return self.listener.files_changed();
                            }
                            tokio::time::sleep(std::time::Duration::from_millis(256)).await;
                        }
                    }
                    Err(e) if e.is::<crate::player::Unreachable>() => break,
                    // It isn't there either: only a device that has the file can give it.
                    Err(_) => {}
                }
            }
            (count, bytes) = (count - 1, bytes.saturating_sub(size));
        }
        *lock(&self.to_give) = (0, 0);
        self.listener.files_changed();
    }

    /// Neither here nor in the account.
    async fn nowhere(&self, hash: &str) -> bool {
        matches!(self.lib.sync.file(hash).await, Ok(aza_sync::FileState::Waiting))
    }
}

fn sha(bytes: &[u8]) -> String {
    use sha2::Digest;
    sha2::Sha256::digest(bytes).iter().map(|b| format!("{b:02x}")).collect()
}
