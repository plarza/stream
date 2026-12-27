//! Inputs and what the Rust core makes of them, one a line: ["kind", "input", "output"].

use base64::Engine;
use base64::engine::general_purpose::STANDARD;
use librespot_core::connection::handshake::compute_keys;
use librespot_core::diffie_hellman::DhLocalKeys;
use librespot_core::session::UserData;
use librespot_core::{SpotifyUri, authentication::Credentials, cdn_url::MaybeExpiringUrls};
use librespot_metadata::audio::item::available_for_user;
use librespot_metadata::{Episode, Metadata, Playlist, Show, Track};
use librespot_protocol as protocol;
use protobuf::Message;
use protocol::metadata as m;
use protocol::playlist4_external as p4;
use serde_json::{Value, json};
use sha2::{Digest, Sha256};

use crate::spotify::{api, librespot};
use crate::types::*;
use crate::{lyrics, soundcloud, told};

/// The same numbers every time, as `world_dice` has them.
pub struct Dice(pub u64);

impl Dice {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9e3779b97f4a7c15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^ (z >> 31)
    }
    fn below(&mut self, n: usize) -> usize {
        (self.next() % n as u64) as usize
    }
    fn one_in(&mut self, n: usize) -> bool {
        self.below(n) == 0
    }
    fn bytes(&mut self, n: usize) -> Vec<u8> {
        (0..n).map(|_| self.next() as u8).collect()
    }
    fn of<'a, T: ?Sized>(&mut self, all: &[&'a T]) -> &'a T {
        all[self.below(all.len())]
    }
    fn text(&mut self) -> String {
        const WORDS: [&str; 12] = ["Tunnel", "Vision", "é", "日本", "♪", "“x”", "a\"b", "", "The", "🎧", "ß", "Sigur Rós"];
        (0..self.below(4)).map(|_| *self.of(&WORDS.each_ref())).collect::<Vec<_>>().join(" ")
    }
}

impl rand::RngCore for Dice {
    fn next_u32(&mut self) -> u32 {
        self.next() as u32
    }
    fn next_u64(&mut self) -> u64 {
        self.next()
    }
    fn fill_bytes(&mut self, to: &mut [u8]) {
        to.iter_mut().for_each(|b| *b = self.next() as u8);
    }
}
impl rand::CryptoRng for Dice {}

fn say(kind: &str, input: impl Into<String>, output: impl Into<String>) {
    println!("{}", json!([kind, input.into(), output.into()]));
}

fn told(v: Option<Value>) -> String {
    v.map_or("none".into(), |v| v.to_string())
}

// ---- primitives: a thousand and more, by the hash of all they gave ----------------------------------------

fn primitives() {
    let mut d = Dice(1);
    let mut all = Sha256::new();
    for _ in 0..64 {
        let mut key = d.bytes(32);
        key.truncate(1 + d.below(32));
        let (mut there, mut back) = (::shannon::Shannon::new(&key), ::shannon::Shannon::new(&key));
        for nonce in 0..32 {
            let length = d.below(300);
            let plain = d.bytes(length);
            let mut bytes = plain.clone();
            // Cut where a packet is, behind its three bytes of head, or between words.
            let cut = d.below(length + 1);
            let cut = if cut | 3 <= length { cut | 3 } else { cut & !3 };
            there.nonce_u32(nonce);
            there.encrypt(&mut bytes[..cut]);
            there.encrypt(&mut bytes[cut..]);
            let mut mac = [0; 7];
            let some = 1 + d.below(7);
            there.finish(&mut mac[..some]);
            all.update(&bytes);
            all.update(&mac[..some]);
            back.nonce_u32(nonce);
            back.decrypt(&mut bytes);
            assert_eq!(bytes, plain);
        }
    }
    say("shannon", "1", hex(&all.finalize()));
    let mut all = Sha256::new();
    for i in 0..128 {
        let ours = DhLocalKeys::random(&mut d);
        let length = 1 + d.below(96);
        let mut theirs = if i % 4 == 0 { vec![0xff; 96] } else { d.bytes(length) };
        if i % 8 == 1 {
            theirs.splice(0..0, [0, 0]);
        }
        all.update(ours.public_key());
        all.update(ours.shared_secret(&theirs));
    }
    say("dh", "", hex(&all.finalize()));
    let mut all = Sha256::new();
    for _ in 0..64 {
        let (n, k) = (1 + d.below(200), d.below(600));
        let (secret, packets) = (d.bytes(n), d.bytes(k));
        let (answer, send, receive) = compute_keys(&secret, &packets).unwrap();
        [answer, send, receive].iter().for_each(|b| all.update(b));
    }
    say("keys", "", hex(&all.finalize()));
    let mut all = Sha256::new();
    for i in 0..64 {
        let (n, k) = (d.below(40), d.below(40));
        let (context, prefix) = (d.bytes(n), d.bytes(k));
        let mut suffix = [0; 16];
        librespot_core::util::solve_hash_cash(&context, &prefix, i % 12, &mut suffix).unwrap();
        all.update(suffix);
    }
    say("hashcash", "", hex(&all.finalize()));
}

