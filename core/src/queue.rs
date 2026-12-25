//! What plays, in what order: the album or playlist, with songs added by Play Next and Play Later
//! right after the current one, and autoplay's at the end.

use std::sync::Arc;

use rand::seq::SliceRandom;

use crate::types::{QueueEntry, QueueSnapshot, Track};

#[derive(Clone, Debug)]
pub struct Entry {
    pub key: u64,
    pub track: Arc<Track>,
    /// Added by Play Next or Play Later.
    pub user: bool,
    /// Its place in the album or playlist, unshuffled; `NOWHERE` for added songs.
    pub order: u32,
    pub autoplay: bool,
}

const NOWHERE: u32 = u32::MAX;
/// Upcoming songs shown of the album or playlist.
const SHOWN: usize = 512;

#[derive(Default)]
pub struct Queue {
    pub entries: Vec<Entry>,
    pub current: usize,
    pub shuffle: bool,
    /// The current song again, for good.
    pub repeat: bool,
    pub context_title: Option<String>,
    pub context_id: Option<String>,
    next_key: u64,
    /// Rises whenever anything above but `current` changes.
    pub version: u64,
}

/// The queue as it's kept: the songs by ID, which the library knows.
#[derive(Clone, Debug, Default, PartialEq, serde::Serialize, serde::Deserialize)]
pub struct Saved {
    pub ids: Vec<String>,
    pub order: Vec<u32>,
    /// Places of added songs and of autoplay's.
    pub user: Vec<u32>,
    pub autoplay: Vec<u32>,
    pub shuffle: bool,
    pub repeat: bool,
    pub context_title: Option<String>,
    pub context_id: Option<String>,
}

impl Queue {
    fn entry(&mut self, track: Arc<Track>, order: u32, user: bool, autoplay: bool) -> Entry {
        self.next_key += 1;
        Entry { key: self.next_key, track, user, order, autoplay }
    }

    pub fn save(&self) -> Saved {
        let at = |f: fn(&Entry) -> bool| self.entries.iter().enumerate().filter(|(_, e)| f(e)).map(|(i, _)| i as u32).collect();
        Saved {
            ids: self.entries.iter().map(|e| e.track.id.clone()).collect(),
            order: self.entries.iter().map(|e| e.order).collect(),
            user: at(|e| e.user),
            autoplay: at(|e| e.autoplay),
            shuffle: self.shuffle,
            repeat: self.repeat,
            context_title: self.context_title.clone(),
            context_id: self.context_id.clone(),
        }
    }

    /// `track` finds a song by its ID: one that's gone is left out.
    pub fn restore(&mut self, saved: Saved, current: usize, track: impl Fn(&str) -> Option<Arc<Track>>) {
        let (mut entries, mut now) = (vec![], 0);
        for (i, id) in saved.ids.iter().enumerate() {
            if i == current {
                now = entries.len();
            }
            if let Some(t) = track(id) {
                let n = i as u32;
                let e = self.entry(
                    t,
                    saved.order.get(i).copied().unwrap_or(n),
                    saved.user.binary_search(&n).is_ok(),
                    saved.autoplay.binary_search(&n).is_ok(),
                );
                entries.push(e);
            }
        }
        self.current = now.min(entries.len().saturating_sub(1));
        self.entries = entries;
        (self.shuffle, self.repeat) = (saved.shuffle, saved.repeat);
        (self.context_title, self.context_id) = (saved.context_title, saved.context_id);
        self.version += 1;
    }

    pub fn set(&mut self, tracks: Vec<Arc<Track>>, start: usize, title: Option<String>, id: Option<String>, shuffle: bool) {
        self.entries = tracks.into_iter().enumerate().map(|(i, t)| self.entry(t, i as u32, false, false)).collect();
        self.current = start.min(self.entries.len().saturating_sub(1));
        (self.context_title, self.context_id, self.shuffle) = (title, id, shuffle);
        if shuffle && self.entries.len() > 1 {
            // The song picked first, then the rest in any order.
            self.entries.swap(0, self.current);
            self.current = 0;
            self.entries[1..].shuffle(&mut rand::rng());
        }
        self.version += 1;
    }

    pub fn current(&self) -> Option<&Entry> {
        self.entries.get(self.current)
    }

