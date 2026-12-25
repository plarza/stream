//! One ranked list from every service, each song once.
//!
//! Each service's own order stands: Spotify's (its apps' own search, which knows what people
//! play), SoundCloud's, your library's. They're merged in order of trust, your library, then
//! Spotify, then SoundCloud: a result goes before a more trusted service's results only when
//! it matches what you typed better than every one of them after it. How well, by
//! Meilisearch's rules, each only ordering what the one before it left tied, with your words
//! counting wherever they are, in its name or in who it's by:
//!
//! 1. **Words**: how many of the words you typed it has (the last one may be unfinished).
//! 2. **Typo**: fewer typos. One is allowed in a word of 5 letters, two from 9.
//! 3. **Proximity**: your words next to each other and in order, as you typed them.
//! 4. **Exactness**: words typed in full.
//!
//! So "kanye west" is Spotify's: Kanye West, then his songs, and SoundCloud's accounts named
//! that after them; a song only SoundCloud has with every word you typed comes first.
//!
//! A song on several services is one result. A song SoundCloud has shows as Spotify's copy
//! when Spotify has it too, even one Spotify's own results left out: a release with an ISRC
//! is looked for there by it.

use std::cmp::Reverse;
use std::collections::{HashMap, HashSet};
use std::time::Duration;

use crate::matching::{self, Prepared, Tags};
use crate::core::{StreamCore, held, lock};
use crate::library::Library;
use crate::spotify::Session;
use crate::spotify::api::{self, WebApi};
use crate::types::*;

/// The labels in front of a result's subtitle ("Song · …"), which aren't part of its name.
const LABELS: &[&str] = &["Song", "Album", "Single", "EP", "Playlist", "Podcast", "Artist", "Compilation"];

/// SoundCloud releases looked for on Spotify by ISRC per search, at most; the rest wait for
/// the next search, by when the first are known.
const LOOKUPS: usize = 12;

/// `lists` in order of trust (your library first, then the services): every result once,
/// each as its copies (`same` says which items are one song), in the order they were found.
/// Each list keeps its own order; a result goes before a more trusted list's results only
/// when it matches what you typed better than every one of them after it.
pub fn rank(query: &str, lists: Vec<Vec<Item>>, same: impl Fn(&Item, &Item) -> bool) -> Vec<Vec<Item>> {
    struct Found {
        rules: Rules,
        /// The most trusted list it's in: lists come in order, so the first.
        list: usize,
        copies: Vec<Item>,
    }
    let asked = query_words(query);
    let mut seen = HashSet::new();
    let mut found: Vec<Found> = Vec::new();
    for (list, items) in lists.into_iter().enumerate() {
        for item in items {
            if !seen.insert(item.id.clone()) {
                continue;
            }
            let rules = rules(&asked, &item);
            match found.iter_mut().find(|f| f.copies.iter().any(|c| same(c, &item))) {
                Some(f) => {
                    f.rules = f.rules.clone().max(rules);
                    f.copies.push(item);
                }
                None => found.push(Found { rules, list, copies: vec![item] }),
            }
        }
    }
    let mut out: Vec<Found> = Vec::with_capacity(found.len());
    for f in found {
        let after_as_good = out.iter().rposition(|o| o.list < f.list && o.rules >= f.rules).map_or(0, |i| i + 1);
        let after_own = out.iter().rposition(|o| o.list == f.list).map_or(0, |i| i + 1);
        out.insert(after_as_good.max(after_own), f);
    }
    out.into_iter().map(|f| f.copies).collect()
}

/// The songs among search results, read once to tell which are the same song.
#[derive(Default)]
struct Songs(HashMap<String, (Track, Prepared)>);

