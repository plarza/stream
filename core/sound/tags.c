// What a file says of itself: its tags, how long it is and how good. Nothing in it is ever changed.
//
// Files are full of tags that aren't as they should be. What can't be read is left out; the rest counts.
#include <math.h>
#include <stdlib.h>
#include <zlib.h>

#include "inside.h"

enum { TAG_MOST = 1 << 28, COVER_LEAST = 64, FRONT = 3, ID3V1 = 128 };

// ---- what's found ---------------------------------------------------------------------------------

typedef enum { NOTHING, TITLE, ARTIST, ALBUM_ARTIST, ALBUM, TRACK, DISC, DATE, YEAR, GAIN, PEAK, LYRICS, UNSYNCED, PICTURE } Field;

typedef struct {
  Field field;
  AzaStr name;  // as the tag calls it: the same name again takes its place
  AzaStr value;
  uint32_t picture;  // of what
} Item;

typedef struct {
  bool there;
  AZA_LIST(Item) items;
} Tag;

typedef enum { ID3V2_TAG, ID3V1_TAG, APE_TAG, VORBIS_TAG, MP4_TAG, RIFF_TAG, AIFF_TAG, TAGS } TagKind;

typedef struct {
  Reader reader;
  uint64_t length;
  AzaArena scratch;
  Tag tags[TAGS];
  const char *kind;  // "FLAC"
  uint32_t bits;     // 0: it doesn't say
  uint32_t rate;
  uint32_t kbps;
  uint64_t ms;
} Look;

typedef struct {
  const char *name;
  Field field;
} Name;

static bool same_letters(AzaStr a, const char *b) {
  return a.length == strlen(b) && strncasecmp(a.at, b, a.length) == 0;
}

static Field field_of(const Name *names, AzaStr name) {
  for (; names->name; names++) {
    if (same_letters(name, names->name)) return names->field;
  }
  return NOTHING;
}

static void add_item(Tag *tag, Item item) {
  if (item.field != NOTHING) AZA_PUSH(&tag->items, item);
}

// A name is there once: the later one counts, unless it's empty and the one before wasn't.
static void put_item(Tag *tag, Item item) {
  if (item.field == NOTHING) return;
  for (size_t i = 0; i < tag->items.count; i++) {
    Item *before = &tag->items.items[i];
    if (before->field != item.field || !aza_same(before->name, item.name)) continue;
    if (item.value.length == 0 && before->value.length) return;
    memmove(before, before + 1, (tag->items.count - i - 1) * sizeof(Item));
    tag->items.count--;
    break;
  }
  AZA_PUSH(&tag->items, item);
}

// The first; several values in one are divided by a 0, and the first of those counts.
static AzaStr value_of(const Tag *tag, Field field) {
  for (size_t i = 0; i < tag->items.count; i++) {
    AzaStr value = tag->items.items[i].value;
    if (tag->items.items[i].field == field) return field == PICTURE ? value : aza_upto(value, strnlen(value.at ? value.at : "", value.length));
  }
  return AZA_NONE;
}

// Bytes of the file: fewer at its end.
static AzaStr piece(Look *look, uint64_t at, uint64_t length) {
  if (at >= look->length) return AZA_STR("");
  if (length > look->length - at) length = look->length - at;
  if (length > TAG_MOST) return AZA_STR("");
  char *bytes = aza_put(&look->scratch, (size_t)length + 1);
  reader_seek(&look->reader, at);
  return reader_read(&look->reader, bytes, (size_t)length) ? aza_bytes(bytes, (size_t)length) : AZA_STR("");
}

static uint64_t rounded(uint64_t a, uint64_t b) {
  return b ? (a + b / 2) / b : 0;
}

// ---- text -----------------------------------------------------------------------------------------

typedef enum { LATIN1, UTF16, UTF16_BIG, UTF8 } Encoding;

static AzaStr without_nulls(AzaStr text) {
  while (text.length && text.at[text.length - 1] == 0) text.length--;
  return text;
}

static AzaStr keep_text(Look *look, AzaBuf *buf) {
  AzaStr kept = aza_put_str(&look->scratch, without_nulls(aza_all(buf)));
  aza_free(buf);
  return kept;
}

static AzaStr from_latin1(Look *look, AzaStr bytes) {
  AzaBuf buf = {0};
  for (size_t i = 0; i < bytes.length; i++) aza_add_char(&buf, (uint8_t)bytes.at[i]);
  return keep_text(look, &buf);
}

// `big` is what it is when no mark says so. There may be marks in the middle: several texts, one after another.
static AzaStr from_utf16(Look *look, AzaStr bytes, bool big) {
  AzaBuf buf = {0};
  uint32_t high = 0;
  for (size_t i = 0; i + 2 <= bytes.length; i += 2) {
    uint32_t unit = big ? aza_be16(bytes.at + i) : aza_le16(bytes.at + i);
    if (unit == 0xfeff || unit == 0xfffe) {
      if (unit == 0xfffe) big = !big;
      continue;
    }
    if (high) {
      bool pair = unit >= 0xdc00 && unit < 0xe000;
      aza_add_char(&buf, pair ? 0x10000 + ((high - 0xd800) << 10) + (unit - 0xdc00) : 0xfffd);
      high = 0;
      if (pair) continue;
    }
    if (unit >= 0xd800 && unit < 0xdc00) high = unit;
    else aza_add_char(&buf, unit >= 0xdc00 && unit < 0xe000 ? 0xfffd : unit);
  }
  return keep_text(look, &buf);
}

static AzaStr decode(Look *look, AzaStr bytes, Encoding encoding) {
  switch (encoding) {
    case LATIN1: return from_latin1(look, bytes);
    case UTF16: return from_utf16(look, bytes, false);
    case UTF16_BIG: return from_utf16(look, bytes, true);
    default: return aza_is_utf8(bytes) ? without_nulls(bytes) : from_latin1(look, bytes);
  }
}

// Up to the 0 that ends it, which `rest` moves past.
static AzaStr ended_text(AzaStr *rest, Encoding encoding) {
  size_t wide = encoding == UTF16 || encoding == UTF16_BIG ? 2 : 1;
  size_t length = 0;
  while (length + wide <= rest->length && (rest->at[length] || (wide == 2 && rest->at[length + 1]))) length += wide;
  AzaStr text = aza_upto(*rest, length);
  *rest = aza_from(*rest, length + wide);
  return text;
}

// ---- numbers and dates ----------------------------------------------------------------------------

static bool whole_number(AzaStr text, uint32_t *out) {
  uint64_t n = 0;
  if (text.length > 1 && text.at[0] == '+') text = aza_from(text, 1);
  if (!aza_uint(text, &n) || n > UINT32_MAX) return false;
  *out = (uint32_t)n;
  return true;
}

