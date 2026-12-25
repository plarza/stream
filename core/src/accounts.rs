//! Whose library this is. Each aza account has one of its own on this device: signing in with another starts
//! afresh, and the first one's is still there for whoever signs in with it again.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use crate::core::StreamCore;
use crate::library::Library;

/// What belongs to the device, not to an account, and goes along into a new library.
const DEVICE: [&str; 3] = ["device.id", "folders", "downloads.folder"];

/// `accounts.json`, beside the libraries.
#[derive(Default, serde::Serialize, serde::Deserialize)]
#[serde(default)]
struct Accounts {
    /// The library in use; empty for the first, which was there before any account.
    now: String,
    /// Each account's, by its identity.
    names: BTreeMap<String, String>,
    /// For a library that's about to be made.
    device: BTreeMap<String, String>,
}

fn read(data: &Path) -> Accounts {
    std::fs::read(data.join("accounts.json")).ok().and_then(|b| serde_json::from_slice(&b).ok()).unwrap_or_default()
}

fn write(data: &Path, a: &Accounts) -> anyhow::Result<()> {
    // Whole or not at all: this says which library is his.
    let (new, to) = (data.join("accounts.new"), data.join("accounts.json"));
    std::fs::write(&new, serde_json::to_vec(a)?)?;
    Ok(std::fs::rename(new, to)?)
}

/// The library in use: its database and its files.
pub fn place(data: &Path) -> (PathBuf, PathBuf) {
    match read(data).now.as_str() {
        "" => (data.join("stream.db"), data.join("files")),
        n => (data.join(format!("stream-{n}.db")), data.join(format!("files-{n}"))),
    }
}

/// Gives a library that was just made for an account what the device keeps, and leaves the old app's data to the first.
pub fn begin(data: &Path, lib: &Library) {
    let a = read(data);
    if a.now.is_empty() || lib.get("imported").is_some() {
        return;
    }
    a.device.iter().for_each(|(k, v)| lib.set(k, v));
    lib.set("imported", "1");
}

impl StreamCore {
    /// Whether this library is `identity`'s, or becomes it. False when it's another account's: then the next one
    /// opened is `identity`'s own.
    pub fn is_for(&self, identity: &str) -> anyhow::Result<bool> {
        let data = Path::new(&self.config.data);
        let mut a = read(data);
        match self.lib.get("account") {
            Some(whose) if whose != identity => {
                a.now = a.names.get(identity).cloned().unwrap_or_else(|| identity.chars().filter(char::is_ascii_alphanumeric).take(16).collect());
                a.names.insert(identity.into(), a.now.clone());
                a.device = DEVICE.iter().filter_map(|k| Some(((*k).into(), self.lib.get(k)?))).collect();
                write(data, &a)?;
                Ok(false)
            }
            Some(_) => Ok(true),
            None => {
                self.lib.set("account", identity);
                a.names.insert(identity.into(), a.now.clone());
                write(data, &a)?;
                Ok(true)
            }
        }
    }

    /// Signed out: songs that are only in the account aren't shown any more, and their downloads go. They're back
    /// with the next sign-in. What this device has of its own stays, and so do pins, playlists and settings.
    pub(crate) fn put_away(&self) {
        // Never signed in, or put away already.
        if self.lib.get("account").is_none() || self.lib.get("put_away").as_deref() == Some("1") {
            return;
        }
        let kept = self.lib.write(|tx| {
            let kept = tx.query("SELECT kept FROM tracks WHERE source = 0 AND path IS NULL AND kept > ''", (), |r| r.get::<_, String>(0))?;
            tx.run("DELETE FROM tracks WHERE source = 0 AND path IS NULL", ())?;
            tx.run("DELETE FROM albums WHERE source = 0 AND id NOT IN (SELECT album_id FROM tracks WHERE album_id IS NOT NULL)", ())?;
            tx.run("DELETE FROM artists WHERE source = 0 AND id NOT IN (SELECT artist_id FROM tracks WHERE artist_id IS NOT NULL)
                AND id NOT IN (SELECT artist_id FROM albums WHERE artist_id IS NOT NULL)", ())?;
            Ok(kept)
        });
        kept.iter().for_each(|k| self.files.drop_kept(k));
        self.lib.set("put_away", "1");
        self.listener.files_changed();
    }

    /// Signed in again: they're shown again.
    pub(crate) fn bring_back(&self) {
        if self.lib.get("put_away").as_deref() == Some("1") {
            self.lib.write(|tx| tx.run("INSERT OR IGNORE INTO arrived SELECT id FROM songs", ()));
            self.lib.set("put_away", "");
        }
    }
}
