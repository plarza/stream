//! Signing in to Spotify, the same on iPhone and Mac. One call does whatever is still missing:
//! approval of your own Spotify app for the library and search, then approval of Spotify's desktop
//! client for playback, whose credentials are kept so that later launches need no browser. Every
//! failure ends as a sentence and a retry.

use std::sync::Arc;
use std::sync::atomic::Ordering;
use std::time::Duration;

use crate::core::{SPOTIFY_PLAYBACK, SPOTIFY_WEB, StreamCore, held, lock, put};
use crate::spotify::api::WebApi;
use crate::spotify::auth::{self, Tokens};
use crate::spotify::{Login, Refusal};
use crate::types::*;

impl StreamCore {
    pub(crate) fn tell_account(&self) {
        self.listener.account_changed(lock(&self.account).clone());
    }

    fn step(&self, step: SignInStep) {
        lock(&self.account).sign_in = step;
        self.tell_account();
    }

    /// Runs the steps still missing. Another call takes over from this one.
    pub(crate) async fn sign_in_spotify(self: &Arc<Self>) -> Result<(), CoreError> {
        let me = self.clone();
        let task = self.rt.spawn(async move { me.steps().await });
        if let Some(old) = lock(&self.sign_in).replace(task.abort_handle()) {
            old.abort();
        }
        let message = match task.await {
            Ok(Ok(())) => {
                self.step(SignInStep::Idle);
                return Ok(());
            }
            Ok(Err(m)) => m,
            // Cancelled, or replaced by a newer one that has the state now.
            Err(e) if e.is_cancelled() => return Ok(()),
            Err(e) => e.to_string(),
        };
        self.step(SignInStep::Failed { message: message.clone() });
        Err(CoreError::Failed { message })
    }

    /// The browser sheet was closed: stops waiting on it, which frees its port.
    pub(crate) fn cancel_spotify(&self) {
        if let Some(t) = lock(&self.sign_in).take() {
            t.abort();
        }
        self.step(SignInStep::Idle);
    }

    async fn steps(self: &Arc<Self>) -> Result<(), String> {
        let id = lock(&self.account).spotify_client_id.clone().ok_or("Enter your Spotify app's Client ID first.")?;
        if held(&self.web).is_none() {
            self.step(SignInStep::Approving { step: 1 });
            let tokens = self.approve(&id, auth::WEB_PORT, auth::WEB_SCOPES).await?;
            self.listener.set_secret(SPOTIFY_WEB.into(), serde_json::to_string(&tokens).ok());
            self.use_web(id, tokens);
            self.who().await.map_err(|e| format!("Spotify signed you in but didn't answer for the account ({e})."))?;
            // The library needs only this: it comes while playback is approved, and whether or not it is.
            let me = self.clone();
            self.rt.spawn(async move { drop(me.fetch_library(true).await) });
        }
        if held(&self.session).is_none() {
            let mut connected = false;
            if let Some(saved) = self.listener.secret(SPOTIFY_PLAYBACK.into()) {
                self.step(SignInStep::Connecting);
                match self.connect_playback(Login::Saved(saved)).await {
                    Ok(()) => connected = true,
                    Err(Refusal::Credentials) => self.listener.set_secret(SPOTIFY_PLAYBACK.into(), None),
                    Err(other) => return Err(other.message()),
                }
            }
            if !connected {
                self.step(SignInStep::Approving { step: 2 });
                let grant = self.approve(auth::PLAYBACK_CLIENT_ID, auth::PLAYBACK_PORT, auth::PLAYBACK_SCOPES).await?;
                self.step(SignInStep::Connecting);
                self.connect_playback(Login::Token(grant.access_token)).await.map_err(|r| r.message())?;
            }
        }
        Ok(())
    }

    async fn approve(&self, client: &str, port: u16, scopes: &[&str]) -> Result<Tokens, String> {
        let listener = self.listener.clone();
        auth::authorize(&self.http, &self.endpoints, client, port, scopes, |u| listener.open_url(u)).await.map_err(|e| format!("{e:#}"))
    }

    /// A few tries, for trouble with the network.
    async fn connect_playback(self: &Arc<Self>, login: Login) -> Result<(), Refusal> {
        let mut last = Refusal::Unreachable(String::new());
        for again in 0..3 {
            if again > 0 {
                tokio::time::sleep(Duration::from_secs(1 << again)).await;
            }
            match self.connect.connect(login.clone(), self.device.clone()).await {
                Ok((session, saved)) => {
                    self.listener.set_secret(SPOTIFY_PLAYBACK.into(), Some(saved));
                    put(&self.session, Some(session));
                    lock(&self.account).spotify_playback = true;
                    self.tell_account();
                    self.download_added.notify_one();
                    return Ok(());
                }
                Err(e @ Refusal::Unreachable(_)) => last = e,
                Err(e) => return Err(e),
            }
        }
        Err(last)
    }