// Digits, where a space may stand for a 0. False when it's something else; `count` 0 when there's nothing.
static bool date_part(AzaStr *rest, bool after_mark, const char *marks, size_t size, size_t *count, uint32_t *value) {
  *count = 0;
  if (rest->length == 0) return true;
  if (after_mark) {
    char mark = rest->at[0];
    *rest = aza_from(*rest, 1);
    if (!strchr(marks, mark) || mark == 0) return true;
  }
  if (rest->length < size) return true;
  bool any = false;
  size_t i = 0;
  *value = 0;
  for (; i < size; i++) {
    char c = rest->at[i];
    if (c == ' ') continue;
    if (c < '0' || c > '9') {
      if (after_mark && strchr("-.T:", c) && c) break;
      return false;
    }
    *value = *value * 10 + (uint32_t)(c - '0');
    any = true;
  }
  if (!any) return true;
  *rest = aza_from(*rest, i);
  *count = i;
  return true;
}

// "2019", "2019-05-17T10:00": the year of what is a date as a whole, or 0.
static uint32_t year_of(AzaStr date) {
  static const struct {
    const char *marks;
    uint32_t most;
  } PARTS[5] = {{"-.", 12}, {"-.", 31}, {"T", 23}, {":", 59}, {":", 59}};
  while (date.length && strchr(" \t\n\f\r", date.at[0]) && date.at[0]) date = aza_from(date, 1);
  date = aza_upto(date, 19);
  bool marks = false;
  for (size_t i = 0; i < date.length; i++) marks = marks || date.at[i] == '-' || date.at[i] == '.' || date.at[i] == ':';
  size_t count = 0;
  uint32_t year = 0;
  if (!date_part(&date, false, "", 4, &count, &year) || count != 4) return 0;
  for (int i = 0; i < 5 && date.length; i++) {
    uint32_t value = 0;
    if (!date_part(&date, marks || i == 2, PARTS[i].marks, 2, &count, &value)) return 0;
    if (count == 0) break;
  }
  return year;
}

// ---- ID3v2 ----------------------------------------------------------------------------------------

static const Name ID3_NAMES[] = {
    {"TIT2", TITLE}, {"TT2", TITLE}, {"TPE1", ARTIST}, {"TP1", ARTIST}, {"TPE2", ALBUM_ARTIST}, {"TP2", ALBUM_ARTIST}, {"TALB", ALBUM}, {"TAL", ALBUM},
    {"TRCK", TRACK}, {"TRK", TRACK}, {"TPOS", DISC}, {"TPA", DISC}, {"TDRC", DATE}, {"TYER", DATE}, {"TYE", DATE}, {"TRD", DATE}, {0},
};
static const Name ID3_OWN_NAMES[] = {
    {"ALBUMARTIST", ALBUM_ARTIST}, {"ALBUM ARTIST", ALBUM_ARTIST}, {"REPLAYGAIN_TRACK_GAIN", GAIN}, {"REPLAYGAIN_TRACK_PEAK", PEAK}, {0},
};

static uint32_t seven_bits(uint32_t n) {
  return (n >> 24 & 127) << 21 | (n >> 16 & 127) << 14 | (n >> 8 & 127) << 7 | (n & 127);
}

// Takes out the zeros that were put behind every 255, so that nothing looks like the start of a frame of MP3.
static AzaStr synchronized(Look *look, AzaStr bytes) {
  char *out = aza_put(&look->scratch, bytes.length + 1);
  size_t count = 0;
  for (size_t i = 0; i < bytes.length; i++) {
    out[count++] = bytes.at[i];
    if ((uint8_t)bytes.at[i] == 255 && i + 1 < bytes.length && bytes.at[i + 1] == 0) i++;
  }
  return aza_bytes(out, count);
}

static AzaStr inflated(Look *look, AzaStr bytes, uint32_t size) {
  if (size > TAG_MOST) return AZA_STR("");
  char *out = aza_put(&look->scratch, (size_t)size + 1);
  uLongf length = size;
  return uncompress((Bytef *)out, &length, (const Bytef *)bytes.at, bytes.length) == Z_OK ? aza_bytes(out, length) : AZA_STR("");
}

static void take_picture(Look *look, Tag *tag, AzaStr body, uint32_t version) {
  if (body.length < 2) return;
  Encoding encoding = (Encoding)(body.at[0] & 3);
  AzaStr rest = aza_from(body, 1);
  if (version == 2) rest = aza_from(rest, 3);
  else ended_text(&rest, LATIN1);
  if (rest.length == 0) return;
  uint32_t what = (uint8_t)rest.at[0];
  rest = aza_from(rest, 1);
  AzaStr said = decode(look, ended_text(&rest, encoding), encoding);
  AzaStr name = aza_put_format(&look->scratch, "%u %.*s", what, AZA_ARG(said));
  put_item(tag, (Item){.field = PICTURE, .name = name, .value = rest, .picture = what});
}

// `named`: a text with a name of its own before it, as in TXXX; or a language too, as in USLT.
static void take_text(Look *look, Tag *tag, AzaStr id, AzaStr body, bool named, bool spoken) {
  if (body.length < 1 || (uint8_t)body.at[0] > UTF8) return;
  Encoding encoding = (Encoding)body.at[0];
  AzaStr rest = aza_from(body, 1);
  AzaStr name = id;
  Field field = spoken ? UNSYNCED : field_of(ID3_NAMES, id);
  if (named || spoken) {
    AzaStr language = spoken ? aza_upto(rest, 3) : AZA_STR("");
    if (spoken) rest = aza_from(rest, 3);
    AzaStr raw = ended_text(&rest, encoding);
    AzaStr said = decode(look, raw, encoding);
    // The mark may be on the name only.
    if (encoding == UTF16 && raw.length >= 2 && (uint8_t)raw.at[0] == 0xfe && (uint8_t)raw.at[1] == 0xff) encoding = UTF16_BIG;
    if (named) field = field_of(ID3_OWN_NAMES, said);
    name = aza_put_format(&look->scratch, "%.*s:%.*s", AZA_ARG(language), AZA_ARG(said));
  }
  if (field == NOTHING) return;
  put_item(tag, (Item){.field = field, .name = name, .value = decode(look, rest, encoding)});
}

static void take_frame(Look *look, Tag *tag, AzaStr id, AzaStr body, uint32_t version) {
  if (aza_same(id, AZA_STR("APIC")) || aza_same(id, AZA_STR("PIC"))) take_picture(look, tag, body, version);
  else if (aza_same(id, AZA_STR("TXXX")) || aza_same(id, AZA_STR("TXX"))) take_text(look, tag, id, body, true, false);
  else if (aza_same(id, AZA_STR("USLT")) || aza_same(id, AZA_STR("ULT"))) take_text(look, tag, id, body, false, true);
  else if (id.at[0] == 'T') take_text(look, tag, id, body, false, false);
}

enum { FLAG_GROUP = 1, FLAG_PACKED = 2, FLAG_SECRET = 4, FLAG_SPREAD = 8, FLAG_LENGTH = 16 };

