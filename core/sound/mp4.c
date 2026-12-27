// MP4: atoms, one of which says where each packet of sound is and how long. In one piece, or in fragments that
// each say it for themselves. And where the song in it really begins and ends: AAC encoders put silence before
// and after it, and say how much in the file; played along, it's a gap between two songs of one album.
#include <math.h>
#include <stdlib.h>

#include "inside.h"

enum { MOOV_MOST = 1 << 26, PACKET_MOST = 1 << 24, TOP_MOST = 64, SAMPLES_MOST = 1 << 26 };

// ---- atoms ----------------------------------------------------------------------------------------

bool mp4_atom(AzaStr *rest, uint32_t *name, AzaStr *body) {
  if (rest->length < 8) return false;
  uint64_t size = aza_be32(rest->at);
  size_t start = 8;
  *name = aza_be32(rest->at + 4);
  if (size == 1) {
    if (rest->length < 16) return false;
    size = aza_be64(rest->at + 8);
    start = 16;
  }
  if (size == 0 || size > rest->length) size = rest->length;
  if (size < start) return false;
  *body = aza_bytes(rest->at + start, (size_t)size - start);
  *rest = aza_from(*rest, (size_t)size);
  return true;
}

// The first that has the rest of the path in it: a file may have several tracks.
AzaStr mp4_find(AzaStr atoms, const char *path) {
  uint32_t want = aza_be32(path);
  uint32_t name = 0;
  AzaStr body;
  while (mp4_atom(&atoms, &name, &body)) {
    if (name != want) continue;
    if (path[4] == 0) return body;
    AzaStr found = mp4_find(body, path + 5);
    if (found.at) return found;
  }
  return AZA_NONE;
}

// ---- where the song begins and ends ---------------------------------------------------------------

static bool hexadecimal(AzaStr word, uint64_t *out) {
  uint64_t n = 0;
  if (word.length && word.at[0] == '+') word = aza_from(word, 1);
  if (word.length == 0) return false;
  for (size_t i = 0; i < word.length; i++) {
    char c = word.at[i];
    int digit = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
    if (digit < 0 || n >> 60) return false;
    n = n << 4 | (uint64_t)digit;
  }
  *out = n;
  return true;
}

static AzaStr next_word(AzaStr *rest) {
  *rest = aza_trim(*rest);
  size_t length = 0;
  while (length < rest->length && (uint8_t)rest->at[length] > ' ') length++;
  AzaStr word = aza_upto(*rest, length);
  *rest = aza_from(*rest, length);
  return word;
}

// ` 00000000 00000840 000001CA 00000000003F31F6 …`: iTunes and Apple's encoders note the frames before, after
// and in the song.
static bool itunes_edges(AzaStr moov, uint64_t *lead, uint64_t *count) {
  AzaStr meta = mp4_find(moov, "udta.meta");
  AzaStr list = mp4_find(aza_from(meta, 4), "ilst");
  uint32_t name = 0;
  AzaStr note;
  while (mp4_atom(&list, &name, &note)) {
    if (name != ATOM('-', '-', '-', '-') || !aza_same(aza_from(mp4_find(note, "name"), 4), AZA_STR("iTunSMPB"))) continue;
    AzaStr text = aza_from(mp4_find(note, "data"), 8);
    uint64_t after = 0;
    next_word(&text);
    return hexadecimal(next_word(&text), lead) && hexadecimal(next_word(&text), &after) && hexadecimal(next_word(&text), count) && *count > 0;
  }
  return false;
}

static bool scale_of(AzaStr atom, uint32_t *scale) {
  size_t at = atom.length && atom.at[0] == 1 ? 20 : 12;
  if (atom.length < at + 4) return false;
  *scale = aza_be32(atom.at + at);
  return true;
}

static AzaStr sound_track(AzaStr moov) {
  uint32_t name = 0;
  AzaStr track;
  while (mp4_atom(&moov, &name, &track)) {
    if (name == ATOM('t', 'r', 'a', 'k') && mp4_find(track, "mdia.minf.smhd").at) return track;
  }
  return AZA_NONE;
}