// ---- texts ---------------------------------------------------------------------------------------------------

fn uris(d: &mut Dice, count: usize) {
    let fixed = [
        "spotify:track:5sWHDYs0csV6RS48xBl0tH", "spotify:track:5sWHDYs0Bl0tH", "spotify:track:ZZZZZZZZZZZZZZZZZZZZZZ", "spotify:track:!!!!!Ys0csV6RS48xBl0tH",
        "spotify:arbitrarywhatever5sWHDYs0csV6RS48xBl0tH", "spotify:arbitrarywhatever:5sWHDYs0csV6RS48xBl0tH", "cleary invalid uri", "spotify:show:4GNcXTGWmnZ3ySrqvol3o4",
        "spotify:user:spotify:playlist:37i9dQZF1DWSw8liJZcPOI", "spotify:user:spotify", "spotify:local:a:b:c:127", "spotify:episode:0000000000000000000000", "", "spotify", "spotify:track",
        "spotify:album:7n42363nt7bBKtsNmNmNmN:more",
    ];
    let mut all: Vec<String> = fixed.iter().map(|s| s.to_string()).collect();
    for _ in 0..count {
        let id = u128::from_be_bytes(d.bytes(16).try_into().unwrap()) >> d.below(100);
        let kind = d.of(&["track", "episode", "album", "artist", "playlist", "show"]);
        all.push(format!("spotify:{kind}:{}", librespot_core::SpotifyId { id }.to_base62().unwrap()));
    }
    for text in all {
        let out = match SpotifyUri::from_uri(&text) {
            Err(_) if text.starts_with("spotify:local") => "other".into(),
            Err(_) => "none".into(),
            Ok(SpotifyUri::Local { .. } | SpotifyUri::Unknown { .. }) => "other".into(),
            Ok(uri) => format!("spotify:{}:{}", uri.item_type(), uri.to_id().unwrap()),
        };
        say("uri", text, out);
    }
}

fn credentials(d: &mut Dice, count: usize) {
    for _ in 0..count {
        let n = d.below(40);
        let data = if d.one_in(8) { "not base64".to_string() } else { STANDARD.encode(d.bytes(n)) };
        let mut v = json!({ "username": d.text(), "auth_type": d.below(6), "auth_data": data });
        if d.one_in(4) {
            let o = v.as_object_mut().unwrap();
            let k = d.of(&["username", "auth_type", "auth_data"]).to_string();
            let was = o.remove(&k).unwrap();
            if k == "auth_data" {
                o.insert("encoded_auth_blob".into(), was);
            }
        }
        if d.one_in(6) {
            v["username"] = Value::Null;
        }
        let read: Option<Credentials> = serde_json::from_value(v.clone()).ok();
        say("credentials", v.to_string(), read.map_or("none".into(), |c| serde_json::to_string(&c).unwrap()));
    }
}

fn lrc(d: &mut Dice, count: usize) {
    const PIECES: [&str; 24] = [
        "[00:12.50]", "[01:02]", "[1:2:3]", "[ar:Somebody]", "[", "]", "<00:13.00>", "<00:14.5>", "<x>", "<", "word ", " two", "\n", "\n", "\r\n", "[99:59.999]", "[00:00.00]", " ", "[-1:2]",
        "[1:nan]", "[2:1e2]", "[+3: 4 ]", "plain", "\n",
    ];
    for _ in 0..count {
        let text: String = (0..d.below(40)).map(|_| *d.of(&PIECES.each_ref())).collect();
        let Ok(l) = std::panic::catch_unwind(|| lyrics::parse_lrc(&text, "Embedded")) else { continue };
        say("lrc", text, told(l.map(|l| told::lyrics(&l))));
    }
}