static uint32_t flags_of(uint32_t flags, uint32_t version) {
  if (version == 3) return (flags & 0x80 ? FLAG_PACKED | FLAG_LENGTH : 0) | (flags & 0x40 ? FLAG_SECRET : 0) | (flags & 0x20 ? FLAG_GROUP : 0);
  return (flags & 0x40 ? FLAG_GROUP : 0) | (flags & 8 ? FLAG_PACKED | FLAG_LENGTH : 0) | (flags & 4 ? FLAG_SECRET : 0) | (flags & 2 ? FLAG_SPREAD : 0) | (flags & 1 ? FLAG_LENGTH : 0);
}

static void read_frames(Look *look, Tag *tag, AzaStr rest, uint32_t version, bool spread) {
  size_t head = version == 2 ? 6 : 10;
  while (rest.length > head && rest.at[0]) {
    AzaStr id = aza_upto(rest, version == 2 ? 3 : 4);
    // Some write a name of three letters where there are four now.
    if (id.at[id.length - 1] == 0) id.length--;
    uint32_t size = version == 2 ? aza_be32(rest.at + 2) & 0xffffff : aza_be32(rest.at + 4);
    if (version == 4) size = seven_bits(size);
    uint32_t flags = version == 2 ? 0 : flags_of(aza_be16(rest.at + 8), version);
    AzaStr body = aza_upto(aza_from(rest, head), size);
    rest = aza_from(rest, head + body.length);
    if (flags & FLAG_SECRET) body = aza_from(body, 1);
    if (flags & FLAG_GROUP) body = aza_from(body, 1);
    uint32_t whole = 0;
    if (flags & FLAG_LENGTH) {
      if (body.length < 4) continue;
      whole = version == 4 ? seven_bits(aza_be32(body.at)) : aza_be32(body.at);
      body = aza_from(body, 4);
    }
    if (body.length == 0 || flags & FLAG_SECRET) continue;
    if (version == 4 && (spread || flags & FLAG_SPREAD)) body = synchronized(look, body);
    if (flags & FLAG_PACKED) body = inflated(look, body, whole);
    if (body.length) take_frame(look, tag, id, body, version);
  }
}

// The tag at the start of `bytes`. Answers how long it is, 0 when there's none.
static uint64_t id3v2_length(AzaStr head) {
  if (head.length < 10 || memcmp(head.at, "ID3", 3) != 0) return 0;
  return 10ull + seven_bits(aza_be32(head.at + 6)) + ((uint8_t)head.at[5] & 0x10 && head.at[3] != 2 ? 10 : 0);
}

static void read_id3v2(Look *look, AzaStr bytes) {
  uint32_t version = (uint8_t)bytes.at[3];
  uint32_t flags = (uint8_t)bytes.at[5];
  AzaStr rest = aza_upto(aza_from(bytes, 10), seven_bits(aza_be32(bytes.at + 6)));
  if (version < 2 || version > 4 || (version == 2 && flags & 0x40)) return;
  Tag *tag = &look->tags[ID3V2_TAG];
  tag->there = true;
  bool spread = flags & 0x80;
  if (spread && version < 4) rest = synchronized(look, rest);
  if (version > 2 && flags & 0x40 && rest.length >= 4) {
    uint32_t more = aza_be32(rest.at);
    rest = aza_from(rest, version == 4 ? seven_bits(more) : (size_t)more + 4);
  }
  read_frames(look, tag, rest, version, spread);
}

static uint64_t find_id3v2(Look *look, uint64_t at) {
  uint64_t length = id3v2_length(piece(look, at, 10));
  if (length) read_id3v2(look, piece(look, at, length));
  return length;
}

// ---- ID3v1 ----------------------------------------------------------------------------------------

static AzaStr short_text(Look *look, const char *at, size_t room) {
  return from_latin1(look, aza_bytes(at, strnlen(at, room)));
}

// Answers whether it's there: the last 128 bytes then.
static bool find_id3v1(Look *look) {
  if (look->length < ID3V1) return false;
  AzaStr b = piece(look, look->length - ID3V1, ID3V1);
  if (b.length < ID3V1 || memcmp(b.at, "TAG", 3) != 0) return false;
  Tag *tag = &look->tags[ID3V1_TAG];
  tag->there = true;
  static const struct {
    Field field;
    uint8_t at;
    uint8_t size;
  } TEXTS[4] = {{TITLE, 3, 30}, {ARTIST, 33, 30}, {ALBUM, 63, 30}, {YEAR, 93, 4}};
  for (int i = 0; i < 4; i++) {
    AzaStr value = short_text(look, b.at + TEXTS[i].at, TEXTS[i].size);
    if (value.length) add_item(tag, (Item){.field = TEXTS[i].field, .value = value});
  }
  if (b.at[125] == 0 && b.at[126]) add_item(tag, (Item){.field = TRACK, .value = aza_put_format(&look->scratch, "%u", (uint8_t)b.at[126])});
  return true;
}

// ---- APE ------------------------------------------------------------------------------------------

static const Name APE_NAMES[] = {
    {"Title", TITLE}, {"Artist", ARTIST}, {"Album Artist", ALBUM_ARTIST}, {"ALBUMARTIST", ALBUM_ARTIST}, {"Album", ALBUM}, {"Track", TRACK}, {"Disc", DISC},
    {"Year", DATE}, {"REPLAYGAIN_TRACK_GAIN", GAIN}, {"REPLAYGAIN_TRACK_PEAK", PEAK}, {"Lyrics", LYRICS}, {"UnsyncedLyrics", UNSYNCED}, {0},
};

static void read_ape_items(Look *look, AzaStr rest, uint32_t count) {
  Tag *tag = &look->tags[APE_TAG];
  tag->there = true;
  for (uint32_t i = 0; i < count && rest.length > 8; i++) {
    uint32_t size = aza_le32(rest.at);
    uint32_t flags = aza_le32(rest.at + 4);
    rest = aza_from(rest, 8);
    AzaStr name = aza_upto(rest, strnlen(rest.at, rest.length));
    rest = aza_from(rest, name.length + 1);
    AzaStr value = aza_upto(rest, size);
    rest = aza_from(rest, size);
    Field field = field_of(APE_NAMES, name);
    if ((flags >> 1 & 3) != 0 || field == NOTHING || !aza_is_utf8(value)) continue;
    // Its names are the same in any case.
    put_item(tag, (Item){.field = field, .value = without_nulls(value)});
  }
}

// The one that ends at `end`. Answers where it begins, or `end`.
static uint64_t find_ape(Look *look, uint64_t end) {
  if (end < 32) return end;
  AzaStr foot = piece(look, end - 32, 32);
  if (foot.length < 32 || memcmp(foot.at, "APETAGEX", 8) != 0) return end;
  uint32_t size = aza_le32(foot.at + 12);
  if (size < 32 || size > end) return end;
  read_ape_items(look, piece(look, end - size, size - 32), aza_le32(foot.at + 16));
  uint64_t start = end - size;
  bool headed = aza_le32(foot.at + 8) == 2000 && start >= 32;
  return headed ? start - 32 : start;
}

