// Is this the same song? The same ISRC settles it; otherwise the title, the artist and the length have to agree,
// and so does the version: a remix, a live take or an edit is another song.
#include "names.h"

#include <math.h>
#include <stdlib.h>

// The Rust adds and multiplies one after the other: so does this, or the last bit differs.
#pragma STDC FP_CONTRACT OFF

// Words that make a different recording of the same song.
static const char *const VERSIONS[] = {
    "remix", "rmx", "live", "acoustic", "instrumental", "edit", "extended", "slowed", "sped", "nightcore", "cover", "karaoke",
    "demo", "flip", "bootleg", "mashup", "vip", "dub", "reprise", "unplugged", "orchestral", "reverb", "loop", "looped",
};
// Words that say nothing about which recording it is.
static const char *const NOISE[] = {
    "the", "a", "an", "and", "original", "mix", "version", "radio", "remastered", "remaster", "explicit", "clean", "mono", "stereo", "official", "audio", "video",
};
#define COUNT(array) (sizeof(array) / sizeof *(array))

typedef struct {
  AzaStr *items;  // in order, each once
  size_t count;
} Words;

typedef struct {
  Words title;
  uint32_t versions;  // bits: places in VERSIONS
  Words artists;
  Words first;  // the first credited artist: features are credited every which way
  Words named;  // every word that could name an artist: the artists' and the title's
} Reading;

struct StreamPrepared {
  AzaStr isrc;
  uint32_t duration_ms;
  Reading readings[2];  // as tagged, and for an upload titled "Artist - Title", as that
  size_t count;
};

// ---- words ----------------------------------------------------------------------------------------

static int by_bytes(const void *a, const void *b) {
  return aza_compare(*(const AzaStr *)a, *(const AzaStr *)b);
}

static Words each_once(AzaArena *arena, StreamTexts *texts) {
  Words words = {.items = AZA_PUTS(arena, AzaStr, texts->count ? texts->count : 1)};
  if (texts->count) qsort(texts->items, texts->count, sizeof(AzaStr), by_bytes);
  for (size_t i = 0; i < texts->count; i++) {
    if (words.count && aza_same(words.items[words.count - 1], texts->items[i])) continue;
    words.items[words.count++] = texts->items[i];
  }
  free(texts->items);
  return words;
}

static bool is_noise(AzaStr word) {
  for (size_t i = 0; i < COUNT(NOISE); i++) {
    if (aza_same(word, aza_str(NOISE[i]))) return true;
  }
  // A year on its own is a remaster's, not the song's.
  if (word.length != 4) return false;
  for (size_t i = 0; i < 4; i++) {
    if (word.at[i] < '0' || word.at[i] > '9') return false;
  }
  return true;
}

static uint32_t versions_in(AzaStr word) {
  uint32_t found = 0;
  for (size_t i = 0; i < COUNT(VERSIONS); i++) {
    AzaStr version = aza_str(VERSIONS[i]);
    // A long version word starts a word too: "slowedNreverb", "remixed".
    if (aza_same(word, version) || (version.length >= 5 && aza_starts(word, version))) found |= 1u << i;
  }
  return found;
}

static Words words_of(AzaArena *arena, AzaStr s, uint32_t *versions) {
  StreamTexts kept = {0};
  AzaBuf word = {0};
  for (bool more = true; more;) {
    more = s.length > 0;
    uint32_t c = more ? aza_take_char(&s) : ' ';
    if (aza_is_alphanumeric(c)) {
      aza_add_char(&word, c);
      continue;
    }
    if (!word.length) continue;
    AzaBuf folded = {0};
    stream_add_folded(&folded, aza_all(&word));
    *versions |= versions_in(aza_all(&folded));
    if (!is_noise(aza_all(&folded))) AZA_PUSH(&kept, aza_put_str(arena, aza_all(&folded)));
    aza_free(&folded);
    aza_clear(&word);
  }
  aza_free(&word);
  return each_once(arena, &kept);
}

static ptrdiff_t find_either(AzaStr s, char a, char b) {
  for (size_t i = 0; i < s.length; i++) {
    if (s.at[i] == a || s.at[i] == b) return (ptrdiff_t)i;
  }
  return -1;
}

static AzaStr trim_start(AzaStr s) {
  while (s.length) {
    AzaStr rest = s;
    if (!aza_is_space(aza_take_char(&rest))) break;
    s = rest;
  }
  return s;
}