static uint64_t difference(uint64_t a, uint64_t b) {
  return a > b ? a - b : b - a;
}

// The track's list of edits, and how long its samples say they are.
static bool edited_edges(AzaStr moov, uint64_t *lead, uint64_t *count) {
  AzaStr track = sound_track(moov);
  AzaStr list = mp4_find(track, "edts.elst");
  if (list.length < 8) return false;
  bool wide = list.at[0] == 1;
  size_t each = wide ? 20 : 12;
  uint64_t length = 0;
  bool found = false;
  // The first one that isn't an empty stretch.
  for (size_t at = 8; !found && at + each <= list.length; at += each) {
    length = wide ? aza_be64(list.at + at) : aza_be32(list.at + at);
    *lead = wide ? aza_be64(list.at + at + 8) : aza_be32(list.at + at + 4);
    found = *lead != (wide ? UINT64_MAX : UINT32_MAX);
  }
  uint32_t movie = 0;
  uint32_t media = 0;
  AzaStr times = mp4_find(track, "mdia.minf.stbl.stts");
  if (!found || !scale_of(mp4_find(moov, "mvhd"), &movie) || !scale_of(mp4_find(track, "mdia.mdhd"), &media) || times.length < 8) return false;
  if (movie == 0) movie = 1;
  uint64_t all = 0;
  for (size_t at = 8; at + 8 <= times.length; at += 8) all += (uint64_t)aza_be32(times.at + at) * aza_be32(times.at + at + 4);
  // The list counts in the movie's own time, often milliseconds: where that says the same as the samples do,
  // they're the exact ones.
  double scaled = round((double)length * media / movie);
  uint64_t said = scaled < 0x1p63 ? (uint64_t)scaled : 0;
  uint64_t there = all > *lead ? all - *lead : 0;
  if (length == 0) said = 0;
  if (said && there) *count = difference(said, there) <= 2 * media / movie + 1 || there < said ? there : said;
  else *count = said ? said : there;
  return true;
}

bool mp4_edges(AzaStr moov, uint64_t *lead, uint64_t *count) {
  uint64_t before = 0;
  uint64_t in = 0;
  if (!itunes_edges(moov, &before, &in)) {
    before = 0;
    in = 0;
    if (!edited_edges(moov, &before, &in)) return false;
  }
  // Further than any song goes: nothing that was meant.
  if (before > INT64_MAX / 4 || in > INT64_MAX / 4) return false;
  *lead = before;
  *count = in;
  return true;
}

// ---- packets --------------------------------------------------------------------------------------

typedef struct {
  uint64_t offset;
  uint32_t size;
  uint32_t time;  // that it takes
} Sample;

typedef struct {
  Box box;
  AzaBuf moov;
  AzaBuf setup;
  AzaBuf packet;
  // The whole file's, or a fragment's.
  AZA_LIST(Sample) samples;
  size_t next;
  int64_t start;  // the time of the first of them
  int64_t at;     // and of the next
  uint32_t track;
  bool fragmented;
  uint64_t first_fragment;
  uint64_t after;  // where the next atom to look at begins
  uint32_t usual_time;
  uint32_t usual_size;
} Mp4;

static AzaStr table(AzaStr atom, size_t each, uint32_t *count) {
  if (atom.length < 8) return *count = 0, AZA_NONE;
  AzaStr rows = aza_from(atom, 8);
  uint32_t said = aza_be32(atom.at + 4);
  *count = said < rows.length / each ? said : (uint32_t)(rows.length / each);
  return rows;
}