// ---- MP3 and AAC ----------------------------------------------------------------------------------

// Where the music ends: before any tags there are behind it.
static uint64_t read_end(Look *look) {
  uint64_t end = look->length;
  if (find_id3v1(look)) end -= ID3V1;
  if (end >= 15) {
    AzaStr mark = piece(look, end - 15, 15);
    uint64_t size = 0;
    if (mark.length == 15 && memcmp(mark.at + 6, "LYRICS200", 9) == 0 && aza_uint(aza_upto(mark, 6), &size) && size + 15 <= end) end -= size + 15;
  }
  return find_ape(look, end);
}

static uint64_t past_zeros(Look *look, uint64_t at) {
  reader_seek(&look->reader, at);
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(&look->reader, 4096, &got);
    size_t i = 0;
    while (b && i < got && b[i] == 0) i++;
    if (!b || got == 0 || i < got) return reader_at(&look->reader) + i;
    look->reader.next += got;
  }
}

static bool alike(uint32_t a, uint32_t b) {
  return (a & 0xfffe0c00) == (b & 0xfffe0c00);
}

// The first frame from `at` on that another follows.
static bool first_frame(Look *look, uint64_t at, MpegHeader *header, uint64_t *start) {
  Reader *reader = &look->reader;
  reader_seek(reader, at);
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, READER_LOOK, &got);
    if (!b || got < 4) return false;
    size_t end = got < READER_LOOK ? got - 3 : got - 4096;
    for (size_t i = 0; i < end; i++) {
      const uint8_t *sync = memchr(b + i, 0xff, end - i);
      if (!sync) break;
      i = (size_t)(sync - b);
      uint32_t word = aza_be32(b + i);
      if (!mpeg_header(word, header)) continue;
      size_t next = i + header->size;
      if (next + 4 <= got ? !alike(word, aza_be32(b + next)) : next < got) continue;
      *start = reader_at(reader) + i;
      return true;
    }
    reader->next += end;
  }
}

// The last header there is before `end`, of those like the first.
static bool last_frame(Look *look, const MpegHeader *first, uint64_t end, MpegHeader *header, uint64_t *start) {
  while (end >= 4) {
    uint64_t from = end > READER_LOOK ? end - READER_LOOK : 0;
    size_t got = 0;
    reader_seek(&look->reader, from);
    const uint8_t *b = reader_look(&look->reader, (size_t)(end - from), &got);
    if (!b || got < 4) return false;
    for (size_t i = got - 3; i-- > 0;) {
      if (b[i] != 0xff || !mpeg_header(aza_be32(b + i), header)) continue;
      if (header->version != first->version || header->layer != first->layer || header->rate != first->rate) continue;
      *start = from + i;
      return true;
    }
    if (from == 0) return false;
    end = from + 3;
  }
  return false;
}

static void measure_mpeg(Look *look, const MpegHeader *first, uint64_t start, uint64_t end) {
  look->rate = first->rate;
  look->kbps = first->bitrate;
  size_t side = first->version == 10 ? (first->channels == 1 ? 17 : 32) : (first->channels == 1 ? 9 : 17);
  AzaStr note = piece(look, start + 4 + side, 32);
  uint32_t frames = 0;
  uint32_t bytes = 0;
  if (note.length == 32 && (memcmp(note.at, "Xing", 4) == 0 || memcmp(note.at, "Info", 4) == 0) && (note.at[7] & 3) == 3) {
    frames = aza_be32(note.at + 8);
    bytes = aza_be32(note.at + 12);
  } else if (note.length == 32 && memcmp(note.at, "VBRI", 4) == 0) {
    bytes = aza_be32(note.at + 10);
    frames = aza_be32(note.at + 14);
  }
  if (frames && bytes) {
    look->ms = rounded((uint64_t)first->frames * 1000 * frames, first->rate);
    look->kbps = look->ms ? (uint32_t)((uint64_t)bytes * 8 / look->ms) : first->bitrate;
    return;
  }
  MpegHeader last;
  uint64_t at = 0;
  if (last_frame(look, first, end, &last, &at) && at + last.size > start) look->ms = rounded((at + last.size - start) * 8, first->bitrate);
}

static bool look_at_mpeg(Look *look) {
  look->kind = "MP3";
  uint64_t at = past_zeros(look, 0);
  for (uint64_t more = 0; (more = find_id3v2(look, at)); at += more) {
  }
  AzaStr ape = piece(look, at, 32);
  if (ape.length == 32 && memcmp(ape.at, "APETAGEX", 8) == 0) {
    uint32_t size = aza_le32(ape.at + 12);
    read_ape_items(look, piece(look, at + 32, size), aza_le32(ape.at + 16));
    at += 32ull + size;
  }
  MpegHeader first;
  uint64_t start = 0;
  bool found = first_frame(look, at, &first, &start);
  if (found && !look->tags[ID3V2_TAG].there && start > 0) {
    // Behind something else that has no business there.
    AzaStr junk = piece(look, 0, start < 1024 ? start : 1024);
    ptrdiff_t mark = aza_find(junk, AZA_STR("ID3"));
    if (mark >= 0) find_id3v2(look, (uint64_t)mark);
  }
  uint64_t end = read_end(look);
  if (found) measure_mpeg(look, &first, start, end);
  return found;
}

static bool look_at_aac(Look *look) {
  static const uint32_t RATES[16] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
  look->kind = "AUDIO";
  uint64_t bytes = look->length;
  uint64_t at = past_zeros(look, 0);
  for (uint64_t more = 0; (more = find_id3v2(look, at)); at += more) bytes -= more - 10;
  if (find_id3v1(look)) bytes -= ID3V1;
  uint64_t sum = 0;
  uint64_t count = 0;
  uint32_t first = 0;
  reader_seek(&look->reader, at);
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(&look->reader, 1 << 14, &got);
    if (!b || got < 7) break;
    uint32_t size = (uint32_t)(b[3] & 3) << 11 | (uint32_t)b[4] << 3 | b[5] >> 5;
    bool frame = b[0] == 0xff && (b[1] & 0xf6) == 0xf0 && size >= 7 && RATES[b[2] >> 2 & 15] && (!count || alike(first, aza_be32(b)));
    if (frame && size + 4 > got) break;
    if (!frame || !alike(aza_be32(b), aza_be32(b + size))) {
      const uint8_t *sync = memchr(b + 1, 0xff, got - 1);
      look->reader.next += sync ? (size_t)(sync - b) : got;
      continue;
    }
    if (!count) first = aza_be32(b);
    look->rate = RATES[b[2] >> 2 & 15];
    sum += (uint64_t)size * look->rate / 1024 * 8 / 1024;
    count++;
    look->reader.next += size;
  }
  if (!count) return false;
  look->kbps = (uint32_t)(sum / count);
  if (look->kbps) look->ms = bytes * 8 / look->kbps;
  return true;
}