// ---- protocol buffers --------------------------------------------------------------------------------------------

fn gid(d: &mut Dice) -> Vec<u8> {
    d.bytes(16)
}

fn date(d: &mut Dice) -> m::Date {
    let mut date = m::Date::new();
    date.set_year(if d.one_in(5) { 2900 + d.below(90) as i32 } else { 1900 + d.below(126) as i32 });
    if !d.one_in(4) {
        date.set_month(1 + d.below(12) as i32);
        if !d.one_in(4) {
            date.set_day(1 + d.below(28) as i32);
        }
    }
    if d.one_in(4) {
        date.set_hour(d.below(24) as i32);
        date.set_minute(d.below(60) as i32);
    }
    date
}

fn images(d: &mut Dice) -> m::ImageGroup {
    let mut group = m::ImageGroup::new();
    for _ in 0..d.below(4) {
        let mut image = m::Image::new();
        let n = d.of(&[&20usize, &20, &16]);
        image.set_file_id(d.bytes(*n));
        image.set_width(*d.of(&[&640, &300, &64, &640]));
        group.image.push(image);
    }
    group
}

fn files(d: &mut Dice) -> Vec<m::AudioFile> {
    (0..d.below(6))
        .map(|_| {
            let mut file = m::AudioFile::new();
            file.set_file_id(d.bytes(20));
            if !d.one_in(8) {
                file.format = Some(protobuf::EnumOrUnknown::from_i32(d.below(24) as i32));
            }
            file
        })
        .collect()
}

fn restrictions(d: &mut Dice) -> Vec<m::Restriction> {
    (0..d.below(4))
        .map(|_| {
            let mut r = m::Restriction::new();
            r.catalogue_str = (0..d.below(3)).map(|_| d.of(&["premium", "free", "ad"]).to_string()).collect();
            let countries = (0..d.below(5)).map(|_| *d.of(&["AU", "US", "GB", "DE"].each_ref())).collect::<String>();
            match d.below(3) {
                0 => r.set_countries_allowed(countries),
                1 => r.set_countries_forbidden(countries),
                _ => {}
            }
            r
        })
        .collect()
}

fn availability(d: &mut Dice) -> Vec<m::Availability> {
    (0..d.below(3))
        .map(|_| {
            let mut a = m::Availability::new();
            a.catalogue_str = vec!["premium".into()];
            a.start = protobuf::MessageField::some(date(d));
            a
        })
        .collect()
}

fn track(d: &mut Dice) -> m::Track {
    let mut t = m::Track::new();
    t.set_gid(gid(d));
    t.set_name(d.text());
    let album = t.album.mut_or_insert_default();
    album.set_gid(gid(d));
    album.set_name(d.text());
    album.cover_group = protobuf::MessageField::some(images(d));
    for _ in 0..d.below(4) {
        let mut a = m::Artist::new();
        a.set_gid(gid(d));
        a.set_name(d.text());
        t.artist.push(a);
    }
    t.set_number(d.below(30) as i32 - 3);
    t.set_disc_number(d.below(3) as i32);
    t.set_duration(d.below(400000) as i32 - 1000);
    t.set_explicit(d.one_in(2));
    for _ in 0..d.below(3) {
        let mut e = m::ExternalId::new();
        e.set_type(d.of(&["isrc", "upc"]).into());
        e.set_id(d.of(&["usrc17607839", "GBAYE0601498", ""]).into());
        t.external_id.push(e);
    }
    t.restriction = restrictions(d);
    t.file = files(d);
    for _ in 0..d.below(4) {
        let mut other = m::Track::new();
        other.set_gid(gid(d));
        t.alternative.push(other);
    }
    if d.one_in(4) {
        t.set_earliest_live_timestamp(if d.one_in(2) { 32503680000000 } else { 1500000000000 });
    }
    t.availability = availability(d);
    t.tags = vec!["x".into()];
    t
}

