//! One ranked list from every service, each song once. Each service ranks its own results its
//! own way (and Spotify's Web API matches loosely, so it fills ten rows even when nothing it has
//! is what you typed), so search ranks every result the same way.
//!
//! The ranking is Meilisearch's: rules applied one after another, each only ordering what the
//! one before it left tied. Then the most trusted service with a copy (your library, then
//! Spotify, then SoundCloud), then reciprocal rank fusion (Cormack, Clarke and Büttcher, 2009)
//! of the services' own orders settles the rest. One song on several services is one result,
//! its ranks summed as the paper does: what several services agree on comes before what only
//! one of them has.
//!
//! 1. **Words**: how many of the words you typed it has (the last one may be unfinished).
//! 2. **Typo**: fewer typos. One is allowed in a word of 5 letters, two from 9.
//! 3. **Proximity**: your words next to each other and in order, as you typed them.
//! 4. **Attribute**: more of them in its name than in who it's by.
//! 5. **Exactness**: words typed in full, then a name that's nothing but what you typed.
//!
//! A song SoundCloud has shows as Spotify's copy when Spotify has it too, even one Spotify's
//! own ten results left out: a release with an ISRC is looked for there by it.

use std::cmp::Reverse;
use std::collections::{HashMap, HashSet};
use std::time::Duration;

use crate::matching::{self, Prepared, Tags};
use crate::spotify::api::{self, WebApi};
use crate::*;

/// The labels in front of a result's subtitle ("Song · …"), which aren't part of its name.
const LABELS: &[&str] = &["Song", "Album", "Single", "EP", "Playlist", "Podcast", "Artist", "Compilation"];

/// Words a name can have beyond what you typed and still be only what you typed.
const NOISE: &[&str] = &["the", "a", "an", "and", "original", "mix", "version", "radio", "edit", "remastered", "remaster", "feat", "ft", "official", "audio", "video"];

/// Reciprocal rank fusion's constant, from the paper.
const RRF_K: f32 = 60.0;

/// SoundCloud releases looked for on Spotify by ISRC per search, at most; the rest wait for
/// the next search, by when the first are known.
const LOOKUPS: usize = 8;

/// `lists` in order of trust (your library first, then the services): every result once,
/// best match first, each as its copies (`same` says which items are one song), in the
/// order they were found.
pub fn rank(query: &str, lists: Vec<Vec<Item>>, same: impl Fn(&Item, &Item) -> bool) -> Vec<Vec<Item>> {
    struct Found {
        rules: Rules,
        /// The most trusted list it's in: lists come in order, so the first.
        trust: usize,
        fused: f32,
        lists: HashSet<usize>,
        copies: Vec<Item>,
    }
    let asked = query_words(query);
    let mut seen = HashSet::new();
    let mut found: Vec<Found> = Vec::new();
    for (trust, list) in lists.into_iter().enumerate() {
        for (at, item) in list.into_iter().enumerate() {
            if !seen.insert(item.id.clone()) {
                continue;
            }
            let rules = rules(&asked, &item);
            let fused = 1.0 / (RRF_K + at as f32 + 1.0);
            match found.iter_mut().find(|f| f.copies.iter().any(|c| same(c, &item))) {
                Some(f) => {
                    // Each list counts once, at its best rank.
                    if f.lists.insert(trust) {
                        f.fused += fused;
                    }
                    f.rules = f.rules.clone().max(rules);
                    f.copies.push(item);
                }
                None => found.push(Found { rules, trust, fused, lists: HashSet::from([trust]), copies: vec![item] }),
            }
        }
    }
    // Stable: what was found first stays first when all else ties.
    found.sort_by(|a, b| b.rules.cmp(&a.rules).then(a.trust.cmp(&b.trust)).then(b.fused.total_cmp(&a.fused)));
    found.into_iter().map(|f| f.copies).collect()
}

/// The songs among search results, read once to tell which are the same song.
#[derive(Default)]
struct Songs(HashMap<String, (Track, Prepared)>);

impl Songs {
    fn add(&mut self, db: &db::Db, t: Track) {
        let read = Prepared::new(&Tags::of(&t, db.isrc(&t.id)));
        self.0.insert(t.id.clone(), (t, read));
    }

    fn get(&self, id: &str) -> Option<&(Track, Prepared)> {
        self.0.get(id)
    }