    /// Makes a session from the credentials kept, when there is none or its connection broke.
    pub(crate) fn reconnect(self: &Arc<Self>) {
        if !self.prefs().is_on(Service::Spotify) || held(&self.session).is_some_and(|s| s.is_live()) {
            return;
        }
        let busy = lock(&self.sign_in).as_ref().is_some_and(|t| !t.is_finished());
        let saved = self.listener.secret(SPOTIFY_PLAYBACK.into());
        let Some(saved) = saved.filter(|_| !busy) else { return };
        if self.reconnecting.swap(true, Ordering::AcqRel) {
            return;
        }
        // Another connected between the first look and this turn: that session is the one.
        if held(&self.session).is_some_and(|s| s.is_live()) {
            self.reconnecting.store(false, Ordering::Release);
            return;
        }
        put(&self.session, None);
        let me = self.clone();
        self.rt.spawn(async move {
            match me.connect_playback(Login::Saved(saved)).await {
                Ok(()) => {}
                Err(Refusal::Credentials) => {
                    me.listener.set_secret(SPOTIFY_PLAYBACK.into(), None);
                    lock(&me.account).spotify_playback = false;
                }
                Err(_) => aza_rt::warn!("Spotify's playback didn't connect"),
            }
            me.reconnecting.store(false, Ordering::Release);
            me.tell_account();
        });
    }

    /// At launch: Spotify as it was left.
    pub(crate) fn restore_accounts(self: &Arc<Self>) {
        let id = lock(&self.account).spotify_client_id.clone();
        let tokens = self.listener.secret(SPOTIFY_WEB.into()).and_then(|s| serde_json::from_str::<Tokens>(&s).ok());
        if let (Some(id), Some(tokens)) = (id, tokens) {
            self.use_web(id, tokens);
        }
        self.reconnect();
        self.scrobble();
        let me = self.clone();
        self.rt.spawn(async move {
            if held(&me.web).is_some() {
                let _ = me.who().await;
                me.tell_account();
            }
            let _ = me.fetch_library(false).await;
        });
    }

    fn use_web(&self, id: String, tokens: Tokens) {
        let listener = self.listener.clone();
        let keep = Arc::new(move |t: &Tokens| listener.set_secret(SPOTIFY_WEB.into(), serde_json::to_string(t).ok()));
        put(&self.web, Some(Arc::new(WebApi::new(self.http.clone(), self.endpoints.clone(), id, tokens, keep))));
        lock(&self.account).spotify_web = true;
    }

    async fn who(&self) -> anyhow::Result<()> {
        let web = held(&self.web).ok_or(CoreError::NotSignedIn)?;
        let me = web.me().await?;
        {
            let mut a = lock(&self.account);
            a.spotify_user = me["display_name"].as_str().or(me["id"].as_str()).map(str::to_string);
            a.spotify_premium = me["product"].as_str() == Some("premium");
        }
        self.tell_account();
        Ok(())
    }

    pub(crate) fn sign_out_spotify(&self) {
        put(&self.web, None);
        put(&self.session, None);
        self.listener.set_secret(SPOTIFY_WEB.into(), None);
        self.listener.set_secret(SPOTIFY_PLAYBACK.into(), None);
        {
            let mut a = lock(&self.account);
            (a.spotify_web, a.spotify_playback, a.spotify_premium) = (false, false, false);
            (a.spotify_user, a.sign_in) = (None, SignInStep::Idle);
        }
        self.tell_account();
    }

    /// Opens Last.fm's approval page and waits up to five minutes for it.
    pub(crate) async fn sign_in_lastfm(self: &Arc<Self>) -> Result<(), CoreError> {
        let lf = held(&self.lastfm).ok_or_else(|| failed("Add a Last.fm API key first"))?;
        let (token, url) = lf.begin_auth().await?;
        self.listener.open_url(url);
        for _ in 0..100 {
            tokio::time::sleep(Duration::from_secs(3)).await;
            if let Ok((key, name)) = lf.finish_auth(&token).await {
                self.change_settings(vec![("lastfm".into(), Some(serde_json::json!({ "key": key, "name": name })))]);
                return Ok(());
            }
        }
        Err(failed("Last.fm approval timed out"))
    }

    /// With the web player's token, from signing in on soundcloud.com.
    pub(crate) async fn sign_in_soundcloud(self: &Arc<Self>, token: String) -> Result<(), CoreError> {
        let token = token.trim().to_string();
        self.soundcloud.set_token(Some(token.clone()));
        let who = match self.soundcloud.me().await {
            Ok(v) => v["username"].as_str().map(str::to_string),
            Err(e) => {
                self.soundcloud.set_token(None);
                return Err(e.into());
            }
        };
        self.change_settings(vec![("soundcloud".into(), Some(serde_json::json!({ "token": token, "name": who })))]);
        let me = self.clone();
        self.rt.spawn(async move { drop(me.soundcloud.refresh_library().await) });
        Ok(())
    }
}