static bool credits_others(AzaStr inner) {
  return aza_starts(inner, AZA_STR("feat")) || aza_starts(inner, AZA_STR("ft.")) || aza_starts(inner, AZA_STR("ft ")) || aza_starts(inner, AZA_STR("with "));
}

// "(feat. X)", "ft. X", "with X" credit other artists; they don't make another recording.
static AzaStr without_features(AzaArena *arena, AzaStr rest) {
  static const AzaStr markers[] = {{" feat. ", 7}, {" feat ", 6}, {" ft. ", 5}, {" featuring ", 11}};
  AzaBuf out = {0};
  ptrdiff_t open;
  while ((open = find_either(rest, '(', '[')) >= 0) {
    ptrdiff_t length = find_either(aza_from(rest, (size_t)open), ')', ']');
    if (length < 0) break;
    AzaStr inner = trim_start(aza_upto(aza_from(rest, (size_t)open + 1), (size_t)length - 1));
    aza_add(&out, aza_upto(rest, (size_t)open));
    if (!credits_others(inner)) {
      aza_add_byte(&out, ' ');
      aza_add(&out, inner);
      aza_add_byte(&out, ' ');
    }
    rest = aza_from(rest, (size_t)(open + length) + 1);
  }
  aza_add(&out, rest);
  AzaStr all = aza_all(&out);
  for (size_t i = 0; i < COUNT(markers); i++) {
    ptrdiff_t at = aza_find(all, markers[i]);
    if (at >= 0) all.length = (size_t)at;
  }
  all = aza_put_str(arena, all);
  aza_free(&out);
  return all;
}

// A title's words (without features, remaster notes and punctuation) and its version words.
static Words words(AzaArena *arena, AzaStr s, uint32_t *versions) {
  AzaStr lower = stream_lowered(arena, s);
  lower = stream_replace(arena, lower, AZA_STR("&"), AZA_STR(" and "));
  lower = stream_replace(arena, lower, AZA_STR("’"), AZA_STR("'"));
  return words_of(arena, without_features(arena, lower), versions);
}

static Words both(AzaArena *arena, const Words *a, const Words *b) {
  StreamTexts all = {0};
  for (size_t i = 0; i < a->count; i++) AZA_PUSH(&all, a->items[i]);
  for (size_t i = 0; i < b->count; i++) AZA_PUSH(&all, b->items[i]);
  return each_once(arena, &all);
}

// ---- reading and comparing ------------------------------------------------------------------------

static AzaStr first_artist(AzaStr artist) {
  size_t end = 0;
  while (end < artist.length && artist.at[end] != ',' && artist.at[end] != '&' && artist.at[end] != ';') end++;
  return aza_upto(artist, end);
}

static Reading read_song(AzaArena *arena, AzaStr title, AzaStr artist) {
  Reading reading = {0};
  uint32_t ignored = 0;
  reading.title = words(arena, title, &reading.versions);
  reading.artists = words(arena, artist, &ignored);
  reading.first = words(arena, first_artist(artist), &ignored);
  reading.named = both(arena, &reading.artists, &reading.title);
  return reading;
}

const StreamPrepared *stream_prepare(AzaArena *arena, const StreamSong *song) {
  StreamPrepared *made = AZA_PUT(arena, StreamPrepared);
  made->isrc = aza_put_str(arena, aza_str(song->isrc));
  made->duration_ms = song->duration_ms;
  made->readings[made->count++] = read_song(arena, aza_str(song->title), aza_str(song->artist));
  // Uploads are often titled "Artist - Title" under someone else's name.
  AzaStr title = aza_str(song->title);
  ptrdiff_t dash = aza_find(title, AZA_STR(" - "));
  if (dash >= 0) {
    AzaStr artist = aza_put_format(arena, "%s %.*s", song->artist, AZA_ARG(aza_upto(title, (size_t)dash)));
    made->readings[made->count++] = read_song(arena, aza_from(title, (size_t)dash + 3), artist);
  }
  return made;
}

static size_t shared(const Words *a, const Words *b) {
  size_t count = 0;
  for (size_t i = 0, k = 0; i < a->count && k < b->count;) {
    int order = aza_compare(a->items[i], b->items[k]);
    if (order == 0) count++;
    if (order <= 0) i++;
    if (order >= 0) k++;
  }
  return count;
}