// Puts together what the tables say: which chunk a packet is in, where that is, how long it is and takes.
static bool read_tables(Mp4 *mp4, AzaStr stbl) {
  AzaStr sizes = mp4_find(stbl, "stsz");
  if (sizes.length < 12) return true;  // a file of fragments has none
  uint32_t each = aza_be32(sizes.at + 4);
  uint32_t count = aza_be32(sizes.at + 8);
  sizes = aza_from(sizes, 12);
  if (!each && count > sizes.length / 4) count = (uint32_t)(sizes.length / 4);
  uint32_t chunk_count = 0;
  bool wide = false;
  AzaStr chunks = table(mp4_find(stbl, "stco"), 4, &chunk_count);
  if (!chunks.at) {
    chunks = table(mp4_find(stbl, "co64"), 8, &chunk_count);
    wide = true;
  }
  uint32_t group_count = 0;
  uint32_t time_count = 0;
  AzaStr groups = table(mp4_find(stbl, "stsc"), 12, &group_count);
  AzaStr times = table(mp4_find(stbl, "stts"), 8, &time_count);
  if (count == 0) return true;
  if (count > SAMPLES_MOST || group_count == 0) return false;
  uint32_t group = 0;
  uint32_t row = 0;
  uint32_t left = 0;
  uint32_t time = 0;
  for (uint32_t chunk = 0; chunk < chunk_count && mp4->samples.count < count; chunk++) {
    while (group + 1 < group_count && aza_be32(groups.at + (size_t)(group + 1) * 12) <= chunk + 1) group++;
    uint32_t in = aza_be32(groups.at + (size_t)group * 12 + 4);
    uint64_t offset = wide ? aza_be64(chunks.at + (size_t)chunk * 8) : aza_be32(chunks.at + (size_t)chunk * 4);
    for (uint32_t i = 0; i < in && mp4->samples.count < count; i++) {
      for (; left == 0 && row < time_count; row++) {
        left = aza_be32(times.at + (size_t)row * 8);
        time = aza_be32(times.at + (size_t)row * 8 + 4);
      }
      if (left == 0) return true;
      left--;
      uint32_t size = each ? each : aza_be32(sizes.at + mp4->samples.count * 4);
      AZA_PUSH(&mp4->samples, ((Sample){offset, size, time}));
      offset += size;
    }
  }
  return true;
}

enum { RUN_OFFSET = 1, RUN_FIRST = 4, RUN_TIME = 0x100, RUN_SIZE = 0x200, RUN_FLAGS = 0x400, RUN_SHIFT = 0x800 };

static bool read_run(Mp4 *mp4, AzaStr run, uint64_t base, uint64_t *offset, uint32_t usual_time, uint32_t usual_size) {
  if (run.length < 8) return false;
  uint32_t flags = aza_be32(run.at) & 0xffffff;
  uint32_t count = aza_be32(run.at + 4);
  size_t at = 8;
  if (flags & RUN_OFFSET) {
    if (run.length < at + 4) return false;
    *offset = base + (uint64_t)(int64_t)(int32_t)aza_be32(run.at + at);
    at += 4;
  }
  if (flags & RUN_FIRST) at += 4;
  size_t each = (flags & RUN_TIME ? 4u : 0u) + (flags & RUN_SIZE ? 4u : 0u) + (flags & RUN_FLAGS ? 4u : 0u) + (flags & RUN_SHIFT ? 4u : 0u);
  if (at > run.length || (each && count > (run.length - at) / each) || mp4->samples.count + count > SAMPLES_MOST / 64) return false;
  for (uint32_t i = 0; i < count; i++) {
    const char *row = run.at + at + i * each;
    Sample sample = {*offset, usual_size, usual_time};
    if (flags & RUN_TIME) sample.time = aza_be32(row), row += 4;
    if (flags & RUN_SIZE) sample.size = aza_be32(row);
    AZA_PUSH(&mp4->samples, sample);
    *offset += sample.size;
  }
  return true;
}

static bool read_fragment(Mp4 *mp4, AzaStr moof, uint64_t start) {
  uint32_t name = 0;
  AzaStr traf;
  while (mp4_atom(&moof, &name, &traf)) {
    AzaStr head = name == ATOM('t', 'r', 'a', 'f') ? mp4_find(traf, "tfhd") : AZA_NONE;
    if (head.length < 8 || aza_be32(head.at + 4) != mp4->track) continue;
    uint32_t flags = aza_be32(head.at) & 0xffffff;
    uint32_t values[5] = {0, 0, mp4->usual_time, mp4->usual_size, 0};
    uint64_t base = start;
    size_t at = 8;
    static const uint32_t FLAGS[5] = {0x1, 0x2, 0x8, 0x10, 0x20};
    for (int i = 0; i < 5; i++) {
      size_t size = i == 0 ? 8 : 4;
      if (!(flags & FLAGS[i])) continue;
      if (head.length < at + size) return false;
      if (i == 0) base = aza_be64(head.at + at);
      else values[i] = aza_be32(head.at + at);
      at += size;
    }
    uint64_t offset = base;
    AzaStr run;
    while (mp4_atom(&traf, &name, &run)) {
      if (name == ATOM('t', 'r', 'u', 'n') && !read_run(mp4, run, base, &offset, values[2], values[3])) return false;
    }
  }
  return true;
}