    pub fn index_of(&self, key: u64) -> Option<usize> {
        // Nearly always the current one or the next.
        let near = self.current..(self.current + 2).min(self.entries.len());
        near.clone().find(|i| self.entries[*i].key == key).or_else(|| self.entries.iter().position(|e| e.key == key))
    }

    /// What plays after `i` by itself.
    pub fn after(&self, i: usize) -> Option<usize> {
        if self.repeat {
            return (i < self.entries.len()).then_some(i);
        }
        (i + 1 < self.entries.len()).then_some(i + 1)
    }

    /// Where Next goes: on, whatever repeats; from the last song of a repeating queue, to the top.
    pub fn skip(&self) -> Option<usize> {
        if self.current + 1 < self.entries.len() {
            return Some(self.current + 1);
        }
        (self.repeat && !self.entries.is_empty()).then_some(0)
    }

    /// The end of the added songs after the current one.
    fn added_end(&self) -> usize {
        let from = (self.current + 1).min(self.entries.len());
        from + self.entries[from..].iter().take_while(|e| e.user).count()
    }

    pub fn play_next(&mut self, tracks: Vec<Arc<Track>>) {
        self.add(tracks, (self.current + 1).min(self.entries.len()));
    }

    pub fn play_later(&mut self, tracks: Vec<Arc<Track>>) {
        self.add(tracks, self.added_end());
    }

    fn add(&mut self, tracks: Vec<Arc<Track>>, at: usize) {
        let new: Vec<Entry> = tracks.into_iter().map(|t| self.entry(t, NOWHERE, true, false)).collect();
        self.entries.splice(at..at, new);
        self.version += 1;
    }

    pub fn remaining(&self) -> usize {
        self.entries.len().saturating_sub(self.current + 1)
    }

    pub fn add_autoplay(&mut self, tracks: Vec<Arc<Track>>) {
        let from = self.entries.iter().map(|e| e.order).filter(|o| *o != NOWHERE).max().map_or(0, |o| o + 1);
        for (i, t) in tracks.into_iter().enumerate() {
            let e = self.entry(t, from + i as u32, false, true);
            self.entries.push(e);
        }
        self.version += 1;
    }

    /// Takes an entry out; the current one stays.
    pub fn remove(&mut self, keys: &[u64]) {
        let now = self.current().map(|e| e.key);
        self.entries.retain(|e| Some(e.key) == now || !keys.contains(&e.key));
        self.current = self.entries.iter().position(|e| Some(e.key) == now).unwrap_or(0);
        self.version += 1;
    }

    /// Clears the songs added.
    pub fn clear_added(&mut self) {
        let (from, to) = ((self.current + 1).min(self.entries.len()), self.added_end());
        self.entries.drain(from..to);
        self.version += 1;
    }

    /// Moves an upcoming entry to before another, or to the end. Dropped among the added songs it
    /// becomes one of them, and among the rest it stops being one.
    pub fn move_to(&mut self, key: u64, before: Option<u64>) {
        let Some(from) = self.index_of(key).filter(|i| *i > self.current) else { return };
        let mut e = self.entries.remove(from);
        let to = before.and_then(|b| self.index_of(b)).map_or(self.entries.len(), |i| i.max(self.current + 1));
        // The bounds of the added block, with this one out of it.
        let end = self.added_end();
        e.user = to < end || (to == end && e.user);
        self.entries.insert(to, e);
        self.version += 1;
    }

    pub fn set_shuffle(&mut self, on: bool) {
        if on == self.shuffle {
            return;
        }
        self.shuffle = on;
        self.version += 1;
        let start = self.added_end();
        if start >= self.entries.len() {
            return;
        }
        if on {
            self.entries[start..].shuffle(&mut rand::rng());
            return;
        }
        // What's left, from where the current song is in the original order.
        let now = self.entries[self.current].order;
        self.entries[start..].sort_by_key(|e| e.order);
        if now != NOWHERE {
            let tail = self.entries.split_off(start);
            self.entries.extend(tail.into_iter().filter(|e| e.order > now));
        }
    }