fn episode(d: &mut Dice) -> m::Episode {
    let mut e = m::Episode::new();
    e.set_gid(gid(d));
    e.set_name(d.text());
    e.set_duration(d.below(4000000) as i32);
    e.audio = files(d);
    e.set_description(d.text());
    e.publish_time = protobuf::MessageField::some(date(d));
    e.cover_image = protobuf::MessageField::some(images(d));
    e.set_explicit(d.one_in(2));
    e.restriction = restrictions(d);
    e.availability = availability(d);
    e.show.mut_or_insert_default().set_name("s".into());
    e
}

fn nowhere() -> SpotifyUri {
    SpotifyUri::from_uri("spotify:playlist:37i9dQZF1DWSw8liJZcPOI").unwrap()
}

fn playable(kind: &str, d: &mut Dice, bytes: &[u8], v: (&librespot_metadata::audio::AudioFiles, bool, i32, Vec<String>, bool)) {
    let mut has: Vec<(i32, String)> = v.0.iter().filter_map(|(f, id)| Some((played(*f)?, id.to_string()))).collect();
    has.sort();
    let _ = d;
    let out = json!({ "available": v.1, "ms": v.2, "files": has, "any": !v.0.is_empty(), "others": v.3, "explicit": v.4 });
    say(kind, STANDARD.encode(bytes), out.to_string());
}

fn played(f: librespot_metadata::audio::AudioFileFormat) -> Option<i32> {
    use librespot_metadata::audio::AudioFileFormat::*;
    [OGG_VORBIS_96, OGG_VORBIS_160, OGG_VORBIS_320, MP3_256, MP3_320, MP3_160, MP3_96].iter().position(|x| *x == f).map(|i| i as i32)
}

fn messages(d: &mut Dice, count: usize) {
    let who = UserData { country: "AU".into(), ..Default::default() };
    for _ in 0..count {
        let bytes = track(d).write_to_bytes().unwrap();
        let t = Track::parse(&m::Track::parse_from_bytes(&bytes).unwrap(), &nowhere()).unwrap();
        say("track", STANDARD.encode(&bytes), told::row(&librespot::song(&t)).to_string());
        let early = librespot_core::date::Date::now_utc() < t.earliest_live_timestamp;
        let may = !early && available_for_user(&who, &t.availability, &t.restrictions).is_ok();
        let others = t.alternatives.iter().map(|u| u.to_uri().unwrap()).collect();
        playable("playable track", d, &bytes, (&t.files, may, t.duration, others, t.is_explicit));

        let bytes = episode(d).write_to_bytes().unwrap();
        let e = Episode::parse(&m::Episode::parse_from_bytes(&bytes).unwrap(), &nowhere()).unwrap();
        let day = &e.publish_time;
        let row = crate::spotify::EpisodeRow {
            row: Streamed { id: e.id.to_uri().unwrap(), title: e.name.clone(), art: librespot::image(&e.covers), duration_ms: e.duration.max(0) as u32, ..Default::default() },
            released: format!("{:04}-{:02}-{:02}", day.year(), u8::from(day.month()), day.day()),
            description: e.description.clone(),
            left: None,
        };
        say("episode", STANDARD.encode(&bytes), json!([told::episode(&row), day.as_timestamp_ms()]).to_string());
        let may = available_for_user(&who, &e.availability, &e.restrictions).is_ok();
        playable("playable episode", d, &bytes, (&e.audio, may, e.duration, vec![], e.is_explicit));

        let mut s = m::Show::new();
        s.set_gid(gid(d));
        s.set_name(d.text());
        s.set_description(d.text());
        s.set_publisher(d.text());
        s.cover_image = protobuf::MessageField::some(images(d));
        for _ in 0..d.below(5) {
            let mut e = m::Episode::new();
            e.set_gid(gid(d));
            s.episode.push(e);
        }
        let bytes = s.write_to_bytes().unwrap();
        let s = Show::parse(&s, &nowhere()).unwrap();
        let episodes: Vec<String> = s.episodes.iter().map(|u| u.to_uri().unwrap()).collect();
        say("show", STANDARD.encode(&bytes), json!([s.name, s.description, s.publisher, librespot::image(&s.covers), episodes]).to_string());

        let mut l = p4::SelectedListContent::new();
        l.set_revision(d.bytes(24));
        l.set_length(3);
        l.attributes.mut_or_insert_default().set_name(d.text());
        l.attributes.mut_or_insert_default().set_description(d.text());
        let items = l.contents.mut_or_insert_default();
        items.set_pos(0);
        items.set_truncated(false);
        for _ in 0..d.below(6) {
            let mut item = p4::Item::new();
            let id = librespot_core::SpotifyId::from_raw(&d.bytes(16)).unwrap().to_base62().unwrap();
            item.set_uri(if d.one_in(4) { "spotify:local:a:b:c:3".into() } else { format!("spotify:{}:{id}", d.of(&["track", "episode"])) });
            item.attributes.mut_or_insert_default().set_added_by("me".into());
            item.attributes.mut_or_insert_default().set_timestamp(1700000000000);
            items.items.push(item);
        }
        l.set_timestamp(1700000000000);
        l.set_owner_username("me".into());
        let bytes = l.write_to_bytes().unwrap();
        let l = Playlist::parse(&l, &nowhere()).unwrap();
        let songs: Vec<String> = l.tracks().filter(|u| matches!(u, SpotifyUri::Track { .. })).map(|u| u.to_uri().unwrap()).collect();
        say("playlist", STANDARD.encode(&bytes), json!([l.name(), songs]).to_string());

        cdn(d);
    }
}