typedef struct {
  uint32_t name;
  uint64_t start;
  uint64_t body;
  uint64_t end;  // UINT64_MAX: as far as the file goes
} Top;

static bool read_top(Reader *reader, uint64_t at, Top *top) {
  uint8_t head[16];
  reader_seek(reader, at);
  if (!reader_read(reader, head, 8)) return false;
  uint64_t size = aza_be32(head);
  *top = (Top){.name = aza_be32(head + 4), .start = at, .body = at + 8, .end = UINT64_MAX};
  if (size == 1) {
    if (!reader_read(reader, head + 8, 8)) return false;
    size = aza_be64(head + 8);
    top->body = at + 16;
  }
  if (size == 0) return true;
  if (size < top->body - at || size > INT64_MAX - at) return false;
  top->end = at + size;
  return true;
}

static bool read_whole(Reader *reader, const Top *top, AzaBuf *into) {
  uint64_t end = top->end;
  if (end == UINT64_MAX) end = reader_length(reader);
  if (end < top->body || end - top->body > MOOV_MOST) return false;
  aza_clear(into);
  // As it comes, since a damaged file may say anything.
  uint64_t left = end - top->body;
  reader_seek(reader, top->body);
  while (left) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, left < READER_LOOK ? (size_t)left : READER_LOOK, &got);
    if (!b || got == 0) return false;
    aza_add(into, aza_bytes(b, got));
    reader->next += got;
    left -= got;
  }
  return true;
}

// The next fragment's packets. False when there's none, or it broke.
static bool next_fragment(Mp4 *mp4) {
  AzaBuf moof = {0};
  bool found = false;
  Top top;
  while (!found && mp4->fragmented && mp4->after != UINT64_MAX && read_top(mp4->box.reader, mp4->after, &top)) {
    mp4->after = top.end;
    if (top.name != ATOM('m', 'o', 'o', 'f')) continue;
    if (!read_whole(mp4->box.reader, &top, &moof)) break;
    mp4->samples.count = 0;
    mp4->next = 0;
    mp4->start = mp4->at;
    read_fragment(mp4, aza_all(&moof), top.start);
    found = mp4->samples.count > 0;
  }
  aza_free(&moof);
  return found;
}

static Took mp4_next(Box *box, Packet *packet, AzaError *error) {
  Mp4 *mp4 = (Mp4 *)box;
  while (mp4->next == mp4->samples.count) {
    if (next_fragment(mp4)) continue;
    if (!reader_broke(box->reader)) return ENDED;
    return aza_failed_with(error, box->reader->broke), BROKE;
  }
  const Sample *sample = &mp4->samples.items[mp4->next];
  aza_clear(&mp4->packet);
  if (sample->size > PACKET_MOST) return aza_fail(error, AZA_MALFORMED, "the file is damaged"), BROKE;
  uint32_t left = sample->size;
  reader_seek(box->reader, sample->offset);
  while (left) {
    size_t got = 0;
    const uint8_t *b = reader_look(box->reader, left < READER_LOOK ? left : READER_LOOK, &got);
    if (!b) return aza_failed_with(error, box->reader->broke), BROKE;
    if (got == 0) return ENDED;
    aza_add(&mp4->packet, aza_bytes(b, got));
    box->reader->next += got;
    left -= (uint32_t)got;
  }
  *packet = (Packet){.at = mp4->at, .data = aza_all(&mp4->packet)};
  mp4->next++;
  mp4->at += sample->time;
  return TOOK;
}