// ---- Vorbis comments, in FLAC and Ogg --------------------------------------------------------------

static const Name VORBIS_NAMES[] = {
    {"TITLE", TITLE}, {"ARTIST", ARTIST}, {"ALBUMARTIST", ALBUM_ARTIST}, {"ALBUM ARTIST", ALBUM_ARTIST}, {"ALBUM", ALBUM}, {"TRACKNUMBER", TRACK},
    {"DISCNUMBER", DISC}, {"DATE", DATE}, {"YEAR", YEAR}, {"REPLAYGAIN_TRACK_GAIN", GAIN}, {"REPLAYGAIN_TRACK_PEAK", PEAK}, {"LYRICS", LYRICS},
    {"UNSYNCEDLYRICS", UNSYNCED}, {0},
};

static void take_flac_picture(Tag *tag, AzaStr block) {
  if (block.length < 32) return;
  uint32_t what = aza_be32(block.at);
  AzaStr rest = aza_from(block, 4);
  for (int i = 0; i < 2; i++) {
    if (rest.length < 4) return;
    rest = aza_from(rest, (size_t)aza_be32(rest.at) + 4);
  }
  if (rest.length < 20) return;
  uint32_t size = aza_be32(rest.at + 16);
  rest = aza_from(rest, 20);
  if (size > rest.length) return;
  tag->there = true;
  add_item(tag, (Item){.field = PICTURE, .value = aza_upto(rest, size), .picture = what & 255});
}

static void take_comment(Look *look, Tag *tag, AzaStr comment) {
  AzaStr value = comment;
  AzaStr name = aza_split(&value, AZA_STR("="));
  if (!value.at) return;
  bool block = same_letters(name, "METADATA_BLOCK_PICTURE");
  if (block || same_letters(name, "COVERART")) {
    AzaBuf buf = {0};
    if (aza_from_base64(&buf, value, AZA_BASE64)) {
      AzaStr picture = aza_put_str(&look->scratch, aza_all(&buf));
      if (block) take_flac_picture(tag, picture);
      else add_item(tag, (Item){.field = PICTURE, .value = picture});
    }
    aza_free(&buf);
    return;
  }
  Field field = field_of(VORBIS_NAMES, name);
  if (!aza_is_utf8(value)) return;
  Item item = {.field = field, .value = without_nulls(value)};
  uint32_t n = 0;
  AzaStr rest = item.value;
  // Of numbers the last good one counts, of all else the first.
  bool number = (field == TRACK || field == DISC) && whole_number(aza_split(&rest, AZA_STR("/")), &n);
  if (number) put_item(tag, item);
  else add_item(tag, item);
}

static void read_comments(Look *look, AzaStr rest) {
  if (rest.length < 8) return;
  Tag *tag = &look->tags[VORBIS_TAG];
  tag->there = true;
  rest = aza_from(rest, (size_t)aza_le32(rest.at) + 4);
  if (rest.length < 4) return;
  uint32_t count = aza_le32(rest.at);
  rest = aza_from(rest, 4);
  for (uint32_t i = 0; i < count && rest.length >= 4; i++) {
    uint32_t size = aza_le32(rest.at);
    if (size > rest.length - 4) return;
    take_comment(look, tag, aza_upto(aza_from(rest, 4), size));
    rest = aza_from(rest, (size_t)size + 4);
  }
}

static bool look_at_flac(Look *look) {
  look->kind = "FLAC";
  uint64_t at = find_id3v2(look, 0) + 4;
  FlacInfo info = {0};
  Tag pictures = {0};
  bool known = false;
  for (bool last = false; !last;) {
    AzaStr head = piece(look, at, 4);
    if (head.length < 4) break;
    last = head.at[0] & 0x80;
    uint32_t kind = head.at[0] & 0x7f;
    uint32_t size = aza_be32(head.at) & 0xffffff;
    at += 4;
    if (kind == 0) known = flac_info(piece(look, at, size), &info);
    if (kind == 4) {
      look->tags[VORBIS_TAG].items.count = 0;
      read_comments(look, piece(look, at, size));
    }
    if (kind == 6) take_flac_picture(&pictures, piece(look, at, size));
    at += size;
  }
  Tag *tag = &look->tags[VORBIS_TAG];
  for (size_t i = 0; i < pictures.items.count; i++) add_item(tag, pictures.items.items[i]);
  tag->there = tag->there || pictures.there;
  free(pictures.items.items);
  if (!known) return false;
  look->bits = info.bits;
  look->rate = info.rate;
  look->ms = info.total * 1000 / info.rate;
  return true;
}

static bool look_at_ogg(Look *look) {
  AzaBuf first = {0};
  AzaBuf second = {0};
  reader_seek(&look->reader, 0);
  bool good = ogg_headers(&look->reader, &first, &second);
  AzaStr head = aza_all(&first);
  AzaStr said = aza_put_str(&look->scratch, aza_all(&second));
  VorbisInfo vorbis;
  FlacInfo flac;
  if (good && vorbis_identity(head, &vorbis)) {
    look->kind = "OGG";
    look->rate = vorbis.rate;
    int32_t usual = (int32_t)aza_le32(head.at + 20);
    look->kbps = usual > 0 ? (uint32_t)usual / 1000 : 0;
    look->ms = rounded(ogg_end(&look->reader) * 1000, vorbis.rate);
    if (aza_starts(said, AZA_STR("\3vorbis"))) read_comments(look, aza_from(said, 7));
  } else if (good && head.length >= 19 && aza_starts(head, AZA_STR("OpusHead"))) {
    look->kind = "OPUS";
    look->rate = 48000;
    uint64_t end = ogg_end(&look->reader);
    uint64_t skipped = aza_le16(head.at + 10);
    look->ms = rounded((end > skipped ? end - skipped : 0) * 1000, 48000);
    if (look->ms) look->kbps = (uint32_t)((look->length - first.length - second.length) * 8 / look->ms);
    if (aza_starts(said, AZA_STR("OpusTags"))) read_comments(look, aza_from(said, 8));
  } else if (good && head.length >= 51 && (uint8_t)head.at[0] == 0x7f && flac_info(aza_from(head, 17), &flac)) {
    look->kind = "FLAC";
    look->bits = flac.bits;
    look->rate = flac.rate;
    look->ms = (flac.total ? flac.total : ogg_end(&look->reader)) * 1000 / flac.rate;
    if (said.length > 4 && (said.at[0] & 0x7f) == 4) read_comments(look, aza_from(said, 4));
  } else {
    good = false;
  }
  aza_free(&first);
  aza_free(&second);
  return good;
}

// ---- MP4 ------------------------------------------------------------------------------------------

