//! Your music folders: which files are new, changed or gone, and what their tags say. Nothing in
//! them is ever changed.

use std::collections::{HashMap, HashSet};
use std::path::{Path, PathBuf};

use lofty::file::{AudioFile, FileType, TaggedFileExt};
use lofty::picture::PictureType;
use lofty::tag::{Accessor, ItemKey, Tag};

use crate::library::FileSong;

const AUDIO: &[&str] = &["flac", "mp3", "m4a", "mp4", "aac", "alac", "ogg", "oga", "opus", "wav", "aif", "aiff"];

fn is_audio(path: &Path) -> bool {
    path.extension().and_then(|e| e.to_str()).is_some_and(|e| AUDIO.contains(&e.to_ascii_lowercase().as_str()))
}

/// Raised when what's read from a file changes, so that every file is read again.
pub const VERSION: &str = "6";

/// A file to read.
pub struct New {
    pub path: PathBuf,
    pub rel: String,
    pub mtime: i64,
    pub size: i64,
}

/// Looks through the folders. Answers the files that are new or changed since `known` (size and
/// date by path) and the paths that are gone. A folder that isn't there, as on a disk that's
/// unplugged, says nothing about its files: they stay. `skip` is the downloads folder.
pub fn look(roots: &[PathBuf], skip: &Path, known: &HashMap<String, (i64, i64)>) -> (Vec<New>, Vec<String>) {
    let (mut seen, mut new) = (HashSet::new(), vec![]);
    let away: Vec<&PathBuf> = roots.iter().filter(|r| std::fs::read_dir(r).is_err()).collect();
    for root in roots {
        let walk = walkdir::WalkDir::new(root).follow_links(true).into_iter();
        for entry in walk.filter_entry(|e| e.depth() == 0 || !(is_project(e) || e.path() == skip)).filter_map(Result::ok) {
            let path = entry.path();
            if !entry.file_type().is_file() || !is_audio(path) {
                continue;
            }
            let Ok(meta) = entry.metadata() else { continue };
            let mtime = meta.modified().ok().and_then(|m| m.duration_since(std::time::UNIX_EPOCH).ok()).map_or(0, |d| d.as_secs() as i64);
            let (key, size) = (path.to_string_lossy().into_owned(), meta.len() as i64);
            if known.get(&key) != Some(&(mtime, size)) && !seen.contains(&key) {
                let rel = path.strip_prefix(root).unwrap_or(path).to_string_lossy().into_owned();
                new.push(New { path: path.into(), rel, mtime, size });
            }
            seen.insert(key);
        }
    }
    let gone = known.keys().filter(|p| !seen.contains(*p) && !away.iter().any(|r| Path::new(p.as_str()).starts_with(r))).cloned().collect();
    (new, gone)
}

/// The cover in a file's folder is the same for every file in it: each folder is read once.
pub type FolderCovers = HashMap<PathBuf, Option<String>>;

/// What a file's tags say. `keep` stores its cover and answers what it's called.
pub fn read(new: &New, folders: &mut FolderCovers, keep: &dyn Fn(Vec<u8>) -> Option<String>) -> anyhow::Result<FileSong> {
    let path = &new.path;
    let tagged = lofty::read_from_path(path)?;
    let props = tagged.properties();
    let tag: Option<&Tag> = tagged.primary_tag().or_else(|| tagged.first_tag());

    let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("Unknown").to_string();
    let get = |f: fn(&Tag) -> Option<std::borrow::Cow<'_, str>>| {
        tag.and_then(f).map(|s| s.trim().to_string()).filter(|s| !s.is_empty())
    };
    let title = get(|t| t.title()).unwrap_or(stem);
    let artist = get(|t| t.artist()).unwrap_or_else(|| "Unknown Artist".into());
    let album = get(|t| t.album()).unwrap_or_else(|| {
        path.parent()
            .and_then(|p| p.file_name())
            .and_then(|s| s.to_str())
            .unwrap_or("Unknown Album")
            .to_string()
    });
    let album_artist = tag
        .and_then(|t| t.get_string(ItemKey::AlbumArtist))
        .map(|s| s.trim().to_string())
        .unwrap_or_default();
    let year = tag.and_then(|t| t.date()).map(|d| d.year as u32).filter(|y| *y > 0);
    let track_no = tag.and_then(|t| t.track()).unwrap_or(0);
    let disc_no = tag.and_then(|t| t.disk()).unwrap_or(0);
    let gain = tag.and_then(|t| t.get_string(ItemKey::ReplayGainTrackGain)).and_then(parse_db);
    let peak = tag
        .and_then(|t| t.get_string(ItemKey::ReplayGainTrackPeak))
        .and_then(|s| s.trim().parse::<f32>().ok());

    let art = embedded(tag).and_then(keep).or_else(|| {
        let dir = path.parent()?;
        if !folders.contains_key(dir) {
            folders.insert(dir.into(), beside(dir).and_then(keep));
        }
        folders.get(dir)?.clone()
    });
    Ok(FileSong {
        path: Some(path.to_string_lossy().into_owned()),
        rel: new.rel.clone(),
        title,
        artist,
        album_artist,
        album,
        track_no,
        disc_no,
        year,
        duration_ms: props.duration().as_millis() as u32,
        quality: quality_label(tagged.file_type(), props.bit_depth(), props.sample_rate(), props.audio_bitrate()),
        gain,
        peak,
        art,
        size: new.size,
        mtime: new.mtime,
        hash: None,
    })
}