static bool mp4_seek(Box *box, int64_t to, AzaError *error) {
  Mp4 *mp4 = (Mp4 *)box;
  mp4->next = 0;
  mp4->at = mp4->start;
  if (to < mp4->start) {
    // Back to the first fragment.
    mp4->samples.count = 0;
    mp4->at = 0;
    mp4->start = 0;
    mp4->after = mp4->first_fragment;
  }
  for (;;) {
    for (; mp4->next < mp4->samples.count; mp4->next++) {
      uint32_t time = mp4->samples.items[mp4->next].time;
      if (mp4->at + time > to) return true;
      mp4->at += time;
    }
    if (next_fragment(mp4)) continue;
    if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
    return aza_fail(error, AZA_FAILED, "that's past the end of the song");
  }
}

static void mp4_close(Box *box) {
  Mp4 *mp4 = (Mp4 *)box;
  aza_free(&mp4->moov);
  aza_free(&mp4->setup);
  aza_free(&mp4->packet);
  free(mp4->samples.items);
  free(mp4);
}

// ---- what kind of sound ---------------------------------------------------------------------------

// A descriptor of MPEG-4 systems: a tag, and a length of seven bits a byte.
static bool descriptor(AzaStr *rest, uint8_t *tag, AzaStr *body) {
  if (rest->length < 2) return false;
  *tag = (uint8_t)rest->at[0];
  size_t length = 0;
  size_t at = 1;
  for (int i = 0; i < 4 && at < rest->length; i++) {
    uint8_t b = (uint8_t)rest->at[at++];
    length = length << 7 | (b & 127);
    if (!(b & 128)) break;
  }
  *body = aza_upto(aza_from(*rest, at), length);
  *rest = aza_from(*rest, at + body->length);
  return true;
}

// The codec, and its own header, out of an `esds`.
static bool read_esds(Mp4 *mp4, AzaStr esds) {
  uint8_t tag = 0;
  AzaStr body;
  AzaStr rest = aza_from(esds, 4);
  if (!descriptor(&rest, &tag, &body) || tag != 3 || body.length < 3) return false;
  uint8_t flags = (uint8_t)body.at[2];
  size_t skip = 3 + (flags & 0x80 ? 2u : 0u) + (flags & 0x20 ? 2u : 0u);
  if (flags & 0x40) skip += body.length > skip ? 1u + (uint8_t)body.at[skip] : 0;
  rest = aza_from(body, skip);
  while (descriptor(&rest, &tag, &body) && tag != 4) {
  }
  if (tag != 4 || body.length < 13) return false;
  uint8_t kind = (uint8_t)body.at[0];
  rest = aza_from(body, 13);
  if (kind == 0x69 || kind == 0x6b) {
    mp4->box.sound.codec = CODEC_MP3;
    return true;
  }
  if (kind != 0x40 && !(kind >= 0x66 && kind <= 0x68)) return false;
  mp4->box.sound.codec = CODEC_AAC;
  mp4->box.sound.warmup = 2048;
  while (descriptor(&rest, &tag, &body)) {
    if (tag == 5) aza_add(&mp4->setup, body);
  }
  return mp4->setup.length >= 2;
}

// Opus says the same in an MP4 file as in Ogg, with its bytes the other way around.
static bool read_dops(Mp4 *mp4, AzaStr dops) {
  if (dops.length < 11) return false;
  uint8_t head[19] = "OpusHead\1";
  head[9] = (uint8_t)dops.at[1];
  uint16_t skip = aza_be16(dops.at + 2);
  memcpy(head + 10, &skip, 2);
  aza_put_le32(head + 12, aza_be32(dops.at + 4));
  memcpy(head + 16, dops.at + 8, 2);
  head[18] = (uint8_t)dops.at[10];
  aza_add(&mp4->setup, aza_bytes(head, 19));
  aza_add(&mp4->setup, aza_from(dops, 11));
  mp4->box.sound.codec = CODEC_OPUS;
  mp4->box.sound.rate = 48000;
  mp4->box.sound.channels = head[9];
  mp4->box.sound.warmup = 1 << 16;
  return true;
}