static const Name MP4_NAMES[] = {
    {"\xa9nam", TITLE}, {"\xa9" "ART", ARTIST}, {"aART", ALBUM_ARTIST}, {"\xa9" "alb", ALBUM}, {"trkn", TRACK}, {"disk", DISC}, {"\xa9" "day", DATE}, {"\xa9lyr", LYRICS}, {"covr", PICTURE}, {0},
};
static const Name MP4_OWN_NAMES[] = {
    {"com.apple.iTunes:replaygain_track_gain", GAIN}, {"com.apple.iTunes:replaygain_track_peak", PEAK}, {0},
};

static Field mp4_field(Look *look, uint32_t kind, AzaStr atom) {
  char name[5] = {0};
  aza_put_be32(name, kind);
  if (kind != ATOM('-', '-', '-', '-')) return field_of(MP4_NAMES, aza_bytes(name, 4));
  AzaStr mean = aza_from(mp4_find(atom, "mean"), 4);
  AzaStr own = aza_from(mp4_find(atom, "name"), 4);
  return field_of(MP4_OWN_NAMES, aza_put_format(&look->scratch, "%.*s:%.*s", AZA_ARG(mean), AZA_ARG(own)));
}

static void take_mp4_value(Look *look, Tag *tag, Field field, AzaStr data) {
  enum { RAW, TEXT, TEXT_16, GIF = 12, JPEG, PNG, BMP = 27 };
  if (data.length <= 8) return;
  uint32_t kind = aza_be32(data.at);
  AzaStr value = aza_from(data, 8);
  if (field == PICTURE) {
    bool picture = kind == RAW || kind == GIF || kind == JPEG || kind == PNG || kind == BMP;
    if (picture) add_item(tag, (Item){.field = PICTURE, .value = value});
  } else if (kind == TEXT) {
    add_item(tag, (Item){.field = field, .value = decode(look, value, UTF8)});
  } else if (kind == TEXT_16) {
    add_item(tag, (Item){.field = field, .value = from_utf16(look, value, true)});
  } else if (kind == RAW && (field == TRACK || field == DISC) && value.length >= 6 && aza_be16(value.at + 2)) {
    put_item(tag, (Item){.field = field, .value = aza_put_format(&look->scratch, "%u", aza_be16(value.at + 2))});
  }
}

static void read_ilst(Look *look, AzaStr list) {
  Tag *tag = &look->tags[MP4_TAG];
  tag->there = true;
  uint32_t kind = 0;
  AzaStr atom;
  while (mp4_atom(&list, &kind, &atom)) {
    Field field = mp4_field(look, kind, atom);
    uint32_t name = 0;
    AzaStr data;
    while (field != NOTHING && mp4_atom(&atom, &name, &data)) {
      if (name == ATOM('d', 'a', 't', 'a')) take_mp4_value(look, tag, field, data);
    }
  }
}

static AzaStr sound_media(AzaStr moov) {
  uint32_t kind = 0;
  AzaStr track;
  while (mp4_atom(&moov, &kind, &track)) {
    AzaStr handler = mp4_find(track, "mdia.hdlr");
    if (kind == ATOM('t', 'r', 'a', 'k') && handler.length >= 12 && memcmp(handler.at + 8, "soun", 4) == 0) return mp4_find(track, "mdia");
  }
  return AZA_NONE;
}

static void measure_entry(Look *look, AzaStr stsd) {
  uint32_t kind = 0;
  AzaStr entry;
  AzaStr rest = aza_from(stsd, 8);
  if (!mp4_atom(&rest, &kind, &entry) || entry.length < 28) return;
  look->rate = aza_be32(entry.at + 24) >> 16;
  AzaStr more = aza_from(entry, aza_be16(entry.at + 8) == 1 ? 44 : 28);
  AzaStr alac = aza_from(mp4_find(more, "alac"), 4);
  AzaStr dfla = aza_from(mp4_find(more, "dfLa"), 8);
  FlacInfo flac;
  if (kind == ATOM('a', 'l', 'a', 'c') && alac.length >= 24) {
    look->kind = "ALAC";
    look->bits = (uint8_t)alac.at[5];
    look->kbps = aza_be32(alac.at + 16) / 1000;
    look->rate = aza_be32(alac.at + 20);
  } else if (kind == ATOM('f', 'L', 'a', 'C') && flac_info(dfla, &flac)) {
    look->kind = "FLAC";
    look->bits = flac.bits;
    look->rate = flac.rate;
  } else if (kind == ATOM('O', 'p', 'u', 's')) {
    look->kind = "OPUS";
  } else if (kind == ATOM('m', 'p', '4', 'a')) {
    AzaStr esds = mp4_find(more, "esds");
    // The bitrate is always at the same place behind the third descriptor's tag.
    const char *config = esds.length > 20 ? memchr(esds.at + 4, 4, esds.length - 4) : NULL;
    size_t left = config ? esds.length - (size_t)(config - esds.at) : 0;
    size_t skip = 1;
    while (skip < 5 && skip < left && config[skip] & 0x80) skip++;
    if (left >= skip + 14) look->kbps = aza_be32(config + skip + 10) / 1000;
  }
}

static bool look_at_mp4(Look *look) {
  look->kind = "AAC";
  AzaStr moov = AZA_NONE;
  uint64_t music = 0;
  for (uint64_t at = 0; at + 8 <= look->length;) {
    AzaStr head = piece(look, at, 16);
    uint64_t size = aza_be32(head.at);
    uint64_t skip = 8;
    uint32_t kind = aza_be32(head.at + 4);
    if (size == 1 && head.length == 16) {
      size = aza_be64(head.at + 8);
      skip = 16;
    }
    if (size == 0 || size > look->length - at) size = look->length - at;
    if (size < skip) break;
    if (kind == ATOM('m', 'd', 'a', 't') && !music) music = size - skip;
    if (kind == ATOM('m', 'o', 'o', 'v') && !moov.at) moov = piece(look, at + skip, size - skip);
    at += size;
  }
  AzaStr media = sound_media(moov);
  AzaStr length = mp4_find(media, "mdhd");
  if (length.length < 20) return false;
  AzaStr meta = mp4_find(moov, "udta.meta");
  // Some have a version before what's in it, as they should, and some don't.
  bool bare = meta.length >= 8 && (memcmp(meta.at + 4, "hdlr", 4) == 0 || memcmp(meta.at + 4, "ilst", 4) == 0);
  AzaStr list = mp4_find(aza_from(meta, bare ? 0 : 4), "ilst");
  if (list.at) read_ilst(look, list);
  measure_entry(look, mp4_find(media, "minf.stbl.stsd"));
  bool wide = length.at[0] == 1 && length.length >= 32;
  uint64_t scale = aza_be32(length.at + (wide ? 20 : 12));
  uint64_t duration = wide ? aza_be64(length.at + 24) : aza_be32(length.at + 16);
  if (scale == 0 || duration == 0 || duration > UINT64_MAX / 1000 - scale) return true;
  look->ms = rounded(duration * 1000, scale);
  AzaStr times = mp4_find(media, "minf.stbl.stts");
  bool counted = times.length >= 16 && aza_be32(times.at + 4) == 1 && aza_be32(times.at + 12) == 1;
  if (music && times.length >= 8 && !counted) look->kbps = (uint32_t)((unsigned __int128)music * 8 * scale / duration) / 1000;
  if (music && look->kbps == 0 && look->ms) look->kbps = (uint32_t)(music * 8 / look->ms);
  return true;
}