// Shared words over the smaller set, so extra words on one side cost less than missing ones.
static float overlap(const Words *a, const Words *b) {
  if (!a->count || !b->count) return 0;
  float common = (float)shared(a, b);
  float small = (float)(a->count < b->count ? a->count : b->count);
  float large = (float)(a->count > b->count ? a->count : b->count);
  return 0.8f * common / small + 0.2f * common / large;
}

// How far `b` credits `a`'s artists: its first is enough.
static float credit(const Reading *a, const Reading *b) {
  if (a->first.count && shared(&a->first, &b->named) == a->first.count) return 1;
  return overlap(&a->artists, &b->named);
}

static float pair(const Reading *a, const Reading *b) {
  if (!a->title.count || !b->title.count) return 0;
  float title = overlap(&a->title, &b->title);
  float artist = fmaxf(credit(a, b), credit(b, a));
  float version = a->versions == b->versions ? 1.0f : 0.5f;
  return (0.55f * title + 0.45f * artist) * version;
}

static float length_of(uint32_t a, uint32_t b) {
  if (a == 0 || b == 0) return 0.9f;
  uint32_t apart = a > b ? a - b : b - a;
  if (apart <= 2000) return 1;
  if (apart <= 5000) return 0.95f;
  return apart <= 15000 ? 0.8f : 0.4f;
}

float stream_score(const StreamPrepared *a, const StreamPrepared *b) {
  if (a->isrc.at && b->isrc.at && stream_same_ascii(a->isrc, b->isrc)) return 1;
  float best = 0;
  for (size_t i = 0; i < a->count; i++) {
    for (size_t k = 0; k < b->count; k++) best = fmaxf(best, pair(&a->readings[i], &b->readings[k]));
  }
  return best * length_of(a->duration_ms, b->duration_ms);
}

ptrdiff_t stream_best_match(const StreamSong *want, const StreamSong *songs, size_t count) {
  AzaArena arena = {0};
  const StreamPrepared *wanted = stream_prepare(&arena, want);
  ptrdiff_t best = -1;
  float most = STREAM_SAME;
  for (size_t i = 0; i < count; i++) {
    float score = stream_score(wanted, stream_prepare(&arena, &songs[i]));
    if (score < most) continue;
    most = score;
    best = (ptrdiff_t)i;
  }
  aza_arena_free(&arena);
  return best;
}

// ---- how good it sounds ---------------------------------------------------------------------------

static AzaStr take_word(AzaStr *rest) {
  *rest = trim_start(*rest);
  AzaStr word = {rest->at, 0};
  while (rest->length) {
    AzaStr after = *rest;
    if (aza_is_space(aza_take_char(&after))) break;
    word.length += rest->length - after.length;
    *rest = after;
  }
  return word;
}

static uint32_t number_or(AzaStr s, uint32_t otherwise) {
  uint64_t n;
  return aza_uint(s, &n) && n <= UINT32_MAX ? (uint32_t)n : otherwise;
}

// Any lossless copy beats every lossy one, more bits and a higher rate beating fewer; among lossy ones the
// bitrate, with Ogg, AAC and Opus worth a quarter more than MP3 at the same rate.
uint32_t stream_quality(AzaStr label) {
  static const char *const LOSSLESS[] = {"FLAC", "ALAC", "WAV", "AIFF"};
  AzaStr codec = take_word(&label);
  AzaStr detail = take_word(&label);
  for (size_t i = 0; i < COUNT(LOSSLESS); i++) {
    if (!stream_same_ascii(codec, aza_str(LOSSLESS[i]))) continue;
    ptrdiff_t slash = aza_find(detail, AZA_STR("/"));
    double khz = 44.1;
    if (slash < 0 || !aza_double(aza_from(detail, (size_t)slash + 1), &khz)) khz = 44.1;
    uint32_t bits = slash >= 0 ? number_or(aza_upto(detail, (size_t)slash), 16) : 16;
    return 10000 + bits * 100 + (khz > 0 && khz < 1e6 ? (uint32_t)khz : 0);
  }
  return number_or(detail, 128) * (stream_same_ascii(codec, AZA_STR("MP3")) ? 4 : 5);
}

// Your files and Spotify, the best sounding first, then SoundCloud, whose songs download whole before they play.
bool stream_better_copy(const StreamTrack *a, const StreamTrack *b) {
  bool a_last = a->source == STREAM_SOUNDCLOUD;
  bool b_last = b->source == STREAM_SOUNDCLOUD;
  if (a_last != b_last) return b_last;
  return stream_quality(aza_str(a->quality)) > stream_quality(aza_str(b->quality));
}