impl Songs {
    fn add(&mut self, lib: &Library, t: Track) {
        let read = Prepared::new(&Tags::of(&t, lib.isrc(&t.id)));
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
    fn library_hits(&self, query: &str, filter: SearchFilter) -> Vec<Item> {
        let prefs = self.prefs();
        // Your playlists by any part of their name; their copies on the services are themselves.
        let mut found = vec![];
        if matches!(filter, SearchFilter::All | SearchFilter::Playlists) && !query.trim().is_empty() {
            let (q, p) = (query.to_owned(), prefs.clone());
            found = self.lib.read(move |db| {
                let l = crate::lists::shelf(Shelf::Playlists, &q, &p);
                db.query(&l.sql, aza_store::rusqlite::params_from_iter(&l.values), crate::library::item)
            });
            found.retain(|i| i.source == Source::Local);
        }
        let copies = self.copy_ids();
        found.extend(self.lib.search(query, filter, 40));
        found.retain(|i| prefs.is_on(Service::of(i.source)) && !copies.contains(&i.id));
        found
    }

    /// What's stored here, at once.
    pub(crate) fn search_here(&self, query: &str, filter: SearchFilter) -> Vec<Item> {
        rank(query, vec![self.library_hits(query, filter)], |_, _| false).into_iter().flatten().collect()
    }

    /// Every service that's on, each song once, best match first.
    pub(crate) async fn search_everywhere(&self, q: &str, filter: SearchFilter) -> SearchResults {
        let on = self.prefs();
        let library = self.library_hits(q, filter);
        let web = held(&self.web).filter(|_| on.is_on(Service::Spotify));
        let session = held(&self.session).filter(|_| on.is_on(Service::Spotify));
        let (pb, web) = (session.as_deref(), web.as_deref());
        let (spotify, soundcloud) = tokio::join!(
            async { if on.is_on(Service::Spotify) { Some(self.search_spotify(pb, web, q, filter).await) } else { None } },
            async { if on.is_on(Service::SoundCloud) { Some(self.soundcloud.search(q, filter).await) } else { None } },
        );
        let mut problems = Vec::new();
        let copies = self.copy_ids();
        let mut list = |service: Service, found: Option<anyhow::Result<Vec<Item>>>| match found {
            Some(Ok(mut items)) => {
                items.retain(|i| !copies.contains(&i.id));
                items
            }
            Some(Err(e)) => {
                let message = match e.downcast_ref::<CoreError>() {
                    Some(CoreError::NotSignedIn) => "Connect Spotify to search it too".into(),
                    _ if e.chain().any(|c| c.is::<reqwest::Error>()) => format!("{} can't be reached", service.name()),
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
            if let Some(t) = self.lib.track(&i.id) {
                songs.add(&self.lib, t);
            }
        }
        // SoundCloud's songs that nothing else found: Spotify may have them all the same.
        if pb.is_some() || web.is_some() {
            let lone: Vec<&Item> = soundcloud
                .iter()
                .filter(|s| songs.get(&s.id).is_some() && !library.iter().chain(&spotify).any(|o| songs.same(o, s)))
                .collect();
            let found = self.spotify_copies(pb, web, &lone, &songs).await;
            // Among Spotify's songs, after its own.
            let mut at = spotify.iter().rposition(|i| i.kind == ItemKind::Track).map_or(spotify.len().min(1), |p| p + 1);
            for t in found {
                spotify.insert(at, song_item(&t));
                at += 1;
                songs.add(&self.lib, t);
            }
        }
        let ranked = rank(q, vec![library, spotify, soundcloud], |a, b| songs.same(a, b));
        let items = ranked.into_iter().filter_map(|copies| songs.best(copies)).collect();
        SearchResults { items, problems }
    }

    /// Spotify's copies of these SoundCloud songs, where it has them: from what's been seen
    /// before, by ISRC or by title, else asked for by ISRC.
    async fn spotify_copies(&self, pb: Option<&dyn Session>, web: Option<&WebApi>, lone: &[&Item], songs: &Songs) -> Vec<Track> {
        let mut found = Vec::new();
        let mut ask = Vec::new();
        for item in lone {
            let Some((sc, read)) = songs.get(&item.id) else { continue };
            let isrc = self.lib.isrc(&sc.id);
            let seen = isrc.as_deref().and_then(|i| self.lib.spotify_with_isrc(i)).or_else(|| {
                // As titled, as "Artist - Title", and either without what's in brackets.
                let after_dash = sc.title.split_once(" - ").map(|(_, t)| t);
                let mut titles: Vec<&str> = [Some(sc.title.as_str()), after_dash].into_iter().flatten().collect();
                titles.extend(titles.clone().into_iter().map(|t| t.split(['(', '[']).next().unwrap_or(t).trim()));
                titles.sort_unstable();
                titles.dedup();
                titles
                    .into_iter()
                    .filter(|t| !t.is_empty())
                    .flat_map(|title| self.lib.tracks_titled(title, 10))
                    .filter(|t| t.source == Source::Spotify)
                    .find(|t| read.score(&Prepared::new(&Tags::of(t, None))) >= matching::SAME)
            });
            match (seen, isrc) {
                (Some(t), _) => found.push(t),
                (None, Some(isrc)) if ask.len() < LOOKUPS && !lock(&self.spotify_misses).contains(&isrc) => ask.push((isrc, read)),
                _ => {}
            }
        }
        let asked = futures_util::future::join_all(ask.into_iter().map(|(isrc, read)| async move {
            let found = tokio::time::timeout(Duration::from_secs(3), self.spotify_by_isrc(pb, web, &isrc, read)).await;
            (isrc, found)
        }))
        .await;
        for (isrc, result) in asked {
            match result {
                Ok(Ok(Some(t))) => found.push(t),
                Ok(Ok(None)) => drop(lock(&self.spotify_misses).insert(isrc)),
                // Unknown, not missing: asked again next time.
                _ => {}
            }
        }
        found
    }

    /// Spotify's song with this ISRC, if it's the song `want` (Spotify's search filter is loose).
    async fn spotify_by_isrc(&self, pb: Option<&dyn Session>, web: Option<&WebApi>, isrc: &str, want: &Prepared) -> anyhow::Result<Option<Track>> {
        let q = format!("isrc:{isrc}");
        let rows = match (pb, web) {
            (Some(pb), web) => match self.graph(pb, &q, 3).await {
                Ok(v) => api::graph_search(&v, &[api::SONGS]).into_iter().filter_map(|f| if let api::Found::Song(r) = f { Some(r) } else { None }).collect(),
                Err(e) => match web {
                    Some(web) => web_songs(web, &q).await?,
                    None => return Err(e),
                },
            },
            (None, Some(web)) => web_songs(web, &q).await?,
            (None, None) => return Err(CoreError::NotSignedIn.into()),
        };
        let row = rows
            .into_iter()
            .find(|r| want.score(&Prepared::new(&Tags { title: r.title.clone(), artist: r.artist.clone(), duration_ms: r.duration_ms, isrc: r.isrc.clone() })) >= matching::SAME);
        let Some(mut row) = row else { return Ok(None) };
        row.isrc = Some(isrc.to_string());
        self.lib.streamed(std::slice::from_ref(&row));
        Ok(Some(api::row_to_track(&row)))
    }

    /// Spotify's results in its own order: from its apps' search over the playback session,
    /// which ranks by what people play, else from the Web API's.
    async fn search_spotify(&self, pb: Option<&dyn Session>, web: Option<&WebApi>, q: &str, filter: SearchFilter) -> anyhow::Result<Vec<Item>> {
        if let Some(pb) = pb {
            match self.search_spotify_app(pb, q, filter).await {
                Ok(items) => return Ok(items),
                Err(_) if web.is_some() => aza_rt::warn!("Spotify's own search failed: asking the Web API"),
                Err(e) => return Err(e),
            }
        }
        match web {
            Some(web) => self.search_spotify_web(web, q, filter).await,
            None => Err(CoreError::NotSignedIn.into()),
        }
    }

    /// The search the Spotify apps run: its top results, then songs, albums, playlists and
    /// artists, and podcasts last, since any name is some podcast's too.
    async fn search_spotify_app(&self, pb: &dyn Session, q: &str, filter: SearchFilter) -> anyhow::Result<Vec<Item>> {
        use api::{ALBUMS, ARTISTS, PLAYLISTS, PODCASTS, SONGS, TOP};
        let kinds: &[&str] = match filter {
            SearchFilter::All => &[TOP, SONGS, ALBUMS, PLAYLISTS, ARTISTS, PODCASTS],
            SearchFilter::Songs => &[SONGS],
            SearchFilter::Albums => &[ALBUMS],
            SearchFilter::Artists => &[ARTISTS],
            SearchFilter::Playlists => &[PLAYLISTS],
            SearchFilter::Podcasts => &[PODCASTS],
        };
        let limit = if matches!(filter, SearchFilter::All) { 10 } else { 30 };
        let found = api::graph_search(&self.graph(pb, q, limit).await?, kinds);
        let rows: Vec<&Streamed> = found.iter().filter_map(|f| if let api::Found::Song(r) = f { Some(r) } else { None }).collect();
        self.lib.streamed(&rows.into_iter().cloned().collect::<Vec<_>>());
        Ok(found
            .into_iter()
            .map(|f| match f {
                api::Found::Song(r) => song_item(&api::row_to_track(&r)),
                api::Found::Other(i) => {
                    if i.kind == ItemKind::Show {
                        let publisher = i.subtitle.trim_start_matches("Podcast").trim_start_matches(" · ").to_string();
                        self.lib.put_show(&Item { subtitle: publisher, ..i.clone() }, None, None);
                    }
                    i
                }
            })
            .collect())
    }

    /// Spotify's apps' own search: `limit` of each kind.
    async fn graph(&self, pb: &dyn Session, q: &str, limit: u32) -> anyhow::Result<serde_json::Value> {
        let vars = serde_json::json!({
            "searchTerm": q, "offset": 0, "limit": limit, "numberOfTopResults": 5, "includeAudiobooks": false,
            "includeArtistHasConcertsField": false, "includePreReleases": false, "includeLocalConcertsField": false, "includeAuthors": false,
        });
        pb.ask(api::SEARCH_DESKTOP, vars).await
    }

    /// The Web API's search, laid out as the apps lay out theirs.
    async fn search_spotify_web(&self, web: &WebApi, q: &str, filter: SearchFilter) -> anyhow::Result<Vec<Item>> {
        let types = match filter {
            SearchFilter::All => "track,album,artist,playlist,show",
            SearchFilter::Podcasts => "show",
            SearchFilter::Songs => "track",
            SearchFilter::Albums => "album",
            SearchFilter::Artists => "artist",
            SearchFilter::Playlists => "playlist",
        };
        // Ten of each at a time: songs alone get a second page, asked for at the same time.
        let page = |offset: u32| async move {
            web.get("/search", &[("q", q.to_string()), ("type", types.into()), ("limit", "10".into()), ("offset", offset.to_string())]).await
        };
        let (v, more) = match filter {
            SearchFilter::Songs => {
                let (first, second) = tokio::join!(page(0), page(10));
                (first?, second.ok())
            }
            _ => (page(0).await?, None),
        };
        let mut ids = HashSet::new();
        let rows: Vec<_> = [Some(&v), more.as_ref()]
            .into_iter()
            .flatten()
            .flat_map(|v| v["tracks"]["items"].as_array().into_iter().flatten())
            .filter_map(|t| api::track_row(t, None))
            .filter(|r| ids.insert(r.id.clone()))
            .collect();
        self.lib.streamed(&rows);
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
            self.lib.put_show(s, None, None);
        }
        for s in &mut shows {
            s.subtitle = if s.subtitle.is_empty() { "Podcast".into() } else { format!("Podcast · {}", s.subtitle) };
        }
        // As Spotify lays out its own results: the best artist when it's who the first song is
        // by (you typed an artist, not a song named like one), a few songs, albums and
        // playlists, then the rest; podcasts last, since any name is some podcast's too.
        let mut out = Vec::new();
        let by_first_song = |a: &Item| rows.first().is_some_and(|r| r.artists.iter().any(|c| c.id == a.id) || r.artist_id.as_deref() == Some(a.id.as_str()));
        if artists.first().is_some_and(by_first_song) {
            out.push(artists.remove(0));
        }
        out.extend(tracks.drain(..tracks.len().min(4)));
        out.extend(albums.drain(..albums.len().min(3)));
        out.extend(playlists.drain(..playlists.len().min(2)));
        out.extend(tracks);
        out.extend(albums);
        out.extend(playlists);
        out.extend(artists);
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
    exact: usize,
}

/// How one word you typed was found.
#[derive(Clone, Copy)]
struct Hit {
    typos: usize,
    exact: bool,
    /// Where, among the name's words and then who it's by.
    at: usize,
}

fn rules(asked: &[String], item: &Item) -> Rules {
    if asked.is_empty() {
        return Rules::default();
    }
    // The name's words, a gap, then who it's by: words either side of the gap aren't together.
    let name = words(&item.title);
    let by = words(subtitle_name(&item.subtitle));
    let all: Vec<Option<&Vec<String>>> = name.iter().map(Some).chain([None]).chain(by.iter().map(Some)).collect();
    let last = asked.len() - 1;
    let hits: Vec<Option<Hit>> = asked
        .iter()
        .enumerate()
        .map(|(n, q)| {
            all.iter()
                .enumerate()
                .filter_map(|(at, w)| found(q, (*w)?, n == last).map(|(typos, exact)| Hit { typos, exact, at }))
                .min_by_key(|h| (h.typos, !h.exact))
        })
        .collect();
    let matched: Vec<Hit> = hits.iter().flatten().copied().collect();
    Rules {
        words: matched.len(),
        typos: Reverse(matched.iter().map(|h| h.typos).sum()),
        proximity: hits.windows(2).filter(|p| matches!(p, [Some(a), Some(b)] if b.at == a.at + 1)).count(),
        exact: matched.iter().filter(|h| h.exact).count(),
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

/// Up to three songs from the Web API's search.
async fn web_songs(web: &WebApi, q: &str) -> anyhow::Result<Vec<Streamed>> {
    let v = web.get("/search", &[("q", q.to_string()), ("type", "track".into()), ("limit", "3".into())]).await?;
    Ok(v["tracks"]["items"].as_array().into_iter().flatten().filter_map(|t| api::track_row(t, None)).collect())
}