    fn same(&self, a: &Item, b: &Item) -> bool {
        match (self.get(&a.id), self.get(&b.id)) {
            (Some((_, a)), Some((_, b))) => a.score(b) >= matching::SAME,
            _ => false,
        }
    }

    /// The copy to show: your files and Spotify before SoundCloud (see [`matching::rank`]).
    fn best(&self, copies: Vec<Item>) -> Option<Item> {
        copies.into_iter().min_by_key(|c| self.get(&c.id).map(|(t, _)| matching::rank(t)))
    }
}

/// A song as a search result: "Song · Neon Coast".
fn song_item(t: &Track) -> Item {
    Item { subtitle: format!("Song · {}", t.artist), ..t.as_item() }
}

impl StreamCore {
    /// What's stored here that matches, from the services that are on, unranked.
    pub(crate) fn library_hits(&self, query: &str, filter: SearchFilter) -> Vec<Item> {
        let on = self.settings();
        // Your playlists' copies on Spotify and SoundCloud are the playlists themselves.
        let copies = playlists::copy_ids(self);
        let q = query.trim().to_lowercase();
        let own = if matches!(filter, SearchFilter::All | SearchFilter::Playlists) && !q.is_empty() {
            self.own_playlists().into_iter().filter(|p| p.title.to_lowercase().contains(&q)).collect()
        } else {
            vec![]
        };
        own.into_iter()
            .chain(self.db.search(query, filter, 40))
            .filter(|i| on.is_on(Service::of(i.source)) && !copies.contains(&i.id))
            .collect()
    }

    /// Every service that's on, each song once, best match first.
    pub(crate) async fn search_everywhere(&self, q: &str, filter: SearchFilter) -> SearchResults {
        let on = self.settings();
        let library = self.library_hits(q, filter);
        let web = self.web.read().clone().filter(|_| on.is_on(Service::Spotify));
        let (spotify, soundcloud) = tokio::join!(
            async {
                match &web {
                    Some(web) => Some(self.search_spotify(web, q, filter).await),
                    None if on.is_on(Service::Spotify) => Some(Err(anyhow::Error::new(CoreError::NotSignedIn))),
                    None => None,
                }
            },
            async { if on.is_on(Service::SoundCloud) { Some(self.soundcloud.search(q, filter).await) } else { None } },
        );
        let mut problems = Vec::new();
        let copies = playlists::copy_ids(self);
        let mut list = |service: Service, found: Option<anyhow::Result<Vec<Item>>>| match found {
            Some(Ok(mut items)) => {
                items.retain(|i| !copies.contains(&i.id));
                items
            }
            Some(Err(e)) => {
                let message = match e.downcast_ref::<CoreError>() {
                    Some(CoreError::NotSignedIn) => "Connect Spotify to search it too".into(),
                    _ => format!("{e:#}"),
                };
                problems.push(ServiceProblem { service, message });
                vec![]
            }
            None => vec![],
        };
        let mut spotify = list(Service::Spotify, spotify);
        let soundcloud = list(Service::SoundCloud, soundcloud);

        let mut songs = Songs::default();
        for i in library.iter().chain(&spotify).chain(&soundcloud).filter(|i| i.kind == ItemKind::Track) {
            if let Some(t) = self.db.track(&i.id) {
                songs.add(&self.db, t);
            }
        }
        // SoundCloud's songs that nothing else found: Spotify may have them all the same.
        if let Some(web) = &web {
            let lone: Vec<&Item> = soundcloud
                .iter()
                .filter(|s| songs.get(&s.id).is_some() && !library.iter().chain(&spotify).any(|o| songs.same(o, s)))
                .collect();
            let found = self.spotify_copies(web, &lone, &songs).await;
            for t in found {
                spotify.push(song_item(&t));
                songs.add(&self.db, t);
            }
        }
        let ranked = rank(q, vec![library, spotify, soundcloud], |a, b| songs.same(a, b));
        let items = ranked.into_iter().filter_map(|copies| songs.best(copies)).collect();
        SearchResults { items, problems }
    }