// ---- WAV and AIFF ---------------------------------------------------------------------------------

static const Name RIFF_NAMES[] = {{"INAM", TITLE}, {"IART", ARTIST}, {"IPRD", ALBUM}, {"IPRT", TRACK}, {"ITRK", TRACK}, {"ICRD", DATE}, {0}};
static const Name AIFF_NAMES[] = {{"NAME", TITLE}, {"AUTH", ARTIST}, {0}};

static bool is_name(const char *four) {
  for (int i = 0; i < 4; i++) {
    if (four[i] < 0x20 || four[i] > 0x7e) return false;
  }
  return true;
}

static void read_riff_list(Look *look, AzaStr rest) {
  Tag *tag = &look->tags[RIFF_TAG];
  while (rest.length >= 8 && is_name(rest.at)) {
    uint32_t size = aza_le32(rest.at + 4);
    AzaStr name = aza_upto(rest, 4);
    AzaStr value = aza_upto(aza_from(rest, 8), size);
    rest = aza_from(rest, 8 + (size_t)size + (size & 1));
    if (!aza_is_utf8(value)) continue;
    tag->there = true;
    add_item(tag, (Item){.field = field_of(RIFF_NAMES, name), .value = without_nulls(value)});
  }
}

static bool is_id3(const char *four) {
  return memcmp(four, "ID3 ", 4) == 0 || memcmp(four, "id3 ", 4) == 0;
}

static bool measure_wav(Look *look, AzaStr format, uint32_t fact, uint32_t bytes) {
  if (format.length < 16 || bytes == 0) return false;
  uint32_t kind = aza_le16(format.at);
  uint32_t channels = aza_le16(format.at + 2);
  uint32_t per_second = aza_le32(format.at + 8);
  uint32_t bits = aza_le16(format.at + 14);
  look->rate = aza_le32(format.at + 4);
  if (channels == 0 || bits % 8) return false;
  look->bits = bits ? bits : aza_le16(format.at + 12) / channels * 8;
  if (kind == 0xfffe && format.length >= 40) {
    if (aza_le16(format.at + 18)) look->bits = aza_le16(format.at + 18);
    kind = aza_le16(format.at + 24);
  }
  bool plain = kind == 1 || kind == 3;
  uint32_t frames = bits && (plain || !fact) ? bytes / (channels * (bits / 8)) : fact;
  if (look->rate && frames) look->ms = rounded((uint64_t)frames * 1000, look->rate);
  else if (per_second) look->ms = rounded((uint64_t)bytes * 1000, per_second);
  return true;
}

static bool look_at_wav(Look *look) {
  look->kind = "WAV";
  AzaStr format = AZA_NONE;
  uint32_t fact = 0;
  uint32_t bytes = 0;
  for (uint64_t at = 12; at + 8 <= look->length;) {
    AzaStr head = piece(look, at, 8);
    uint32_t size = aza_le32(head.at + 4);
    if (!is_name(head.at)) break;
    // A file cut short, or one whose length nobody wrote down: the music is what's left.
    bool cut = size > look->length - at - 8;
    if (cut) size = (uint32_t)(look->length - at - 8);
    if (memcmp(head.at, "data", 4) == 0 && !bytes) bytes = size;
    if (cut) break;
    if (memcmp(head.at, "fmt ", 4) == 0 && !format.at) format = piece(look, at + 8, size);
    if (memcmp(head.at, "fact", 4) == 0 && size >= 4 && !fact) fact = aza_le32(piece(look, at + 8, 4).at);
    if (memcmp(head.at, "LIST", 4) == 0) {
      AzaStr list = piece(look, at + 8, size);
      if (aza_starts(list, AZA_STR("INFO"))) read_riff_list(look, aza_from(list, 4));
    }
    if (is_id3(head.at)) find_id3v2(look, at + 8);
    at += 8 + (uint64_t)size + (size & 1);
  }
  return measure_wav(look, format, fact, bytes);
}

static bool look_at_aiff(Look *look) {
  look->kind = "AIFF";
  Tag *tag = &look->tags[AIFF_TAG];
  AzaStr common = AZA_NONE;
  bool music = false;
  for (uint64_t at = 12; at + 8 <= look->length;) {
    AzaStr head = piece(look, at, 8);
    uint32_t size = aza_be32(head.at + 4);
    if (!is_name(head.at) || size > look->length - at - 8) break;
    Field field = field_of(AIFF_NAMES, aza_upto(head, 4));
    if (memcmp(head.at, "COMM", 4) == 0 && !common.at) common = piece(look, at + 8, size);
    if (memcmp(head.at, "SSND", 4) == 0) music = true;
    if (field != NOTHING) {
      tag->there = true;
      add_item(tag, (Item){.field = field, .value = decode(look, piece(look, at + 8, size), UTF8)});
    }
    if (is_id3(head.at)) find_id3v2(look, at + 8);
    at += 8 + (uint64_t)size + (size & 1);
  }
  if (common.length < 18 || !music) return false;
  int exponent = (aza_be16(common.at + 8) & 0x7fff) - 16383 - 63;
  double rate = round(ldexp((double)aza_be64(common.at + 10), exponent));
  look->bits = aza_be16(common.at + 6);
  if (rate >= 1 && rate <= UINT32_MAX) look->rate = (uint32_t)rate;
  if (look->rate) look->ms = (uint64_t)((double)aza_be32(common.at + 2) * 1000 / look->rate);
  return true;
}

// ---- how good it is -------------------------------------------------------------------------------

// "FLAC 24/96", "ALAC 16/44.1", "MP3 320", "AAC 256", "OGG 320".
static const char *quality_of(AzaArena *arena, const Look *look) {
  if (look->bits) {
    if (look->rate == 0) return aza_put_format(arena, "%s", look->kind).at;
    if (look->rate % 1000 == 0) return aza_put_format(arena, "%s %u/%u", look->kind, look->bits, look->rate / 1000).at;
    return aza_put_format(arena, "%s %u/%.1f", look->kind, look->bits, (double)((float)look->rate / 1000.0f)).at;
  }
  if (look->kbps == 0) return aza_put_format(arena, "%s", look->kind).at;
  // Variable ones read as 121, 133…: the nearest there usually is.
  static const uint32_t USUAL[] = {32, 48, 64, 96, 128, 160, 192, 256, 320};
  uint32_t best = USUAL[0];
  for (size_t i = 1; i < sizeof USUAL / sizeof USUAL[0]; i++) {
    if (llabs((int64_t)USUAL[i] - look->kbps) < llabs((int64_t)best - look->kbps)) best = USUAL[i];
  }
  return aza_put_format(arena, "%s %u", look->kind, best).at;
}