/// Hidden folders and app projects (GarageBand, Logic, ...): their audio is
/// recordings and stems, not songs.
fn is_project(entry: &walkdir::DirEntry) -> bool {
    const PACKAGES: &[&str] = &["band", "logicx", "logic", "app", "bundle", "musiclibrary", "photoslibrary", "tvlibrary", "ptx", "als"];
    if !entry.file_type().is_dir() {
        return false;
    }
    let name = entry.file_name().to_string_lossy();
    name.starts_with('.')
        || name == "GarageBand"
        || name == "Ableton"
        || Path::new(&*name).extension().is_some_and(|x| PACKAGES.contains(&x.to_string_lossy().to_lowercase().as_str()))
}

/// The main credited artist: "Kanye West feat. Desiigner" → "Kanye West".
/// Only featuring markers split; "Simon & Garfunkel" stays one artist.
pub fn primary_artist(artist: &str) -> String {
    let lower = artist.to_lowercase();
    let mut cut = artist.len();
    for marker in [" feat. ", " feat ", " ft. ", " ft ", " featuring ", " (feat", " [feat", " with ", ";", "\0"] {
        if let Some(i) = lower.find(marker) {
            cut = cut.min(i);
        }
    }
    let p = artist[..cut].trim().trim_end_matches(',').trim();
    if p.is_empty() { artist.trim().to_string() } else { p.to_string() }
}

/// Whose song this is, for grouping. Collaborations are credited "Kanye West &
/// Sunday Service" or "Ariana Grande & The Weeknd"; when the album's own artist is
/// one of the names, the song is theirs. Names that merely contain a comma or
/// ampersand ("Tyler, The Creator", "Simon & Garfunkel") are left whole.
pub fn credited_artist(artist: &str, album_artist: Option<&str>) -> String {
    let primary = primary_artist(artist);
    if let Some(owner) = album_artist.filter(|a| !a.is_empty())
        && artist_key(&primary) != artist_key(owner)
    {
        let mut parts = vec![primary.clone()];
        for sep in [", ", " & ", " and ", " x ", " / "] {
            parts = parts.iter().flat_map(|p| split_ci(p, sep)).collect();
        }
        if parts.len() > 1 && parts.iter().any(|p| artist_key(p) == artist_key(owner)) {
            return owner.to_string();
        }
    }
    primary
}

fn split_ci(s: &str, sep: &str) -> Vec<String> {
    let lower = s.to_lowercase();
    if lower.len() != s.len() {
        return vec![s.to_string()];
    }
    let mut out = Vec::new();
    let mut start = 0;
    while let Some(i) = lower[start..].find(sep) {
        out.push(s[start..start + i].trim().to_string());
        start += i + sep.len();
    }
    out.push(s[start..].trim().to_string());
    out
}

/// What makes two spellings the same artist: "Jay‐Z & Kanye West" and "Jay Z, Kanye
/// West", or "Carissa's Wierd" with either apostrophe, are one artist.
pub fn artist_key(name: &str) -> String {
    let key: String = name.chars().filter(|c| c.is_alphanumeric()).flat_map(char::to_lowercase).collect();
    if key.is_empty() { name.trim().to_lowercase() } else { key }
}