    /// Spotify's copies of these SoundCloud songs, where it has them: from what's been seen
    /// before, by ISRC or by title, else asked for by ISRC.
    async fn spotify_copies(&self, web: &WebApi, lone: &[&Item], songs: &Songs) -> Vec<Track> {
        let mut found = Vec::new();
        let mut ask = Vec::new();
        for item in lone {
            let Some((sc, read)) = songs.get(&item.id) else { continue };
            let isrc = self.db.isrc(&sc.id);
            let seen = isrc.as_deref().and_then(|i| self.db.spotify_track_with_isrc(i)).or_else(|| {
                let after_dash = sc.title.split_once(" - ").map(|(_, t)| t);
                [Some(sc.title.as_str()), after_dash]
                    .into_iter()
                    .flatten()
                    .flat_map(|title| self.db.tracks_titled(title, 10))
                    .filter(|t| t.source == Source::Spotify)
                    .find(|t| read.score(&Prepared::new(&Tags::of(t, None))) >= matching::SAME)
            });
            match (seen, isrc) {
                (Some(t), _) => found.push(t),
                (None, Some(isrc)) if ask.len() < LOOKUPS && !self.spotify_misses.lock().contains(&isrc) => ask.push((isrc, read)),
                _ => {}
            }
        }
        let asked = futures_util::future::join_all(ask.into_iter().map(|(isrc, read)| async move {
            let found = tokio::time::timeout(Duration::from_secs(3), self.spotify_by_isrc(web, &isrc, read)).await;
            (isrc, found)
        }))
        .await;
        for (isrc, result) in asked {
            match result {
                Ok(Ok(Some(t))) => found.push(t),
                Ok(Ok(None)) => drop(self.spotify_misses.lock().insert(isrc)),
                // Unknown, not missing: asked again next time.
                _ => {}
            }
        }
        found
    }

    /// Spotify's song with this ISRC, if it's the song `want` (Spotify's search filter is loose).
    async fn spotify_by_isrc(&self, web: &WebApi, isrc: &str, want: &Prepared) -> anyhow::Result<Option<Track>> {
        let v = web.get("/search", &[("q", format!("isrc:{isrc}")), ("type", "track".into()), ("limit", "3".into())]).await?;
        let row = v["tracks"]["items"]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(|t| api::track_row(t, None))
            .find(|r| want.score(&Prepared::new(&Tags { title: r.title.clone(), artist: r.artist.clone(), duration_ms: r.duration_ms, isrc: r.isrc.clone() })) >= matching::SAME);
        let Some(mut row) = row else { return Ok(None) };
        row.isrc = Some(isrc.to_string());
        self.db.upsert_spotify_tracks(std::slice::from_ref(&row))?;
        Ok(Some(api::row_to_track(&row)))
    }

    /// Spotify's own search, as one list: the best artist, a few songs, albums, then the rest.
    async fn search_spotify(&self, web: &WebApi, q: &str, filter: SearchFilter) -> anyhow::Result<Vec<Item>> {
        let types = match filter {
            SearchFilter::All => "track,album,artist,playlist,show",
            SearchFilter::Podcasts => "show",
            SearchFilter::Songs => "track",
            SearchFilter::Albums => "album",
            SearchFilter::Artists => "artist",
            SearchFilter::Playlists => "playlist",
        };
        let v = web.get("/search", &[("q", q.to_string()), ("type", types.into()), ("limit", "10".into())]).await?;
        let rows: Vec<_> = v["tracks"]["items"].as_array().into_iter().flatten().filter_map(|t| api::track_row(t, None)).collect();
        self.db.upsert_spotify_tracks(&rows)?;
        let mut tracks: Vec<Item> = rows.iter().map(|r| song_item(&api::row_to_track(r))).collect();
        let list = |key: &str, parse: fn(&serde_json::Value) -> Option<Item>, label: &str| -> Vec<Item> {
            v[key]["items"]
                .as_array()
                .into_iter()
                .flatten()
                .filter_map(parse)
                .map(|mut i| {
                    if !label.is_empty() {
                        i.subtitle = if i.subtitle.is_empty() { label.to_string() } else { format!("{label} · {}", i.subtitle) };
                    }
                    i
                })
                .collect()
        };
        let mut artists = list("artists", api::artist_item, "");
        let mut albums = list("albums", api::album_item, "Album");
        let mut playlists = list("playlists", api::playlist_item, "Playlist");
        let mut shows: Vec<Item> = v["shows"]["items"].as_array().into_iter().flatten().filter_map(api::show_item).collect();
        for s in &shows {
            self.db.upsert_show(s, None, None);
        }
        for s in &mut shows {
            s.subtitle = if s.subtitle.is_empty() { "Podcast".into() } else { format!("Podcast · {}", s.subtitle) };
        }
        let mut out = Vec::new();
        out.extend(artists.drain(..artists.len().min(1)));
        out.extend(tracks.drain(..tracks.len().min(4)));
        out.extend(albums.drain(..albums.len().min(3)));
        out.extend(playlists.drain(..playlists.len().min(2)));
        out.extend(shows.drain(..shows.len().min(2)));
        out.extend(tracks);
        out.extend(artists);
        out.extend(albums);
        out.extend(playlists);
        out.extend(shows);
        Ok(out)
    }
}

