//! A whole list at hand, however long. Its beginning and its length are read at once, so a page has something
//! to show in its first frame, and any row can be read by its place when a throw gets there before the live
//! window does. These reads are for the main thread: each is a few rows by their keys.

use std::sync::{Arc, OnceLock};

use aza_store::rusqlite::types::Value;
use aza_store::rusqlite::{Row, params_from_iter};

use crate::api::PageFeed;
use crate::core::StreamCore;
use crate::library::{Library, item, track};
use crate::lists::{self, Listing};
use crate::types::*;

type Made<T> = aza_store::rusqlite::Result<T>;

struct Placed {
    lib: Arc<Library>,
    sql: String,
    count: (String, bool),
    values: Vec<Value>,
    /// Every row's key in order, once `learn` has read them.
    keys: OnceLock<Vec<String>>,
}

impl Placed {
    fn new(lib: &Arc<Library>, l: Listing) -> Placed {
        Placed { lib: lib.clone(), sql: l.ordered(), count: l.count(), values: l.values, keys: OnceLock::new() }
    }

    fn count(&self) -> u32 {
        if let Some(k) = self.keys.get() {
            return k.len() as u32;
        }
        let (sql, all) = self.count.clone();
        let values = if all { self.values.clone() } else { vec![] };
        self.lib.read(move |db| Ok(db.one(&sql, params_from_iter(&values), |r| r.get::<_, i64>(0))?.unwrap_or(0) as u32))
    }

    fn learn(&self) {
        let (sql, values) = (format!("SELECT key FROM ({})", self.sql), self.values.clone());
        let keys = self.lib.read(move |db| db.query(&sql, params_from_iter(&values), |r| r.get(0)));
        let _ = self.keys.set(keys);
    }

    /// The rows from `at` on, each with nothing where it has gone since.
    fn rows<T: Clone + Send + 'static>(&self, at: u32, count: u32, make: fn(&Row<'_>) -> Made<T>) -> Vec<Option<T>> {
        let mut values = self.values.clone();
        let Some(keys) = self.keys.get() else {
            let sql = format!("{} LIMIT {count} OFFSET {at}", self.sql);
            return self.lib.read(move |db| Ok(db.query(&sql, params_from_iter(&values), make)?.into_iter().map(Some).collect()));
        };
        let from = (at as usize).min(keys.len());
        let some = keys[from..(from + count as usize).min(keys.len())].to_vec();
        let marks: Vec<String> = some.iter().map(|k| (values.push(Value::Text(k.clone())), format!("?{}", values.len())).1).collect();
        let sql = format!("SELECT * FROM ({}) WHERE key IN ({})", self.sql, marks.join(", "));
        self.lib.read(move |db| {
            let found: std::collections::HashMap<String, T> =
                db.query(&sql, params_from_iter(&values), |r| Ok((r.get("key")?, make(r)?)))?.into_iter().collect();
            Ok(some.iter().map(|k| found.get(k).cloned()).collect())
        })
    }
}

/// A list of songs by their places.
#[derive(uniffi::Object)]
pub struct PlacedSongs(Placed);
/// A shelf of covers by their places.
#[derive(uniffi::Object)]
pub struct PlacedItems(Placed);
/// History by its places.
#[derive(uniffi::Object)]
pub struct PlacedPlays(Placed);

fn song(r: &Row<'_>) -> Made<SongRow> {
    Ok(SongRow { key: r.get(15)?, track: track(r)? })
}

#[uniffi::export(async_runtime = "tokio")]
impl PlacedSongs {
    pub fn count(&self) -> u32 {
        self.0.count()
    }
    /// Reads every row's key, off the main thread: from then on a row is as quick to read at the end as at the start.
    pub async fn learn(&self) {
        self.0.learn();
    }
    pub fn rows(&self, at: u32, count: u32) -> Vec<Option<SongRow>> {
        self.0.rows(at, count, song)
    }
}

#[uniffi::export(async_runtime = "tokio")]
impl PlacedItems {
    pub fn count(&self) -> u32 {
        self.0.count()
    }
    pub async fn learn(&self) {
        self.0.learn();
    }
    pub fn rows(&self, at: u32, count: u32) -> Vec<Option<Item>> {
        self.0.rows(at, count, item)
    }
}

#[uniffi::export(async_runtime = "tokio")]
impl PlacedPlays {
    pub fn count(&self) -> u32 {
        self.0.count()
    }
    pub async fn learn(&self) {
        self.0.learn();
    }
    pub fn rows(&self, at: u32, count: u32) -> Vec<Option<Play>> {
        self.0.rows(at, count, lists::play)
    }
}

#[uniffi::export(async_runtime = "tokio")]
impl StreamCore {
    pub fn placed_songs(&self, list: SongList, order: SongOrder) -> Arc<PlacedSongs> {
        Arc::new(PlacedSongs(Placed::new(&self.lib, lists::songs(&list, &order, &self.prefs()))))
    }
    pub fn placed_items(&self, shelf: Shelf, find: String) -> Arc<PlacedItems> {
        Arc::new(PlacedItems(Placed::new(&self.lib, lists::shelf(shelf, &find, &self.prefs()))))
    }
    pub fn placed_plays(&self) -> Arc<PlacedPlays> {
        Arc::new(PlacedPlays(Placed::new(&self.lib, lists::history(&self.device))))
    }
    /// A page as it's known here, at once.
    pub fn page_now(&self, id: String) -> Option<Page> {
        PageFeed::read(self, &id)
    }
    /// Home as it is, for the app's first frame.
    pub async fn home_now(&self) -> Home {
        let (me, prefs) = (self.device.clone(), self.prefs());
        self.lib.read(move |db| lists::home(db, &me, &prefs))
    }
    pub fn days_now(&self) -> Vec<HistoryDay> {
        crate::api::days(&self.lib)
    }
}