fn cdn(d: &mut Dice) {
    let mut msg = protocol::storage_resolve::StorageResolveResponse::new();
    msg.result = protobuf::EnumOrUnknown::from_i32(*d.of(&[&0, &0, &0, &0, &0, &1, &3, &7]));
    for _ in 0..1 + d.below(5) {
        let t = 1600000000 + d.below(200000000);
        let queries = [
            format!("?verify={t}-4R3I2w2q7OfNkR%2FGH8"), format!("?verify={t}"), format!("?a=b&__token__=exp={t}~hmac=4e66"), format!("?__token__=hmac=1~exp={t}"), format!("?Expires={t}~FullPath~hmac=II"),
            format!("?Expires={t}"), format!("?{t}_0GKSyX"), "?baz".into(), String::new(), format!("?{t}#x"), "?verify=x-y".into(), "?-5_a".into(),
        ];
        msg.cdnurl.push(format!("https://audio.example.com/audio/foo{}", queries[d.below(queries.len())]));
    }
    if !d.one_in(4) {
        msg.fileid = vec![0];
    }
    let bytes = msg.write_to_bytes().unwrap();
    let out = MaybeExpiringUrls::try_from(msg).ok().map(|urls| urls.iter().map(|u| json!([u.0, u.1.map(|d| d.as_timestamp_ms())])).collect());
    say("cdn", STANDARD.encode(bytes), told(out));
}

// ---- JSON ----------------------------------------------------------------------------------------------------------

/// The value with some things missing and some others in their place.
fn wild(d: &mut Dice, v: &Value) -> Value {
    if d.one_in(24) {
        return match d.below(8) {
            0 => Value::Null,
            1 => json!(true),
            2 => json!(d.below(1000)),
            3 => json!(-1),
            4 => json!(1.5),
            5 => json!([]),
            6 => json!({}),
            _ => json!(d.text()),
        };
    }
    match v {
        // The code of a recording is letters and digits, and only those are made capitals.
        Value::Object(o) if o.get("isrc").is_some() => {
            let mut o = o.clone();
            let isrc = o.insert("isrc".into(), Value::Null).unwrap();
            let mut v: Value = Value::Object(o.iter().filter(|_| !d.one_in(24)).map(|(k, v)| (k.clone(), v.clone())).collect::<Vec<_>>().into_iter().map(|(k, v)| (k, wild(d, &v))).collect());
            if v["isrc"].is_string() {
                v["isrc"] = Value::Null;
            }
            if v.is_object() && !d.one_in(4) {
                v["isrc"] = if d.one_in(8) { json!("") } else { json!(isrc.as_str().unwrap().replace('#', "a")) };
            }
            v
        }
        Value::Object(o) => Value::Object(o.iter().filter(|_| !d.one_in(24)).map(|(k, v)| (k.clone(), v.clone())).collect::<Vec<_>>().into_iter().map(|(k, v)| (k, wild(d, &v))).collect()),
        Value::Array(a) => {
            let copies = if d.one_in(4) { 2 } else { 1 };
            (0..copies).flat_map(|_| a.iter()).collect::<Vec<_>>().into_iter().map(|v| wild(d, v)).collect()
        }
        Value::String(s) if s == "TEXT" => json!(d.text()),
        Value::String(s) if s == "ID" => json!(d.next().to_string()),
        Value::String(s) if s.contains("#") => json!(s.replace('#', &d.below(5).to_string())),
        v => v.clone(),
    }
}