static bool read_pcm(Sound *sound, uint32_t kind, uint32_t size, uint32_t version, uint32_t flags) {
  sound->codec = CODEC_PCM;
  sound->pcm = PCM_INT;
  sound->bits = size;
  switch (kind) {
    case ATOM('t', 'w', 'o', 's'): sound->big = true; return true;
    case ATOM('s', 'o', 'w', 't'): return true;
    case ATOM('r', 'a', 'w', ' '): sound->pcm = PCM_UNSIGNED; return size == 8;
    case ATOM('i', 'n', '2', '4'): sound->big = true; sound->bits = 24; return true;
    case ATOM('i', 'n', '3', '2'): sound->big = true; sound->bits = 32; return true;
    case ATOM('f', 'l', '3', '2'): sound->big = true; sound->pcm = PCM_FLOAT; sound->bits = 32; return true;
    case ATOM('f', 'l', '6', '4'): sound->big = true; sound->pcm = PCM_FLOAT; sound->bits = 64; return true;
    case ATOM('a', 'l', 'a', 'w'): sound->pcm = PCM_ALAW; sound->bits = 8; return true;
    case ATOM('u', 'l', 'a', 'w'): sound->pcm = PCM_MULAW; sound->bits = 8; return true;
    case ATOM('l', 'p', 'c', 'm'):
      if (version != 2) return false;
      sound->pcm = flags & 1 ? PCM_FLOAT : flags & 4 ? PCM_INT : PCM_UNSIGNED;
      sound->big = flags & 2;
      return true;
    default: return false;
  }
}

static bool read_entry(Mp4 *mp4, AzaStr stsd) {
  uint32_t kind = 0;
  AzaStr entry;
  AzaStr rest = aza_from(stsd, 8);
  if (!mp4_atom(&rest, &kind, &entry) || entry.length < 28) return false;
  Sound *sound = &mp4->box.sound;
  uint32_t version = aza_be16(entry.at + 8);
  uint32_t size = aza_be16(entry.at + 18);
  uint32_t flags = 0;
  sound->channels = aza_be16(entry.at + 16);
  sound->rate = aza_be32(entry.at + 24) >> 16;
  size_t head = 28;
  if (version == 1) head = 44;
  if (version == 2) {
    if (entry.length < 64) return false;
    uint64_t bits = aza_be64(entry.at + 32);
    double rate;
    memcpy(&rate, &bits, 8);
    if (!(rate >= 1 && rate <= UINT32_MAX)) return false;
    sound->rate = (uint32_t)rate;
    sound->channels = aza_be32(entry.at + 40);
    size = aza_be32(entry.at + 48);
    flags = aza_be32(entry.at + 52);
    head = 64;
  }
  AzaStr more = aza_from(entry, head);
  AzaStr wave = mp4_find(more, "wave");
  AzaStr esds = mp4_find(more, "esds");
  if (!esds.at) esds = mp4_find(wave, "esds");
  if (kind == ATOM('m', 'p', '4', 'a') && esds.at) return read_esds(mp4, esds);
  if (kind == ATOM('.', 'm', 'p', '3')) return sound->codec = CODEC_MP3, true;
  if (kind == ATOM('a', 'l', 'a', 'c')) {
    AzaStr cookie = mp4_find(more, "alac");
    if (!cookie.at) cookie = mp4_find(wave, "alac");
    cookie = aza_from(cookie, 4);
    if (cookie.length < 24) return false;
    aza_add(&mp4->setup, cookie);
    sound->codec = CODEC_ALAC;
    sound->bits = (uint8_t)cookie.at[5];
    sound->channels = (uint8_t)cookie.at[9];
    sound->rate = aza_be32(cookie.at + 20);
    return true;
  }
  if (kind == ATOM('f', 'L', 'a', 'C')) {
    FlacInfo info;
    AzaStr block = aza_from(mp4_find(more, "dfLa"), 8);
    if (!flac_info(block, &info)) return false;
    aza_add(&mp4->setup, aza_upto(block, 34));
    sound->codec = CODEC_FLAC;
    sound->rate = info.rate;
    sound->channels = info.channels;
    return true;
  }
  if (kind == ATOM('O', 'p', 'u', 's')) return read_dops(mp4, mp4_find(more, "dOps"));
  if (!read_pcm(sound, kind, size, version, flags) || sound->channels == 0 || sound->channels > 32) return false;
  return sound->bits >= 8 && sound->bits <= 64 && sound->bits % 8 == 0;
}