fn parse_db(s: &str) -> Option<f32> {
    s.trim().trim_end_matches("dB").trim_end_matches("db").trim().parse().ok()
}

/// "FLAC 24/96", "ALAC 16/44.1", "MP3 320", "AAC 256", "OGG 320".
pub fn quality_label(ft: FileType, bits: Option<u8>, rate: Option<u32>, kbps: Option<u32>) -> String {
    let khz = |r: u32| {
        if r % 1000 == 0 { format!("{}", r / 1000) } else { format!("{:.1}", r as f32 / 1000.0) }
    };
    let lossless = |name: &str| match (bits, rate) {
        (Some(b), Some(r)) => format!("{name} {b}/{}", khz(r)),
        _ => name.to_string(),
    };
    // Variable bitrates read as 121, 133…; show the nearest common tier.
    let lossy = |name: &str| match kbps {
        Some(k) if k > 0 => {
            let tier = [32, 48, 64, 96, 128, 160, 192, 256, 320].into_iter().min_by_key(|t| (*t as i64 - k as i64).abs()).unwrap_or(k);
            format!("{name} {tier}")
        }
        _ => name.to_string(),
    };
    match ft {
        FileType::Flac => lossless("FLAC"),
        FileType::Wav => lossless("WAV"),
        FileType::Aiff => lossless("AIFF"),
        FileType::Mpeg => lossy("MP3"),
        FileType::Opus => lossy("OPUS"),
        FileType::Vorbis => lossy("OGG"),
        FileType::Mp4 => {
            // ALAC reports a bit depth; AAC does not.
            if bits.is_some() { lossless("ALAC") } else { lossy("AAC") }
        }
        _ => lossy("AUDIO"),
    }
}

fn embedded(tag: Option<&Tag>) -> Option<Vec<u8>> {
    let pictures = tag?.pictures();
    let p = pictures.iter().find(|p| p.pic_type() == PictureType::CoverFront).or_else(|| pictures.first())?;
    (p.data().len() >= 64).then(|| p.data().to_vec())
}

fn beside(dir: &Path) -> Option<Vec<u8>> {
    const NAMES: &[&str] = &["cover", "folder", "front", "album", "artwork"];
    let ending = |p: &Path| p.extension().and_then(|e| e.to_str()).map(str::to_ascii_lowercase);
    let mut all: Vec<PathBuf> = std::fs::read_dir(dir).ok()?.filter_map(Result::ok).map(|e| e.path()).collect();
    all.retain(|p| matches!(ending(p).as_deref(), Some("jpg" | "jpeg" | "png")));
    // The same one every time, whatever order the disk gives them in.
    all.sort();
    let stem = |p: &Path| p.file_stem().and_then(|s| s.to_str()).unwrap_or("").to_ascii_lowercase();
    let best = NAMES.iter().find_map(|n| all.iter().find(|p| stem(p) == *n)).or_else(|| all.first())?;
    std::fs::read(best).ok().filter(|b| b.len() >= 64)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn features_and_spellings_dont_split_an_artist() {
        assert_eq!(primary_artist("Ada Field feat. Juno"), "Ada Field");
        assert_eq!(primary_artist("Ada & Field"), "Ada & Field");
        assert_eq!(credited_artist("Ada Field & The Choir", Some("Ada Field")), "Ada Field");
        assert_eq!(credited_artist("Field, The Maker", Some("Juno")), "Field, The Maker");
        assert_eq!(artist_key("Ada\u{2010}Z"), artist_key("ada z"));
    }

    #[test]
    fn a_disk_thats_unplugged_loses_nothing() {
        let here = tempfile::tempdir().unwrap();
        std::fs::write(here.path().join("a.mp3"), "x").unwrap();
        let known: HashMap<String, (i64, i64)> = ["/Volumes/Gone/b.mp3", &here.path().join("c.mp3").to_string_lossy()].iter().map(|p| (p.to_string(), (1, 1))).collect();
        let (new, gone) = look(&[here.path().into(), "/Volumes/Gone".into()], Path::new("/nowhere"), &known);
        assert_eq!(new.len(), 1);
        assert_eq!(gone, [here.path().join("c.mp3").to_string_lossy()]);
        // A folder that's taken off the list does.
        assert_eq!(look(&[here.path().into()], Path::new("/nowhere"), &known).1.len(), 2);
    }
}