/// Meilisearch's rules, as one key: greater is better.
#[derive(Clone, PartialEq, Eq, PartialOrd, Ord, Default)]
struct Rules {
    words: usize,
    typos: Reverse<usize>,
    proximity: usize,
    in_name: usize,
    exact: usize,
    only_this: bool,
}

/// How one word you typed was found.
#[derive(Clone, Copy)]
struct Hit {
    typos: usize,
    exact: bool,
    in_name: bool,
    /// Where, among the name's words and then who it's by.
    at: usize,
}

fn rules(asked: &[String], item: &Item) -> Rules {
    if asked.is_empty() {
        return Rules::default();
    }
    let name = words(&item.title);
    let by = words(subtitle_name(&item.subtitle));
    let last = asked.len() - 1;
    let hits: Vec<Option<Hit>> = asked
        .iter()
        .enumerate()
        .map(|(n, q)| {
            let in_name = name.iter().enumerate().filter_map(|(i, w)| found(q, w, n == last).map(|(t, e)| Hit { typos: t, exact: e, in_name: true, at: i }));
            let in_by = by.iter().enumerate().filter_map(|(i, w)| found(q, w, n == last).map(|(t, e)| Hit { typos: t, exact: e, in_name: false, at: name.len() + 1 + i }));
            in_name.chain(in_by).min_by_key(|h| (h.typos, !h.exact, !h.in_name))
        })
        .collect();
    let matched: Vec<Hit> = hits.iter().flatten().copied().collect();
    let named: HashSet<usize> = matched.iter().filter(|h| h.in_name).map(|h| h.at).collect();
    Rules {
        words: matched.len(),
        typos: Reverse(matched.iter().map(|h| h.typos).sum()),
        proximity: hits.windows(2).filter(|p| matches!(p, [Some(a), Some(b)] if b.at == a.at + 1)).count(),
        in_name: named.len(),
        exact: matched.iter().filter(|h| h.exact).count(),
        only_this: (0..name.len()).all(|i| named.contains(&i) || name[i].iter().all(|f| NOISE.contains(&f.as_str()))),
    }
}

/// Whether a word you typed is this word of a result: its typos and whether it's typed in
/// full. The word still being typed counts from its start.
fn found(q: &str, word: &[String], typing: bool) -> Option<(usize, bool)> {
    let allowed = match q.chars().count() {
        0..5 => 0,
        5..9 => 1,
        _ => 2,
    };
    word.iter()
        .filter_map(|f| {
            if f == q {
                Some((0, true))
            } else if typing && f.starts_with(q) {
                Some((0, false))
            } else {
                let typos = strsim::osa_distance(q, f);
                (typos <= allowed).then_some((typos, false))
            }
        })
        .min()
}

/// "Song · K.ONE, GROOVEBABY" is by "K.ONE, GROOVEBABY".
fn subtitle_name(s: &str) -> &str {
    match s.split_once(" · ") {
        Some((label, rest)) if LABELS.contains(&label) => rest,
        _ if LABELS.contains(&s) => "",
        _ => s,
    }
}

fn query_words(q: &str) -> Vec<String> {
    words(q).into_iter().filter_map(|forms| forms.into_iter().next()).collect()
}

/// A name's words, each with every way to type it: "K.ONE" is "kone", "k" or "one";
/// "Beyoncé" is "beyonce"; "don't" is "dont".
fn words(s: &str) -> Vec<Vec<String>> {
    s.to_lowercase()
        .split(|c: char| !(c.is_alphanumeric() || matches!(c, '.' | '\'' | '’')))
        .filter_map(|chunk| {
            let parts: Vec<String> = chunk.split(['.', '\'', '’']).filter(|p| !p.is_empty()).map(crate::matching::fold).collect();
            match parts.len() {
                0 => None,
                1 => Some(parts),
                _ => Some(std::iter::once(parts.concat()).chain(parts).collect()),
            }
        })
        .collect()
}
