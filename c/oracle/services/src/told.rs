//! What was found, as c/tests/services/told.h writes it.

use serde_json::{Value, json};

use crate::spotify::{EpisodeRow, api};
use crate::types::*;

/// An empty id is none in the C core.
fn id(text: &str) -> Option<&str> {
    Some(text).filter(|t| !t.is_empty())
}

pub fn row(r: &Streamed) -> Value {
    let artists: Vec<&String> = r.artists.iter().filter(|a| !a.id.is_empty()).flat_map(|a| [&a.id, &a.name]).collect();
    json!({
        "id": id(&r.id), "title": r.title, "artist": r.artist, "artist_id": r.artist_id.as_deref().and_then(id), "artists": artists, "album": r.album,
        "album_id": r.album_id.as_deref().and_then(id), "art": r.art, "ms": r.duration_ms, "track": r.track_no, "disc": r.disc_no, "isrc": r.isrc,
    })
}

pub fn rows(all: &[Streamed]) -> Value {
    all.iter().map(row).collect()
}

pub fn item(i: &Item) -> Value {
    json!({ "id": id(&i.id), "kind": format!("{:?}", i.kind), "title": i.title, "subtitle": i.subtitle, "art": i.art })
}

pub fn episode(e: &EpisodeRow) -> Value {
    json!({ "row": row(&e.row), "released": e.released, "description": e.description, "left": e.left })
}

pub fn release(r: &Release) -> Value {
    json!({ "item": item(&r.item), "kind": format!("{:?}", r.kind), "date": r.date })
}

pub fn lyrics(l: &Lyrics) -> Value {
    let line = |l: &LyricLine| {
        let mut all = vec![json!(l.start_ms), json!(l.text)];
        all.extend(l.words.iter().flat_map(|w| [json!(w.start_ms), json!(w.text)]));
        Value::Array(all)
    };
    json!({ "sync": l.sync as u8, "source": l.source, "lines": l.lines.iter().map(line).collect::<Vec<_>>() })
}

pub fn overview(o: &api::ArtistOverview) -> Value {
    let cities: Vec<Value> = o.info.top_cities.iter().flat_map(|c| [json!(c.city), json!(c.country), json!(c.listeners)]).collect();
    json!({
        "item": item(&o.item), "biography": o.info.biography, "header": o.info.header, "monthly": o.info.monthly_listeners,
        "followers": o.info.followers, "rank": o.info.world_rank.unwrap_or(0), "cities": cities, "songs": rows(&o.top),
        "releases": o.releases.iter().map(release).collect::<Vec<_>>(),
    })
}