// ---- all of it ------------------------------------------------------------------------------------

typedef bool (*LookAt)(Look *look);

// By what's in it; its name only decides where that says nothing.
static LookAt kind_by_content(Look *look) {
  uint64_t at = 0;
  for (uint64_t more = 0; (more = id3v2_length(piece(look, at, 10))); at += more) {
  }
  AzaStr b = piece(look, at, 16);
  if (b.length < 12) return NULL;
  if (memcmp(b.at, "fLaC", 4) == 0) return look_at_flac;
  if (memcmp(b.at, "OggS", 4) == 0) return look_at_ogg;
  if (memcmp(b.at, "RIFF", 4) == 0 && memcmp(b.at + 8, "WAVE", 4) == 0) return look_at_wav;
  if (memcmp(b.at, "FORM", 4) == 0 && memcmp(b.at + 8, "AIF", 3) == 0) return look_at_aiff;
  if (memcmp(b.at + 4, "ftyp", 4) == 0) return look_at_mp4;
  if ((uint8_t)b.at[0] == 0xff && ((uint8_t)b.at[1] & 0xf6) == 0xf0) return look_at_aac;
  return NULL;
}

static LookAt kind_by_name(const char *path) {
  static const struct {
    const char *ending;
    LookAt look;
  } ENDINGS[] = {{"mp3", look_at_mpeg}, {"aac", look_at_aac}, {"m4a", look_at_mp4}, {"mp4", look_at_mp4}, {"alac", look_at_mp4}};
  const char *dot = strrchr(path, '.');
  for (size_t i = 0; dot && i < sizeof ENDINGS / sizeof ENDINGS[0]; i++) {
    if (strcasecmp(dot + 1, ENDINGS[i].ending) == 0) return ENDINGS[i].look;
  }
  return NULL;
}

static const Tag *best_tag(const Look *look, LookAt kind) {
  static const TagKind ORDER[] = {ID3V2_TAG, VORBIS_TAG, MP4_TAG, RIFF_TAG, AIFF_TAG, ID3V1_TAG, APE_TAG};
  static const Tag NONE = {0};
  // Of FLAC and Ogg their own comes before one that has no business there.
  if (kind == look_at_flac && look->tags[VORBIS_TAG].there) return &look->tags[VORBIS_TAG];
  for (size_t i = 0; i < sizeof ORDER / sizeof ORDER[0]; i++) {
    if (look->tags[ORDER[i]].there) return &look->tags[ORDER[i]];
  }
  return &NONE;
}

static AzaStr cover_of(const Tag *tag) {
  AzaStr first = AZA_NONE;
  for (size_t i = 0; i < tag->items.count; i++) {
    const Item *item = &tag->items.items[i];
    if (item->field != PICTURE) continue;
    if (item->picture == FRONT) {
      first = item->value;
      break;
    }
    if (!first.at) first = item->value;
  }
  return first.length >= COVER_LEAST ? first : AZA_NONE;
}

static const char *text_of(AzaArena *arena, const Tag *tag, Field field) {
  return aza_put_str(arena, aza_upto(aza_trim(value_of(tag, field)), SIZE_MAX)).at ?: "";
}

// "3", "3/12"; 0 when it isn't one, or what follows isn't.
static uint32_t number_of(const Tag *tag, Field field) {
  AzaStr rest = value_of(tag, field);
  AzaStr first = aza_split(&rest, AZA_STR("/"));
  uint32_t number = 0;
  uint32_t total = 0;
  if (!first.at || !whole_number(aza_trim(first), &number)) return 0;
  return !rest.at || whole_number(aza_trim(rest), &total) ? number : 0;
}

static double decibels(const Tag *tag) {
  AzaStr text = aza_trim(value_of(tag, GAIN));
  while (aza_ends(text, AZA_STR("dB"))) text.length -= 2;
  while (aza_ends(text, AZA_STR("db"))) text.length -= 2;
  double value = 0;
  return aza_double(aza_trim(text), &value) ? (double)(float)value : NAN;
}

static double loudest(const Tag *tag) {
  double value = 0;
  return aza_double(aza_trim(value_of(tag, PEAK)), &value) ? (double)(float)value : NAN;
}

static AzaStr lyrics_of(const Look *look) {
  for (int i = 0; i < TAGS; i++) {
    AzaStr words = value_of(&look->tags[i], LYRICS);
    if (words.length == 0) words = value_of(&look->tags[i], UNSYNCED);
    if (words.length) return words;
  }
  return AZA_NONE;
}

bool read_tags(StreamBytes *bytes, const char *path, AzaArena *arena, StreamTags *tags, AzaError *error) {
  Look look = {0};
  reader_open(&look.reader, bytes);
  look.length = reader_length(&look.reader);
  LookAt kind = kind_by_content(&look);
  if (!kind) kind = kind_by_name(path);
  if (!kind) kind = look_at_mpeg;
  bool good = kind(&look);
  if (good) {
    const Tag *tag = best_tag(&look, kind);
    AzaStr date = value_of(tag, DATE);
    tags->title = text_of(arena, tag, TITLE);
    tags->artist = text_of(arena, tag, ARTIST);
    tags->album_artist = text_of(arena, tag, ALBUM_ARTIST);
    tags->album = text_of(arena, tag, ALBUM);
    tags->track_number = number_of(tag, TRACK);
    tags->disc_number = number_of(tag, DISC);
    tags->year = year_of(date.at ? date : value_of(tag, YEAR));
    tags->duration_ms = look.ms < UINT32_MAX ? (uint32_t)look.ms : UINT32_MAX;
    tags->quality = quality_of(arena, &look);
    tags->gain = decibels(tag);
    tags->peak = loudest(tag);
    tags->cover = aza_put_str(arena, cover_of(tag));
    tags->lyrics = aza_put_str(arena, lyrics_of(&look));
  } else {
    box_failed(&look.reader, error, "it isn't a kind of file that can be played");
  }
  for (int i = 0; i < TAGS; i++) free(look.tags[i].items.items);
  aza_arena_free(&look.scratch);
  reader_close(&look.reader);
  return good;
}

bool stream_read_tags(const char *path, AzaArena *arena, StreamTags *tags, AzaError *error) {
  *tags = (StreamTags){.title = "", .artist = "", .album_artist = "", .album = "", .quality = "", .gain = NAN, .peak = NAN};
  StreamBytes *bytes = stream_open_file(path, error);
  return bytes && read_tags(bytes, path, arena, tags, error);
}