fn web_forms() -> Vec<(&'static str, Value)> {
    let images = json!([{ "url": "https://i/a#", "width": 300 }, { "url": "https://i/b", "width": 640 }, { "url": "https://i/c" }, { "url": "https://i/d", "width": 64 }]);
    let artists = json!([{ "uri": "spotify:artist:#", "name": "TEXT" }, { "uri": "spotify:artist:x", "name": "TEXT" }]);
    let album = json!({ "uri": "spotify:album:#", "name": "TEXT", "images": images, "artists": artists, "album_group": "single", "album_type": "compilation", "total_tracks": 4, "release_date": "2019-0#-01" });
    vec![
        ("web track", json!({ "uri": "spotify:track:#", "name": "TEXT", "artists": artists, "album": album, "duration_ms": 180000, "track_number": 3, "disc_number": 2, "external_ids": { "isrc": "usrc1760783#" } })),
        ("web album", album),
        ("web artist", json!({ "uri": "spotify:artist:#", "name": "TEXT", "images": images })),
        ("web playlist", json!({ "uri": "spotify:playlist:#", "name": "TEXT", "images": images, "owner": { "display_name": "TEXT" } })),
        ("web show", json!({ "uri": "spotify:show:#", "name": "TEXT", "images": images, "publisher": "TEXT" })),
        ("web episode", json!({ "uri": "spotify:episode:#", "name": "TEXT", "images": images, "duration_ms": 1800000, "release_date": "2026-11-03", "description": "TEXT", "resume_point": { "resume_position_ms": 5000, "fully_played": true } })),
        ("spotify lyrics", json!({ "lyrics": { "syncType": "LINE_SYNCED", "lines": [
            { "startTimeMs": "960", "words": "TEXT" }, { "startTimeMs": 1960, "words": "x", "syllables": [{ "startTimeMs": "1960", "chars": "x" }, { "startTimeMs": "+5", "chars": "y" }] }, { "startTimeMs": "2", "words": "♪" }] } })),
        ("cloud track", json!({ "id": 12, "title": "TEXT", "full_duration": 6000, "duration": 5000, "user": { "id": 900, "username": "TEXT", "avatar_url": "https://i/av-large.jpg" }, "artwork_url": "https://i/a-large.jpg-large.x",
            "publisher_metadata": { "artist": "TEXT", "album_title": "TEXT", "isrc": "gbaye0601498" } })),
        ("cloud playlist", json!({ "id": 31, "title": "TEXT", "user": { "username": "TEXT", "avatar_url": null }, "artwork_url": null, "tracks": [{ "artwork_url": "https://i/t-large.png" }] })),
        ("cloud user", json!({ "id": 88, "username": "TEXT", "avatar_url": "https://i/av-large.jpg" })),
        ("search", search_form()),
        ("overview", overview_form()),
    ]
}

fn art() -> Value {
    json!({ "sources": [{ "url": "https://i/ab67616d0000b273#", "width": null }, { "url": "https://i/small", "width": 64 }, { "url": "https://i/none" }] })
}

fn graph_track() -> Value {
    json!({ "uri": "spotify:track:#", "name": "TEXT", "discNumber": 2, "duration": { "totalMilliseconds": 200000 },
        "artists": { "items": [{ "uri": "spotify:artist:#", "profile": { "name": "TEXT" } }, { "uri": "spotify:artist:y", "profile": { "name": "TEXT" } }] },
        "albumOfTrack": { "uri": "spotify:album:#", "name": "TEXT", "coverArt": art() } })
}

