//! The Stream node of before (stream.aza.network), which held your files until your account did.
//! Only read, and only for files no updated device has given to the account yet. Goes with it.

use std::sync::{Arc, Mutex};

use anyhow::{Context, Result, bail};
use base64::Engine;
use base64::engine::general_purpose::STANDARD;
use serde_json::{Value, json};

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