    pub fn snapshot(&self) -> QueueSnapshot {
        let mut s = QueueSnapshot { context_title: self.context_title.clone(), ..Default::default() };
        let from = (self.current + 1).min(self.entries.len());
        let end = self.added_end();
        let shown = |e: &Entry| QueueEntry { key: e.key, track: (*e.track).clone() };
        s.up_next = self.entries[from..end].iter().map(shown).collect();
        s.context = self.entries[end..].iter().filter(|e| !e.autoplay).take(SHOWN).map(shown).collect();
        s.autoplay = self.entries[end..].iter().filter(|e| e.autoplay).take(SHOWN).map(shown).collect();
        s
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use crate::types::Source;

    pub(crate) fn song(id: &str) -> Arc<Track> {
        Arc::new(Track {
            id: id.into(),
            source: Source::Local,
            title: id.into(),
            artist: String::new(),
            artist_id: None,
            artists: vec![],
            album: String::new(),
            album_id: None,
            art: None,
            duration_ms: 1000,
            track_number: 0,
            disc_number: 0,
            downloaded: false,
            quality: String::new(),
            remote: false,
        })
    }

    fn songs(ids: &str) -> Vec<Arc<Track>> {
        ids.split_whitespace().map(song).collect()
    }

    fn ids(q: &Queue) -> String {
        q.entries.iter().map(|e| e.track.id.as_str()).collect::<Vec<_>>().join(" ")
    }

    fn of(ids: &str) -> Queue {
        let mut q = Queue::default();
        q.set(songs(ids), 0, None, None, false);
        q
    }

    #[test]
    fn added_songs_sit_between_this_song_and_the_rest() {
        let mut q = of("a b c");
        q.play_later(songs("x"));
        q.play_next(songs("n m"));
        q.play_later(songs("y"));
        assert_eq!(ids(&q), "a n m x y b c");
        let s = q.snapshot();
        assert_eq!((s.up_next.len(), s.context.len()), (4, 2));
        q.clear_added();
        assert_eq!(ids(&q), "a b c");
    }

    #[test]
    fn moving_a_song_keeps_the_groups_whole() {
        let mut q = of("a b c d");
        q.play_next(songs("n m"));
        let key = |q: &Queue, id: &str| q.entries.iter().find(|e| e.track.id == id).unwrap().key;
        // From the album in among the added.
        q.move_to(key(&q, "c"), Some(key(&q, "m")));
        assert_eq!(ids(&q), "a n c m b d");
        assert_eq!(q.snapshot().up_next.len(), 3);
        // And an added one out to the end.
        q.move_to(key(&q, "n"), None);
        assert_eq!(ids(&q), "a c m b d n");
        assert_eq!(q.snapshot().up_next.len(), 2);
        assert_eq!(q.snapshot().context.len(), 3);
        // What played already stays.
        q.move_to(key(&q, "a"), None);
        assert_eq!(ids(&q), "a c m b d n");
    }

    #[test]
    fn shuffle_starts_with_the_song_picked_and_goes_back_in_order() {
        let mut q = Queue::default();
        q.set(songs("a b c d e f"), 2, None, None, true);
        assert_eq!((q.current, q.entries[0].track.id.as_str(), q.entries.len()), (0, "c", 6));
        q.set_shuffle(false);
        assert_eq!(ids(&q), "c d e f");
    }

    #[test]
    fn repeat_is_this_song_and_next_still_goes_on() {
        let mut q = of("a b");
        q.repeat = true;
        assert_eq!((q.after(0), q.skip()), (Some(0), Some(1)));
        q.current = 1;
        assert_eq!((q.after(1), q.skip()), (Some(1), Some(0)));
        q.repeat = false;
        assert_eq!((q.after(1), q.skip()), (None, None));
    }

    #[test]
    fn it_comes_back_as_it_was_without_songs_that_are_gone() {
        let mut q = of("a b c d");
        q.play_next(songs("n"));
        q.current = 3;
        q.add_autoplay(songs("z"));
        q.repeat = true;
        let saved: Saved = serde_json::from_str(&serde_json::to_string(&q.save()).unwrap()).unwrap();
        let mut back = Queue::default();
        back.restore(saved.clone(), 3, |id| (id != "b").then(|| song(id)));
        assert_eq!((ids(&back).as_str(), back.current, back.repeat), ("a n c d z", 2, true));
        assert!(back.entries[1].user && back.entries[4].autoplay);
        assert_eq!(back.entries[4].order, q.entries[5].order);
    }

    #[test]
    fn taking_songs_out_leaves_the_current_one() {
        let mut q = of("a b c d");
        q.current = 2;
        let keys: Vec<u64> = q.entries.iter().map(|e| e.key).collect();
        q.remove(&keys[..3]);
        assert_eq!((ids(&q).as_str(), q.current), ("c d", 0));
    }
}