fn search_form() -> Value {
    let by = json!({ "items": [{ "profile": { "name": "TEXT" } }, { "profile": { "name": "Else" } }] });
    let song = json!({ "__typename": "TrackResponseWrapper", "data": graph_track() });
    let artist = json!({ "__typename": "ArtistResponseWrapper", "data": { "uri": "spotify:artist:#", "profile": { "name": "TEXT" }, "visuals": { "avatarImage": art() } } });
    let album = json!({ "__typename": "AlbumResponseWrapper", "data": { "uri": "spotify:album:#", "name": "TEXT", "artists": by, "coverArt": art() } });
    let list = json!({ "__typename": "PlaylistResponseWrapper", "data": { "uri": "spotify:playlist:#", "name": "TEXT", "ownerV2": { "data": { "name": "TEXT" } }, "images": { "items": [art()] } } });
    let show = json!({ "__typename": "PodcastResponseWrapper", "data": { "uri": "spotify:show:#", "name": "TEXT", "publisher": { "name": "TEXT" }, "coverArt": art() } });
    json!({ "data": { "searchV2": {
        "topResultsV2": { "itemsV2": [{ "item": song }, { "item": artist }, { "item": { "__typename": "Other", "data": {} } }] }, "tracksV2": { "items": [{ "item": song }, song] },
        "albumsV2": { "items": [album] }, "playlists": { "items": [list] }, "artists": { "items": [artist] }, "podcasts": { "items": [show] },
    } } })
}

fn overview_form() -> Value {
    let release = |kind: &str, precision: &str| {
        json!({ "releases": { "items": [{ "uri": "spotify:album:#", "name": "TEXT", "type": kind, "date": { "isoString": "201#-05-17T00:00:00Z", "precision": precision, "year": 2017 }, "coverArt": art() }] } })
    };
    json!({ "data": { "artistUnion": {
        "uri": "spotify:artist:#", "profile": { "name": "TEXT", "biography": { "text": "TEXT" } }, "visuals": { "avatarImage": art(), "headerImage": art() },
        "stats": { "monthlyListeners": 1234567, "followers": 99, "worldRank": 5, "topCities": { "items": [{ "city": "TEXT", "country": "AU", "numberOfListeners": 7 }, { "city": "B" }] } },
        "discography": { "topTracks": { "items": [{ "track": graph_track() }] }, "albums": { "items": [release("ALBUM", "DAY"), release("ALBUM", "YEAR")] },
            "singles": { "items": [release("SINGLE", "MONTH"), release("EP", "DAY")] }, "compilations": { "items": [release("COMPILATION", "DAY")] } },
    } } })
}

fn answers(d: &mut Dice, count: usize) {
    use api::*;
    let show = Item { id: "spotify:show:s".into(), kind: ItemKind::Show, source: Source::Spotify, title: "The Show".into(), subtitle: "".into(), art: Some("art".into()), downloaded: false };
    for (kind, form) in web_forms() {
        for _ in 0..count {
            let v = wild(d, &form);
            let out = match kind {
                "web track" => track_row(&v, Some(&json!({ "name": "Fallback", "uri": "spotify:album:f" }))).map(|r| told::row(&r)),
                "web album" => album_item(&v).map(|i| json!([told::item(&i), year_of(&v).unwrap_or(0), web_release(&v).map(|r| told::release(&r))])),
                "web artist" => artist_item(&v).map(|i| told::item(&i)),
                "web playlist" => playlist_item(&v).map(|i| told::item(&i)),
                "web show" => show_item(&v).map(|i| told::item(&i)),
                "web episode" => episode_row(&v, &show).map(|e| told::episode(&e)),
                "spotify lyrics" => lyrics::from_spotify(&v).map(|l| told::lyrics(&l)),
                "cloud track" => soundcloud::track_row(&v).map(|r| told::row(&r)),
                "cloud playlist" => soundcloud::playlist_item(&v).map(|i| told::item(&i)),
                "cloud user" => soundcloud::user_item(&v).map(|i| told::item(&i)),
                "search" => Some(
                    graph_search(&v, &[TOP, SONGS, ALBUMS, PLAYLISTS, ARTISTS, PODCASTS])
                        .iter()
                        .map(|f| match f {
                            Found::Song(r) => told::row(r),
                            Found::Other(i) => told::item(i),
                        })
                        .collect(),
                ),
                _ => artist_overview(&v).map(|o| told::overview(&o)),
            };
            say(kind, v.to_string(), told(out));
        }
    }
}

pub fn write(count: usize) {
    primitives();
    let mut d = Dice(2);
    uris(&mut d, count);
    credentials(&mut d, count);
    // It trips over a letter of several bytes behind a `<`.
    let hook = std::panic::take_hook();
    std::panic::set_hook(Box::new(|_| {}));
    lrc(&mut d, 4 * count);
    std::panic::set_hook(hook);
    messages(&mut d, count);
    answers(&mut d, count);
}
