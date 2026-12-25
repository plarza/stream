//! Where a song in an MP4 file really begins and ends. AAC encoders put silence before and after
//! it, and say how much in the file; played along, it's a gap between two songs of one album.

use std::io::{Read, Seek, SeekFrom};

/// Frames of silence before the song, and how many are the song's.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct Edges {
    pub lead: u64,
    pub count: Option<u64>,
}

fn number(b: &[u8]) -> u64 {
    b.iter().fold(0, |n, x| n << 8 | u64::from(*x))
}

/// The atoms in `b`: their names and what's in them.
fn atoms(mut b: &[u8]) -> impl Iterator<Item = (&[u8], &[u8])> {
    std::iter::from_fn(move || {
        let head = b.get(..8)?;
        let (mut size, mut start) = (number(&head[..4]) as usize, 8);
        if size == 1 {
            (size, start) = (number(b.get(8..16)?) as usize, 16);
        }
        if size == 0 {
            size = b.len();
        }
        let body = b.get(start..size.min(b.len()))?;
        b = &b[size.min(b.len())..];
        Some((&head[4..8], body))
    })
}

fn find<'a>(b: &'a [u8], path: &[&[u8; 4]]) -> Option<&'a [u8]> {
    let Some((first, rest)) = path.split_first() else { return Some(b) };
    atoms(b).filter(|(n, _)| n == first).find_map(|(_, b)| find(b, rest))
}

/// Reads `moov`, wherever in the file it is, and leaves the source at its start.
pub fn edges(source: &mut (impl Read + Seek + ?Sized)) -> Option<Edges> {
    let found = moov(source).and_then(|m| read(&m));
    source.seek(SeekFrom::Start(0)).ok()?;
    found
}

fn moov(source: &mut (impl Read + Seek + ?Sized)) -> Option<Vec<u8>> {
    let mut at = 0;
    // `ftyp`, `free`, `mdat`: a handful before it.
    for _ in 0..64 {
        source.seek(SeekFrom::Start(at)).ok()?;
        let mut head = [0; 16];
        source.read_exact(&mut head).ok()?;
        let (mut size, mut start) = (number(&head[..4]), 8);
        if size == 1 {
            (size, start) = (number(&head[8..]), 16);
        }
        if size < start {
            return None;
        }
        if &head[4..8] == b"moov" {
            let mut b = vec![0; usize::try_from(size - start).ok().filter(|n| *n <= 1 << 26)?];
            source.seek(SeekFrom::Start(at + start)).ok()?;
            source.read_exact(&mut b).ok()?;
            return Some(b);
        }
        at += size;
    }
    None
}

fn read(moov: &[u8]) -> Option<Edges> {
    itunes(moov).or_else(|| edited(moov))
}

/// ` 00000000 00000840 000001CA 00000000003F31F6 …`: iTunes and Apple's encoders note the frames
/// before, after and in the song, in hexadecimal.
fn itunes(moov: &[u8]) -> Option<Edges> {
    let meta = find(moov, &[b"udta", b"meta"])?;
    // A version and flags come before what's in `meta`.
    let list = find(meta.get(4..)?, &[b"ilst"])?;
    let is = |b: &[u8], name: &[u8; 4], value: &[u8]| find(b, &[name]).is_some_and(|v| v.get(4..) == Some(value));
    let note = atoms(list).find(|(n, b)| *n == b"----" && is(b, b"name", b"iTunSMPB"))?.1;
    let text = std::str::from_utf8(find(note, &[b"data"])?.get(8..)?).ok()?;
    let mut parts = text.split_whitespace().skip(1).map(|p| u64::from_str_radix(p, 16).ok());
    let (lead, _, count) = (parts.next()??, parts.next()??, parts.next()??);
    (count > 0).then_some(Edges { lead, count: Some(count) })
}

/// The track's edit list, and how long its samples say they are.
fn edited(moov: &[u8]) -> Option<Edges> {
    let track = atoms(moov).filter(|(n, _)| *n == b"trak").map(|t| t.1).find(|t| find(t, &[b"mdia", b"minf", b"smhd"]).is_some())?;
    let list = find(track, &[b"edts", b"elst"])?;
    let wide = list.first() == Some(&1);
    let each = if wide { 20 } else { 12 };
    // The first entry that isn't an empty stretch.
    let entry = list.get(8..)?.chunks_exact(each).find(|e| if wide { e[8..16] != [255; 8] } else { e[4..8] != [255; 4] })?;
    let (length, lead) = if wide { (number(&entry[..8]), number(&entry[8..16])) } else { (number(&entry[..4]), number(&entry[4..8])) };
    let scale = |b: &[u8]| Some(number(if b.first() == Some(&1) { b.get(20..24)? } else { b.get(12..16)? }));
    let (movie, media) = (scale(find(moov, &[b"mvhd"])?)?.max(1), scale(find(track, &[b"mdia", b"mdhd"])?)?);
    let times = find(track, &[b"mdia", b"minf", b"stbl", b"stts"])?.get(8..)?;
    let all: u64 = times.chunks_exact(8).map(|t| number(&t[..4]) * number(&t[4..])).sum();
    // The list counts in the movie's own time, often milliseconds: where that says the same as the
    // samples do, they're the exact ones.
    let said = (length > 0).then(|| (length as f64 * media as f64 / movie as f64).round() as u64);
    let there = all.checked_sub(lead).filter(|n| *n > 0);
    let count = match (said, there) {
        (Some(s), Some(t)) if s.abs_diff(t) <= 2 * media / movie + 1 => Some(t),
        (Some(s), Some(t)) => Some(s.min(t)),
        (s, t) => s.or(t),
    };
    Some(Edges { lead, count })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    fn atom(name: &[u8; 4], body: &[&[u8]]) -> Vec<u8> {
        let body = body.concat();
        [&(body.len() as u32 + 8).to_be_bytes()[..], name, &body].concat()
    }

    #[test]
    fn itunes_note_is_exact() {
        let note = atom(
            b"----",
            &[&atom(b"mean", &[&[0; 4], b"com.apple.iTunes"]), &atom(b"name", &[&[0; 4], b"iTunSMPB"]),
              &atom(b"data", &[&[0, 0, 0, 1, 0, 0, 0, 0], b" 00000000 00000840 000001CA 00000000003F31F6 00000000"])],
        );
        let moov = atom(b"moov", &[&atom(b"udta", &[&atom(b"meta", &[&[0; 4], &atom(b"ilst", &[&note])])])]);
        let mut file = Cursor::new([atom(b"ftyp", &[b"M4A "]), atom(b"mdat", &[&[9; 100]]), moov].concat());
        assert_eq!(edges(&mut file), Some(Edges { lead: 0x840, count: Some(0x3F31F6) }));
        assert_eq!(file.position(), 0);
    }

    #[test]
    fn whatever_else_it_is_says_nothing() {
        for junk in [vec![], vec![0; 64], vec![255; 64], b"RIFF....WAVEfmt ".to_vec(), atom(b"moov", &[&[0, 0, 0, 99, b't', b'r', b'a', b'k']])] {
            assert_eq!(edges(&mut Cursor::new(junk)), None);
        }
    }
}