// The first track that is sound we know.
static bool read_track(Mp4 *mp4, AzaStr moov) {
  uint32_t name = 0;
  uint32_t scale = 0;
  AzaStr track;
  AzaStr atoms = moov;
  while (mp4_atom(&atoms, &name, &track)) {
    if (name != ATOM('t', 'r', 'a', 'k')) continue;
    AzaStr handler = mp4_find(track, "mdia.hdlr");
    AzaStr head = mp4_find(track, "tkhd");
    size_t id = head.length && head.at[0] == 1 ? 20 : 12;
    if (handler.length < 12 || memcmp(handler.at + 8, "soun", 4) != 0 || head.length < id + 4) continue;
    if (!scale_of(mp4_find(track, "mdia.mdhd"), &scale) || scale == 0) continue;
    AzaStr stbl = mp4_find(track, "mdia.minf.stbl");
    aza_clear(&mp4->setup);
    if (!read_entry(mp4, mp4_find(stbl, "stsd")) || mp4->box.sound.rate == 0) continue;
    mp4->track = aza_be32(head.at + id);
    mp4->box.sound.tick = 1.0 / scale;
    return read_tables(mp4, stbl);
  }
  return false;
}

static void read_usual(Mp4 *mp4, AzaStr moov) {
  AzaStr mvex = mp4_find(moov, "mvex");
  mp4->fragmented = mvex.at != NULL;
  uint32_t name = 0;
  AzaStr trex;
  while (mp4_atom(&mvex, &name, &trex)) {
    if (name != ATOM('t', 'r', 'e', 'x') || trex.length < 20 || aza_be32(trex.at + 4) != mp4->track) continue;
    mp4->usual_time = aza_be32(trex.at + 12);
    mp4->usual_size = aza_be32(trex.at + 16);
  }
}

static void find_edges(Mp4 *mp4, AzaStr moov) {
  Sound *sound = &mp4->box.sound;
  uint64_t count = 0;
  double all = 0;
  for (size_t i = 0; i < mp4->samples.count; i++) all += mp4->samples.items[i].time;
  sound->end = NO_END;
  sound->lead = 0;
  if (mp4_edges(moov, &sound->lead, &count) && count) sound->end = sound->lead + count;
  // The Rust's frames before an Opus song are those its header says.
  if (sound->codec == CODEC_OPUS) {
    sound->lead = aza_le16(mp4->setup.at + 10);
    sound->end = NO_END;
  }
  uint64_t frames = (uint64_t)llround(all * sound->tick * sound->rate);
  sound->total = sound->end != NO_END ? count : frames > sound->lead ? frames - sound->lead : 0;
}

Box *box_mp4(Reader *reader, AzaError *error) {
  Mp4 *mp4 = AZA_NEW(Mp4);
  mp4->box = (Box){.next = mp4_next, .seek = mp4_seek, .close = mp4_close, .reader = reader};
  uint64_t at = reader_at(reader);
  uint64_t fragment = 0;
  bool found = false;
  Top top;
  for (int i = 0; i < TOP_MOST && !found && at != UINT64_MAX && read_top(reader, at, &top); i++) {
    if (top.name == ATOM('m', 'o', 'o', 'f') && !fragment) fragment = top.start;
    if (top.name == ATOM('m', 'o', 'o', 'v')) found = read_whole(reader, &top, &mp4->moov);
    at = top.end;
  }
  AzaStr moov = aza_all(&mp4->moov);
  if (!found || !read_track(mp4, moov)) {
    box_failed(reader, error, "there's no sound in the file that can be played");
    mp4_close(&mp4->box);
    return NULL;
  }
  read_usual(mp4, moov);
  find_edges(mp4, moov);
  mp4->first_fragment = fragment ? fragment : at;
  mp4->after = mp4->first_fragment;
  mp4->box.sound.setup = aza_all(&mp4->setup);
  aza_free(&mp4->moov);
  return &mp4->box;
}
