#include "verses/verses.h"

#include <arm_neon.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/unicode.h"

// The first codes. END ends a line. AGAIN n: the line that was the nth new one; RUN n m: and the m after it. FORM, CAP, CAPS and LOWER say how the word
// after them is written where that isn't what one would expect. GAP is a space where none is expected.
enum { END, AGAIN, RUN, FORM, CAP, CAPS, LOWER, GAP, OWN };
enum { LONGEST = 128, MOST_LINES = 1 << 14, NOWHERE = UINT32_MAX, TAIL_LEAST = 256 };
static const char MAGIC[] = "azverse1";

typedef struct {
  char magic[8];
  uint32_t check;                               // of the rest of this head
  uint32_t ends, words, songs, found, texts, word_slots, song_slots, rest, unused;
  uint64_t raw, word_at, weight, folded, blob, slot_of_word, rest_at, text_at, slot_of_song, heads, text, size, text_size;
} Head;

typedef struct { uint32_t at, count; } Extra;
struct Verses {
  pthread_rwlock_t lock;
  char *path, *tail_path;
  int tail;
  off_t tail_size;
  bool unread;                                  // what is there couldn't be read just now: nothing is put in its place
  dispatch_group_t packing;                     // while a new file is made, of `made_of`; one at a time
  bool busy;
  AzaBuf since;                                 // and what came meanwhile, as it was given
  uint32_t least;                               // so many more songs, and it's time for another
  const uint8_t *map;
  size_t mapped;
  // What is packed.
  Head head;
  const uint32_t *word_at, *folded, *slot_of_word, *rest_at, *text_at, *slot_of_song;
  const uint8_t *weight, *blob, *heads, *text;
  uint8_t *gone;                                // of the packed songs: another took its place
  // What came since.
  AzaBuf more_blob, more_heads, more_text;
  AZA_LIST(Extra) more_words;                   // their codes go on from the packed ones
  AZA_LIST(uint32_t) more_rest_at;
  AZA_LIST(uint32_t) more_text_at;
  uint32_t *more_word_slots, *more_song_slots;
  uint32_t more_word_room, more_song_room, more_gone;
  uint64_t more_raw;
};

// ---- codes

static size_t put_code(uint8_t *out, uint32_t ends, uint32_t n) {
  uint8_t back[8];
  size_t k = 0;
  back[k++] = (uint8_t)(n % ends);
  for (uint32_t x = n / ends, on = 256 - ends; x > 0; x /= on) back[k++] = (uint8_t)(ends + --x % on);
  for (size_t i = 0; i < k; i++) out[i] = back[k - 1 - i];
  return k;
}
static void add_code(AzaBuf *buf, uint32_t ends, uint32_t n) {
  uint8_t code[8];
  aza_add(buf, aza_bytes(code, put_code(code, ends, n)));
}
static uint32_t take_code(const uint8_t **at, const uint8_t *end, uint32_t ends) {
  uint64_t x = 0;
  uint32_t on = 256 - ends;
  const uint8_t *p = *at;
  while (p < end && *p >= ends && x < UINT32_MAX) x = x * on + (*p++ - ends) + 1;
  uint32_t n = p < end ? (uint32_t)(x * ends + *p++) : END;
  *at = p;
  return n;
}

// ---- bits, for the times

typedef struct { AzaBuf *to; uint64_t held; int n; } Out;
static void put_bits(Out *o, uint64_t v, int n) {
  while (n > 0) {
    int k = n < 8 ? n : 8;
    o->held |= (v & ((1u << k) - 1)) << o->n;
    o->n += k;
    v >>= k;
    n -= k;
    for (; o->n >= 8; o->n -= 8, o->held >>= 8) aza_add_byte(o->to, (uint8_t)o->held);
  }
}
static void end_bits(Out *o) {
  if (o->n) aza_add_byte(o->to, (uint8_t)o->held);
  *o = (Out){.to = o->to};
}
typedef struct { const uint8_t *at, *end; uint64_t held; int n; } In;
static uint32_t get_bits(In *in, int n) {
  while (in->n < n) {
    in->held |= (uint64_t)(in->at < in->end ? *in->at++ : 0) << in->n;
    in->n += 8;
  }
  uint32_t v = (uint32_t)(in->held & (n == 32 ? UINT32_MAX : (1ull << n) - 1));
  in->held >>= n;
  in->n -= n;
  return v;
}
enum { FAR = 20 };
static int bits_of(uint32_t v, int k) { return v >> k < FAR ? (int)(v >> k) + 1 + k : FAR + 32; }
static void put_rice(Out *o, uint32_t v, int k) {
  uint32_t q = v >> k;
  if (q >= FAR) {
    put_bits(o, (1u << FAR) - 1, FAR);
    return put_bits(o, v, 32);
  }
  put_bits(o, (1u << q) - 1, (int)q + 1);
  put_bits(o, v & ((1u << k) - 1), k);
}
static uint32_t get_rice(In *in, int k) {
  uint32_t q = 0;
  while (q < FAR && get_bits(in, 1)) q++;
  if (q == FAR) return get_bits(in, 32);
  return q << k | (k ? get_bits(in, k) : 0);
}
typedef AZA_LIST(uint32_t) Numbers;
static int best_k(const uint32_t *all, size_t count) {
  int best = 0;
  uint64_t least = UINT64_MAX;
  for (int k = 0; k < 20; k++) {
    uint64_t bits = 0;
    for (size_t i = 0; i < count; i++) bits += (uint64_t)bits_of(all[i], k);
    if (bits < least) least = bits, best = k;
  }
  return best;
}
static uint32_t zigzag(int64_t v) { return v < 0 ? (uint32_t)(-v * 2 - 1) : (uint32_t)(v * 2); }
static int64_t unzigzag(uint32_t v) { return v & 1 ? -(int64_t)(v / 2) - 1 : v / 2; }

static void add_number(AzaBuf *buf, uint64_t n) {
  for (; n >= 128; n >>= 7) aza_add_byte(buf, (uint8_t)(n | 128));
  aza_add_byte(buf, (uint8_t)n);
}
static uint64_t take_number(const uint8_t **at, const uint8_t *end) {
  uint64_t n = 0;
  for (int s = 0; *at < end && s < 64; s += 7) {
    uint8_t b = *(*at)++;
    n |= (uint64_t)(b & 127) << s;
    if (b < 128) break;
  }
  return n;
}

// ---- words

// Written without spaces between words: each letter is one.
static bool stands_alone(uint32_t c) {
  return (c >= 0xe00 && c < 0x10a0) || (c >= 0x1780 && c < 0x1800) || (c >= 0x3040 && c < 0x3130) || (c >= 0x3400 && c < 0xa000) || (c >= 0xf900 && c < 0xfb00) || (c >= 0x20000 && c < 0x32000);
}
typedef enum { NOTHING, WORD, ALONE, BETWEEN } Piece;
static Piece take_piece(AzaStr *rest, AzaStr *piece) {
  if (!rest->length) return NOTHING;
  AzaStr at = *rest;
  uint32_t c = aza_take_char(&at);
  Piece kind = stands_alone(c) ? ALONE : aza_is_alphanumeric(c) ? WORD : BETWEEN;
  while (at.length) {
    AzaStr next = at;
    uint32_t d = aza_take_char(&next);
    bool goes_on;
    if (kind == ALONE) goes_on = aza_is_mark(d);
    else if (kind == BETWEEN) goes_on = !aza_is_alphanumeric(d) && !stands_alone(d);
    else {
      goes_on = (aza_is_alphanumeric(d) && !stands_alone(d)) || aza_is_mark(d);
      if (!goes_on && (d == '\'' || d == 0x2019) && next.length) {
        AzaStr after = next;
        uint32_t e = aza_take_char(&after);
        goes_on = aza_is_alphanumeric(e) && !stands_alone(e);
      }
    }
    if (!goes_on || (size_t)(next.at - rest->at) > LONGEST) break;
    at = next;
  }
  *piece = (AzaStr){rest->at, (size_t)(at.at - rest->at)};
  *rest = at;
  return kind;
}
static void add_upper(AzaBuf *buf, AzaStr s, bool all) {
  for (bool first = true; s.length; first = false) {
    uint32_t c = aza_take_char(&s), up = c;
    if (first || all) {
      if (c >= 'a' && c <= 'z') up = c - 32;
      else if ((c >= 0xe0 && c < 0xff && c != 0xf7) || (c >= 0x3b1 && c < 0x3ca && c != 0x3c2) || (c >= 0x430 && c < 0x450)) up = c - 32;
      else if (c >= 0x450 && c < 0x460) up = c - 80;
      else if (c >= 0x100 && c < 0x180 && c != 0x131 && c != 0x138) {   // capitals stand just before
        uint32_t low[3];
        if (aza_lower(c - 1, low) == 1 && low[0] == c) up = c - 1;
      }
    }
    aza_add_char(buf, up);
  }
}
static void add_plain(AzaBuf *buf, AzaStr s) {  // as it is looked for: "Beyoncé" is "beyonce", and "don’t" "dont"
  AzaBuf low = {0};
  aza_add_lower(&low, s);
  AzaStr rest = aza_all(&low);
  while (rest.length) {
    uint32_t c = aza_take_char(&rest), parts[18];
    size_t n = aza_decompose(c, parts);
    for (size_t i = 0; i < n; i++)
      if (!aza_is_mark(parts[i]) && parts[i] != '\'' && parts[i] != 0x2019) aza_add_char(buf, parts[i]);
  }
  aza_free(&low);
}

// A word's entry: what it is ('w': a word, 's': what stands between two, 'x': a word written like no other), how long, and itself in its commonest form.
static AzaStr entry(const Verses *v, uint32_t n, char *kind) {
  const uint8_t *at;
  if (n < v->head.words) {
    uint64_t from = v->word_at[n], room = v->head.slot_of_word - v->head.blob;
    if (from + 2 > room || from + 2 + v->blob[from + 1] > room) return *kind = 's', AZA_STR("");
    at = v->blob + from;
  } else if (n - v->head.words < v->more_words.count) at = (const uint8_t *)v->more_blob.at + v->more_words.items[n - v->head.words].at;
  else return *kind = 's', AZA_STR("");
  *kind = (char)at[0];
  return aza_bytes(at + 2, at[1]);
}
static uint32_t word_count(const Verses *v) { return v->head.words + (uint32_t)v->more_words.count; }
static uint64_t hash_of(char kind, AzaStr low) { return (aza_hash(low) ^ (uint64_t)kind) * 0x9E3779B97F4A7C15; }

typedef struct { AzaBuf low, other; } Room;     // to write in, again and again
static bool is_entry(const Verses *v, uint32_t n, char kind, AzaStr low, Room *room) {
  char its;
  AzaStr word = entry(v, n, &its);
  if (its != kind) return false;
  if (kind != 'w') return aza_same(word, low);
  if (word.length == low.length && memcmp(word.at, low.at, low.length) == 0) return true;
  aza_clear(&room->other);
  aza_add_lower(&room->other, word);
  return aza_same(aza_all(&room->other), low);
}
static uint32_t find_word(const Verses *v, char kind, AzaStr low, Room *room) {
  uint64_t h = hash_of(kind, low);
  if (v->head.words) {
    uint32_t mask = v->head.word_slots - 1, most = mask;
    for (uint32_t k = (uint32_t)(h >> 32) & mask; v->slot_of_word[k] && most--; k = (k + 1) & mask)
      if (v->slot_of_word[k] <= v->head.words && is_entry(v, v->slot_of_word[k] - 1, kind, low, room)) return v->slot_of_word[k] - 1;
  }
  if (v->more_word_room) {
    uint32_t mask = v->more_word_room - 1;
    for (uint32_t k = (uint32_t)(h >> 32) & mask; v->more_word_slots[k]; k = (k + 1) & mask)
      if (is_entry(v, v->more_word_slots[k] - 1, kind, low, room)) return v->more_word_slots[k] - 1;
  }
  return NOWHERE;
}
static uint32_t add_word(Verses *v, char kind, AzaStr word, AzaStr low) {
  if ((v->more_words.count + 1) * 2 > v->more_word_room) {
    uint32_t room = v->more_word_room ? v->more_word_room * 2 : 1024;
    uint32_t *slots = AZA_ARRAY(uint32_t, room);
    AzaBuf its = {0};
    for (size_t i = 0; i < v->more_words.count; i++) {
      char k_;
      AzaStr one = entry(v, v->head.words + (uint32_t)i, &k_);
      aza_clear(&its);
      if (k_ == 'w') aza_add_lower(&its, one);
      else aza_add(&its, one);
      uint32_t k = (uint32_t)(hash_of(k_, aza_all(&its)) >> 32) & (room - 1);
      while (slots[k]) k = (k + 1) & (room - 1);
      slots[k] = v->head.words + (uint32_t)i + 1;
    }
    aza_free(&its);
    free(v->more_word_slots);
    v->more_word_slots = slots;
    v->more_word_room = room;
  }
  uint32_t n = word_count(v), mask = v->more_word_room - 1, k = (uint32_t)(hash_of(kind, low) >> 32) & mask;
  AZA_PUSH(&v->more_words, ((Extra){(uint32_t)v->more_blob.length, 0}));
  aza_add_byte(&v->more_blob, (uint8_t)kind);
  aza_add_byte(&v->more_blob, (uint8_t)word.length);
  aza_add(&v->more_blob, word);
  while (v->more_word_slots[k]) k = (k + 1) & mask;
  v->more_word_slots[k] = n + 1;
  return n;
}

// ---- a text, as codes

typedef struct {
  Verses *v;
  Room *room;
  AzaBuf *out;                                  // codes; or NULL: they are only counted
  uint32_t (*seen)(void *context, char kind, AzaStr word, AzaStr low);
  void *context;
  bool capitals;
} Writing;

static void emit(Writing *w, uint32_t n) {
  if (w->out) add_code(w->out, w->v->head.ends, n);
}
static void emit_word(Writing *w, char kind, AzaStr word, bool first) {
  Room *room = w->room;
  aza_clear(&room->low);
  if (kind == 'w') aza_add_lower(&room->low, word);
  else aza_add(&room->low, word);
  AzaStr low = aza_all(&room->low);
  if (kind == 's' && aza_same(word, AZA_STR(" "))) return emit(w, GAP);
  if (w->seen) {
    w->seen(w->context, kind, word, low);
    if (!w->out) return;
  }
  uint32_t n = find_word(w->v, kind, low, room);
  if (n == NOWHERE) n = add_word(w->v, kind, word, low);
  if (n >= w->v->head.words) w->v->more_words.items[n - w->v->head.words].count++;
  if (kind == 's') return emit(w, OWN + n);
  char its;
  AzaStr form = entry(w->v, n, &its);
  bool raised = first && w->capitals;
  AzaBuf *other = &room->other;
  aza_clear(other);
  if (raised) add_upper(other, form, false);
  else aza_add(other, form);
  if (aza_same(aza_all(other), word)) return emit(w, OWN + n);
  if (aza_same(form, word)) return emit(w, FORM), emit(w, OWN + n);
  aza_clear(other);
  add_upper(other, low, false);
  if (aza_same(aza_all(other), word)) return emit(w, CAP), emit(w, OWN + n);
  aza_clear(other);
  add_upper(other, low, true);
  if (aza_same(aza_all(other), word)) return emit(w, CAPS), emit(w, OWN + n);
  if (aza_same(low, word)) return emit(w, LOWER), emit(w, OWN + n);
  n = find_word(w->v, 'x', word, room);
  if (n == NOWHERE) n = add_word(w->v, 'x', word, word);
  if (n >= w->v->head.words) w->v->more_words.items[n - w->v->head.words].count++;
  emit(w, OWN + n);
}
static void write_line(Writing *w, AzaStr line) {
  AzaStr rest = line, piece;
  Piece last = NOTHING;
  AzaStr gap = {0};
  for (Piece kind; (kind = take_piece(&rest, &piece)) != NOTHING;) {
    if (kind == BETWEEN) {
      gap = piece;
      if (last == NOTHING || !rest.length) emit_word(w, 's', piece, false), gap = (AzaStr){0};
      last = last == NOTHING ? BETWEEN : last;
      continue;
    }
    bool open = last == WORD || last == ALONE;
    AzaStr expected = open && last == WORD && kind == WORD ? AZA_STR(" ") : AZA_STR("");
    if (open && !aza_same(gap, expected)) emit_word(w, 's', gap, false);   // also none, inside a word too long for one code
    gap = (AzaStr){0};
    emit_word(w, 'w', piece, last == NOTHING);
    last = kind;
  }
  emit(w, END);
}
static bool starts_high(AzaStr line) {
  AzaStr rest = line, piece;
  Piece kind = take_piece(&rest, &piece);
  if (kind != WORD) return false;
  uint32_t c = aza_take_char(&piece), low[3];
  return aza_lower(c, low) != 1 || low[0] != c;
}
static void write_text(Writing *w, const StreamLyrics *l) {
  uint32_t high = 0, any = 0, fresh = 0;
  for (uint32_t i = 0; i < l->line_count; i++) {
    AzaStr rest = aza_str(l->lines[i].text), piece;
    if (take_piece(&rest, &piece) != WORD) continue;
    any++;
    high += starts_high(aza_str(l->lines[i].text));
  }
  w->capitals = high * 2 > any;
  uint32_t *is = AZA_ARRAY(uint32_t, l->line_count + 1);   // which new line each one is
  uint64_t *hash = AZA_ARRAY(uint64_t, l->line_count + 1);
  for (uint32_t i = 0; i < l->line_count; i++) {
    hash[i] = aza_hash(aza_str(l->lines[i].text));
    is[i] = NOWHERE;
    for (uint32_t k = 0; k < i && *l->lines[i].text; k++)
      if (hash[k] == hash[i] && strcmp(l->lines[k].text, l->lines[i].text) == 0) {
        is[i] = is[k];
        break;
      }
    if (is[i] == NOWHERE) {
      is[i] = fresh++;
      write_line(w, aza_str(l->lines[i].text));
      continue;
    }
    uint32_t run = 1;
    for (; i + run < l->line_count && *l->lines[i + run].text; run++) {
      uint32_t next = is[i] + run, k = 0;
      while (k < i && is[k] != next) k++;
      if (k == i || strcmp(l->lines[k].text, l->lines[i + run].text) != 0) break;
      hash[i + run] = hash[k];
      is[i + run] = next;
    }
    emit(w, run > 1 ? RUN : AGAIN);
    emit(w, is[i]);
    if (run > 1) emit(w, run);
    i += run - 1;
  }
  free(is);
  free(hash);
}

typedef struct { uint32_t from, to; } Lines;
typedef struct { AzaBuf text; AZA_LIST(Lines) fresh; AZA_LIST(uint32_t) order; } Reading;
static void read_words(const Verses *v, const uint8_t **at, const uint8_t *end, bool capitals, AzaBuf *out, void (*each)(void *context, uint32_t word, size_t from, size_t to), void *context) {
  Piece last = NOTHING;
  uint32_t how = 0;
  bool first = true, gap = false;
  while (*at < end) {
    uint32_t n = take_code(at, end, v->head.ends);
    if (n == END) return;
    if (n == AGAIN || n == RUN) return;         // not within a line
    if (n == GAP) {
      aza_add_byte(out, ' ');
      gap = true;
      if (last == NOTHING) last = BETWEEN;
      continue;
    }
    if (n < OWN) {
      how = n;
      continue;
    }
    if (n - OWN >= word_count(v)) continue;
    char kind;
    AzaStr word = entry(v, n - OWN, &kind);
    if (kind == 's') {
      aza_add(out, word);
      gap = true;
      if (last == NOTHING) last = BETWEEN;
      continue;
    }
    AzaStr peek = word;
    Piece its = stands_alone(aza_take_char(&peek)) ? ALONE : WORD;
    if (!gap && last == WORD && its == WORD) aza_add_byte(out, ' ');
    size_t from = out->length;
    bool raised = first && last == NOTHING && capitals;
    if (kind == 'x' || how == FORM || (!how && !raised)) aza_add(out, word);
    else if (!how) add_upper(out, word, false);
    else {
      AzaBuf low = {0};
      aza_add_lower(&low, word);
      if (how == LOWER) aza_add(out, aza_all(&low));
      else add_upper(out, aza_all(&low), how == CAPS);
      aza_free(&low);
    }
    if (each) each(context, n - OWN, from, out->length);
    how = 0;
    first = gap = false;
    last = its;
  }
}
static void read_text(const Verses *v, const uint8_t *at, const uint8_t *end, uint32_t lines, bool capitals, Reading *r) {
  while (at < end && r->order.count < lines) {
    const uint8_t *was = at;
    uint32_t n = take_code(&at, end, v->head.ends);
    if (n == AGAIN || n == RUN) {
      uint32_t from = take_code(&at, end, v->head.ends), run = n == RUN ? take_code(&at, end, v->head.ends) : 1;
      if (!r->fresh.count) return;
      for (uint32_t i = 0; i < run && r->order.count < lines; i++) AZA_PUSH(&r->order, from + i < r->fresh.count ? from + i : 0);
      continue;
    }
    at = was;
    uint32_t from = (uint32_t)r->text.length;
    read_words(v, &at, end, capitals, &r->text, NULL, NULL);
    AZA_PUSH(&r->order, (uint32_t)r->fresh.count);
    AZA_PUSH(&r->fresh, ((Lines){from, (uint32_t)r->text.length}));
    aza_add_byte(&r->text, 0);
  }
}

// ---- a song: whose it is, and its times

static const char *const SOURCES[] = {"", "Spotify", "LRCLIB", "Embedded", "LRC file", "LRCLIB ahead"};
static const char DIGITS[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
static const char SPOTIFY[] = "spotify:track:";

static void add_name(AzaBuf *buf, AzaStr song) {
  if (song.length == 36 && aza_starts(song, AZA_STR("spotify:track:"))) {
    unsigned __int128 n = 0;
    bool good = true;
    for (size_t i = 14; i < 36; i++) {
      const char *d = memchr(DIGITS, song.at[i], 62);
      good = good && d;
      n = n * 62 + (d ? (unsigned)(d - DIGITS) : 0);
    }
    char back[23] = "";
    unsigned __int128 m = n;
    for (int i = 21; i >= 0; i--, m /= 62) back[i] = DIGITS[(int)(m % 62)];
    if (good && memcmp(back, song.at + 14, 22) == 0) {   // or it is more than 128 bits
      aza_add_byte(buf, 0);
      return aza_add(buf, aza_bytes(&n, 16));
    }
  }
  aza_add_byte(buf, (uint8_t)(song.length < 254 ? song.length + 1 : 255));
  aza_add(buf, (AzaStr){song.at, song.length < 254 ? song.length : 254});
}
static AzaStr take_name(const uint8_t **at, const uint8_t *end, char out[256]) {
  size_t left = *at < end ? (size_t)(end - *at) : 0;
  if (!left || left < (**at ? (size_t)**at : 17)) return *at = end, (AzaStr){"", 0};
  uint8_t kind = *(*at)++;
  if (kind) {
    memcpy(out, *at, kind - 1);
    *at += kind - 1;
    out[kind - 1] = 0;
    return (AzaStr){out, kind - 1u};
  }
  unsigned __int128 n;
  memcpy(&n, *at, 16);
  *at += 16;
  memcpy(out, SPOTIFY, 14);
  for (int i = 35; i >= 14; i--, n /= 62) out[i] = DIGITS[(int)(n % 62)];
  out[36] = 0;
  return (AzaStr){out, 36};
}

enum { HAS_TIMES = 1, HAS_WORDS = 2, HAS_CAPITALS = 4, FINE = 8, IS_NONE = 16 };   // and from bit 5 on how it is timed
static bool own_pieces(const StreamLyricLine *line) {      // timed word by word, each with the space after it
  const char *at = line->text;
  for (uint32_t i = 0; i < line->word_count; i++) {
    size_t n = strcspn(at, " ");
    n += strspn(at + n, " ");
    if (strlen(line->words[i].text) != n || strncmp(line->words[i].text, at, n) != 0) return false;
    at += n;
  }
  return !*at;
}
static void add_head(AzaBuf *buf, AzaStr song, const StreamLyrics *l, int64_t at, bool capitals) {
  add_name(buf, song);
  if (!l) {
    aza_add_byte(buf, IS_NONE);
    return add_number(buf, (uint64_t)(at < 0 ? 0 : at) / 3600);
  }
  bool times = false, words = false, fine = false;
  for (uint32_t i = 0; i < l->line_count; i++) {
    const StreamLyricLine *line = &l->lines[i];
    times |= line->start_ms >= 0;
    fine |= line->start_ms > 0 && line->start_ms % 10;
    words |= line->word_count > 0;
    for (uint32_t k = 0; k < line->word_count; k++) fine |= line->words[k].start_ms % 10 != 0;
  }
  aza_add_byte(buf, (uint8_t)((times ? HAS_TIMES : 0) | (words ? HAS_WORDS : 0) | (capitals ? HAS_CAPITALS : 0) | (fine ? FINE : 0) | l->sync << 5));
  uint8_t source = 255;
  for (size_t i = 0; i < sizeof SOURCES / sizeof *SOURCES; i++)
    if (strcmp(SOURCES[i], l->source ? l->source : "") == 0) source = (uint8_t)i;
  size_t long_ = l->source ? strnlen(l->source, 100) : 0;
  aza_add_byte(buf, source < 255 ? source : (uint8_t)(100 + long_));
  if (source == 255) aza_add(buf, (AzaStr){l->source, long_});
  add_number(buf, l->line_count);
  if (!times && !words) return;
  int64_t unit = fine ? 1 : 10, last = 0;
  Numbers all = {0};
  for (uint32_t i = 0; i < l->line_count; i++) {
    int64_t t = l->lines[i].start_ms;
    AZA_PUSH(&all, t < 0 ? 0 : zigzag((t - last) / unit) + 1);
    if (t >= 0) last = t;
  }
  Out out = {.to = buf};
  int k = best_k(all.items, all.count);
  put_bits(&out, (uint32_t)k, 5);
  for (size_t i = 0; i < all.count; i++) put_rice(&out, all.items[i], k);
  if (words) {
    all.count = 0;
    for (uint32_t i = 0; i < l->line_count; i++) {
      last = l->lines[i].start_ms < 0 ? 0 : l->lines[i].start_ms;
      for (uint32_t w = 0; w < l->lines[i].word_count; w++) {
        AZA_PUSH(&all, zigzag(((int64_t)l->lines[i].words[w].start_ms - last) / unit));
        last = l->lines[i].words[w].start_ms;
      }
    }
    k = best_k(all.items, all.count);
    put_bits(&out, (uint32_t)k, 5);
    size_t n = 0;
    for (uint32_t i = 0; i < l->line_count; i++) {
      const StreamLyricLine *line = &l->lines[i];
      put_rice(&out, line->word_count, 3);
      if (!line->word_count) continue;
      bool own = own_pieces(line);
      put_bits(&out, own, 1);
      for (uint32_t w = 0; w < line->word_count; w++) {
        put_rice(&out, all.items[n++], k);
        if (own) continue;
        size_t bytes = strlen(line->words[w].text);
        put_rice(&out, (uint32_t)bytes, 3);
        for (size_t b = 0; b < bytes; b++) put_bits(&out, (uint8_t)line->words[w].text[b], 8);
      }
    }
  }
  end_bits(&out);
  free(all.items);
}

typedef struct { uint8_t flags; AzaStr source; uint32_t lines; int64_t none_at; const uint8_t *times; } About;
static About take_about(const uint8_t *at, const uint8_t *end) {
  if (at >= end) return (About){.flags = IS_NONE, .times = end};
  About a = {.flags = *at++};
  if (a.flags & IS_NONE) {
    a.flags = IS_NONE;
    a.times = end;
    a.none_at = (int64_t)take_number(&at, end) * 3600;
    return a;
  }
  uint8_t source = at < end ? *at++ : 0;
  size_t left = (size_t)(end - at);
  if (source < sizeof SOURCES / sizeof *SOURCES) a.source = aza_str(SOURCES[source]);
  else if (source >= 100 && source - 100u <= left) a.source = aza_bytes(at, source - 100u), at += source - 100;
  uint64_t lines = take_number(&at, end);
  a.lines = lines < MOST_LINES ? (uint32_t)lines : MOST_LINES;
  a.times = at;
  return a;
}
static void read_song(const Verses *v, const About *a, const uint8_t *heads_end, const uint8_t *text, const uint8_t *text_end, AzaArena *arena, StreamLyrics *l) {
  Reading r = {0};
  read_text(v, text, text_end, a->lines, a->flags & HAS_CAPITALS, &r);
  const char **fresh = AZA_PUTS(arena, const char *, r.fresh.count + 1);
  for (size_t i = 0; i < r.fresh.count; i++) fresh[i] = aza_put_text(arena, (AzaStr){r.text.at + r.fresh.items[i].from, r.fresh.items[i].to - r.fresh.items[i].from});
  StreamLyricLine *lines = AZA_PUTS(arena, StreamLyricLine, a->lines + 1);
  *l = (StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = (StreamLyricSync)(a->flags >> 5 > STREAM_WORDS ? 0 : a->flags >> 5), .lines = lines, .line_count = (uint32_t)r.order.count, .source = aza_put_text(arena, a->source.length ? a->source : AZA_STR(""))};
  for (size_t i = 0; i < r.order.count; i++) lines[i] = (StreamLyricLine){.start_ms = -1, .text = fresh[r.order.items[i]]};
  if (a->flags & (HAS_TIMES | HAS_WORDS)) {
    In in = {.at = a->times, .end = heads_end};
    int64_t unit = a->flags & FINE ? 1 : 10, last = 0;
    int k = (int)get_bits(&in, 5);
    for (uint32_t i = 0; i < a->lines; i++) {
      uint32_t d = get_rice(&in, k);
      if (!d) continue;
      last += unzigzag(d - 1) * unit;
      if (i < l->line_count) lines[i].start_ms = last;
    }
    if (a->flags & HAS_WORDS) {
      k = (int)get_bits(&in, 5);
      AzaBuf piece = {0};
      for (uint32_t i = 0; i < l->line_count; i++) {
        uint32_t n = get_rice(&in, 3);
        if (in.at >= in.end && !in.n) break;
        if (!n || n > 4096) continue;
        StreamLyricWord *words = AZA_PUTS(arena, StreamLyricWord, n);
        bool own = get_bits(&in, 1);
        const char *at = lines[i].text;
        last = lines[i].start_ms < 0 ? 0 : lines[i].start_ms;
        for (uint32_t w = 0; w < n; w++) {
          last += unzigzag(get_rice(&in, k)) * unit;
          aza_clear(&piece);
          if (own) {
            size_t m = strcspn(at, " ");
            m += strspn(at + m, " ");
            aza_add(&piece, (AzaStr){at, m});
            at += m;
          } else {
            uint32_t bytes = get_rice(&in, 3);
            for (uint32_t b = 0; b < bytes && in.at <= in.end && b < 4096; b++) aza_add_byte(&piece, (uint8_t)get_bits(&in, 8));
          }
          words[w] = (StreamLyricWord){.start_ms = (uint32_t)last, .text = aza_put_text(arena, piece.length ? aza_all(&piece) : AZA_STR(""))};
        }
        lines[i].words = words;
        lines[i].word_count = n;
      }
      aza_free(&piece);
    }
  }
  aza_free(&r.text);
  free(r.fresh.items);
  free(r.order.items);
}

// ---- where songs are

typedef struct { bool packed; uint32_t n; } Place;
static const uint8_t *head_of(const Verses *v, Place p) {
  if (!p.packed) return (const uint8_t *)v->more_heads.at + v->more_rest_at.items[p.n];
  uint64_t size = v->head.text - v->head.heads, at = v->rest_at[p.n];
  return v->heads + (at < size ? at : size);
}
typedef struct { const uint8_t *at, *end; } Bytes;
static Bytes text_of(const Verses *v, Place p) {
  uint64_t size = p.packed ? v->head.text_size : v->more_text.length, at = p.packed ? v->text_at[p.n] : v->more_text_at.items[p.n];
  const uint8_t *text = p.packed ? v->text : (const uint8_t *)v->more_text.at;
  return size ? (Bytes){text + (at < size ? at : size), text + size} : (Bytes){0};
}
static const uint8_t *heads_end(const Verses *v, Place p) { return p.packed ? v->text : (const uint8_t *)v->more_heads.at + v->more_heads.length; }
static bool find_song(const Verses *v, AzaStr song, Place *place) {
  uint32_t h = (uint32_t)(aza_hash(song) * 0x9E3779B97F4A7C15 >> 32);
  char name[256];
  if (v->more_song_room)
    for (uint32_t mask = v->more_song_room - 1, k = h & mask; v->more_song_slots[k]; k = (k + 1) & mask) {
      *place = (Place){false, v->more_song_slots[k] - 1};
      const uint8_t *at = head_of(v, *place), *stop = heads_end(v, *place);
      if (aza_same(take_name(&at, stop, name), song)) return true;
    }
  if (v->head.songs)
    for (uint32_t mask = v->head.song_slots - 1, k = h & mask, most = mask; v->slot_of_song[k] && most--; k = (k + 1) & mask) {
      *place = (Place){true, v->slot_of_song[k] - 1};
      if (place->n >= v->head.songs) continue;
      const uint8_t *at = head_of(v, *place), *stop = heads_end(v, *place);
      if (!(v->gone[place->n / 8] >> place->n % 8 & 1) && aza_same(take_name(&at, stop, name), song)) return true;
    }
  return false;
}
static void slot_song(Verses *v, uint32_t n, AzaStr song) {   // the newest one is found
  if ((v->more_rest_at.count + 1) * 2 > v->more_song_room) {
    uint32_t room = v->more_song_room ? v->more_song_room * 2 : 1024;
    uint32_t *old = v->more_song_slots, was = v->more_song_room;
    v->more_song_slots = AZA_ARRAY(uint32_t, room);
    v->more_song_room = room;
    for (uint32_t i = 0; i < was; i++) {
      if (!old[i]) continue;
      char name[256];
      const uint8_t *at = head_of(v, (Place){false, old[i] - 1}), *stop = heads_end(v, (Place){false, 0});
      uint32_t k = (uint32_t)(aza_hash(take_name(&at, stop, name)) * 0x9E3779B97F4A7C15 >> 32) & (room - 1);
      while (v->more_song_slots[k]) k = (k + 1) & (room - 1);
      v->more_song_slots[k] = old[i];
    }
    free(old);
  }
  uint32_t mask = v->more_song_room - 1, k = (uint32_t)(aza_hash(song) * 0x9E3779B97F4A7C15 >> 32) & mask;
  for (; v->more_song_slots[k]; k = (k + 1) & mask) {
    char name[256];
    const uint8_t *at = head_of(v, (Place){false, v->more_song_slots[k] - 1}), *stop = heads_end(v, (Place){false, 0});
    if (aza_same(take_name(&at, stop, name), song)) {
      v->more_gone++;
      break;
    }
  }
  v->more_song_slots[k] = n + 1;
}
static uint64_t plain_size(const StreamLyrics *l) {
  uint64_t n = 0;
  for (uint32_t i = 0; i < l->line_count; i++) n += strlen(l->lines[i].text) + 1;
  return n;
}
static void take_in(Verses *v, AzaStr song, const StreamLyrics *l, int64_t at) {
  Place was;
  if (find_song(v, song, &was) && was.packed) v->gone[was.n / 8] |= (uint8_t)(1 << was.n % 8);
  uint32_t n = (uint32_t)v->more_rest_at.count, text_at = l ? (uint32_t)v->more_text.length : NOWHERE;
  Room room = {0};
  Writing w = {.v = v, .room = &room, .out = &v->more_text};
  if (l) write_text(&w, l), v->more_raw += plain_size(l);
  AZA_PUSH(&v->more_rest_at, (uint32_t)v->more_heads.length);
  AZA_PUSH(&v->more_text_at, text_at);
  add_head(&v->more_heads, song, l, at, w.capitals);
  slot_song(v, n, song);
  aza_free(&room.low);
  aza_free(&room.other);
}

// ---- the file

static uint32_t check_of(const Head *h) { return (uint32_t)aza_hash(aza_bytes((const uint8_t *)h + offsetof(Head, ends), sizeof *h - offsetof(Head, ends))); }
static bool lies_well(const Head *h, uint64_t size) {         // each part in its place, and none over another
  const uint64_t parts[][2] = {{h->word_at, 4ull * h->words}, {h->weight, h->words}, {h->folded, 4ull * h->words}, {h->blob, 0}, {h->slot_of_word, 4ull * h->word_slots}, {h->rest_at, 4ull * h->songs},
                               {h->text_at, 4ull * h->songs}, {h->slot_of_song, 4ull * h->song_slots}, {h->heads, 0}, {h->text, h->text_size}};
  uint64_t at = sizeof *h;
  for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
    if (parts[i][0] < at || parts[i][0] % 8 || parts[i][0] > size || parts[i][1] > size - parts[i][0]) return false;
    at = parts[i][0] + parts[i][1];
  }
  return at == size && h->ends >= 32 && h->ends < 256 && h->rest <= h->words && h->found <= h->songs && h->word_slots > h->words && h->song_slots > h->songs && !(h->word_slots & (h->word_slots - 1)) &&
         !(h->song_slots & (h->song_slots - 1));
}
// A file that isn't there, or isn't one of these, is an empty one. One that can't be read just now is another thing: `unread`.
static void open_packed(Verses *v) {
  int file = open(v->path, O_RDONLY | O_CLOEXEC);
  struct stat is;
  v->head = (Head){.ends = 192};
  if (file < 0) {
    v->unread = errno != ENOENT;
    return;
  }
  bool known = fstat(file, &is) == 0, some = known && is.st_size > (off_t)sizeof(Head);
  void *map = some ? mmap(NULL, (size_t)is.st_size, PROT_READ, MAP_PRIVATE, file, 0) : MAP_FAILED;
  close(file);
  v->unread = !known || (some && map == MAP_FAILED);
  if (map == MAP_FAILED) return;
  Head h;
  memcpy(&h, map, sizeof h);
  if (memcmp(h.magic, MAGIC, 8) != 0 || h.check != check_of(&h) || h.size != (uint64_t)is.st_size || !lies_well(&h, h.size)) {
    munmap(map, (size_t)is.st_size);
    return;
  }
  const uint8_t *m = v->map = map;
  v->mapped = (size_t)is.st_size;
  v->head = h;
  v->word_at = (const uint32_t *)(m + h.word_at);
  v->weight = m + h.weight;
  v->folded = (const uint32_t *)(m + h.folded);
  v->blob = m + h.blob;
  v->slot_of_word = (const uint32_t *)(m + h.slot_of_word);
  v->rest_at = (const uint32_t *)(m + h.rest_at);
  v->text_at = (const uint32_t *)(m + h.text_at);
  v->slot_of_song = (const uint32_t *)(m + h.slot_of_song);
  v->heads = m + h.heads;
  v->text = m + h.text;
  v->gone = AZA_ARRAY(uint8_t, h.songs / 8 + 1);
}
static void let_more_go(Verses *v) {
  aza_free(&v->more_blob);
  aza_free(&v->more_heads);
  aza_free(&v->more_text);
  free(v->more_words.items);
  free(v->more_rest_at.items);
  free(v->more_text_at.items);
  free(v->more_word_slots);
  free(v->more_song_slots);
}
static void let_go(Verses *v) {
  if (v->map) munmap((void *)v->map, v->mapped);
  free(v->gone);
  let_more_go(v);
}

// A song in the file of what came since, as it was given.
static void add_long(AzaBuf *buf, AzaStr s) {
  add_number(buf, s.length);
  aza_add(buf, s);
}
static void add_given(AzaBuf *buf, AzaStr song, const StreamLyrics *l, int64_t at) {
  AzaBuf its = {0};
  add_long(&its, song);
  add_number(&its, (uint64_t)(at < 0 ? 0 : at));
  aza_add_byte(&its, l ? (uint8_t)(l->sync + 1) : 0);
  if (l) {
    add_long(&its, aza_str(l->source ? l->source : ""));
    add_number(&its, l->line_count);
    for (uint32_t i = 0; i < l->line_count; i++) {
      add_number(&its, (uint64_t)(l->lines[i].start_ms + 1));
      add_long(&its, aza_str(l->lines[i].text));
      add_number(&its, l->lines[i].word_count);
      for (uint32_t w = 0; w < l->lines[i].word_count; w++) {
        add_number(&its, l->lines[i].words[w].start_ms);
        add_long(&its, aza_str(l->lines[i].words[w].text));
      }
    }
  }
  uint8_t head[8];
  aza_put_le32(head, (uint32_t)its.length);
  aza_put_le32(head + 4, (uint32_t)aza_hash(aza_all(&its)));
  aza_add(buf, aza_bytes(head, 8));
  aza_add(buf, aza_all(&its));
  aza_free(&its);
}
static AzaStr take_long(const uint8_t **at, const uint8_t *end) {
  uint64_t n = take_number(at, end);
  if (n > (uint64_t)(end - *at)) n = (uint64_t)(end - *at);
  AzaStr s = aza_bytes(*at, (size_t)n);
  *at += n;
  return s;
}
static size_t read_tail(Verses *v, AzaStr all) {              // how much of it is whole
  const uint8_t *at = (const uint8_t *)all.at, *end = at + all.length;
  while (end - at >= 8) {
    uint32_t n = aza_le32(at);
    if (n > (uint64_t)(end - at) - 8 || (uint32_t)aza_hash(aza_bytes(at + 8, n)) != aza_le32(at + 4)) break;
    const uint8_t *p = at + 8, *stop = p + n;
    AzaArena arena = {0};
    AzaStr song = take_long(&p, stop);
    int64_t when = (int64_t)take_number(&p, stop);
    uint8_t sync = p < stop ? *p++ : 0;
    StreamLyrics l = {.state = STREAM_LYRICS_FOUND, .sync = (StreamLyricSync)(sync ? sync - 1 : 0)};
    if (sync) {
      l.source = aza_put_text(&arena, take_long(&p, stop));
      if (!l.source) l.source = "";
      uint32_t lines = (uint32_t)take_number(&p, stop);
      if (lines > n || lines > MOST_LINES) lines = 0;
      StreamLyricLine *line = AZA_PUTS(&arena, StreamLyricLine, lines + 1);
      for (uint32_t i = 0; i < lines; i++, line++) {
        line->start_ms = (int64_t)take_number(&p, stop) - 1;
        const char *text = aza_put_text(&arena, take_long(&p, stop));
        line->text = text ? text : "";
        uint32_t words = (uint32_t)take_number(&p, stop);
        if (!words || words > n) continue;
        StreamLyricWord *word = AZA_PUTS(&arena, StreamLyricWord, words);
        line->words = word;
        line->word_count = words;
        for (uint32_t w = 0; w < words; w++) {
          word[w].start_ms = (uint32_t)take_number(&p, stop);
          const char *its = aza_put_text(&arena, take_long(&p, stop));
          word[w].text = its ? its : "";
        }
      }
      l.lines = line - lines;
      l.line_count = lines;
    }
    take_in(v, song, sync ? &l : NULL, when);
    aza_arena_free(&arena);
    at = stop;
  }
  return (size_t)(at - (const uint8_t *)all.at);
}

// ---- packing

typedef struct { const char *word; uint32_t length, lows, highs, alls; uint64_t count; uint32_t rank; char kind; } Tally;
typedef struct { AzaArena arena; AZA_LIST(Tally) all; uint32_t *slots, room; } Tallies;
static uint32_t tally(void *context, char kind, AzaStr word, AzaStr low) {
  Tallies *t = context;
  if ((t->all.count + 1) * 2 > t->room) {
    uint32_t room = t->room ? t->room * 2 : 4096;
    uint32_t *slots = AZA_ARRAY(uint32_t, room);
    for (size_t i = 0; i < t->all.count; i++) {
      const Tally *a = t->all.items + i;
      uint32_t k = (uint32_t)(hash_of(a->kind, (AzaStr){a->word, a->length}) >> 32) & (room - 1);
      while (slots[k]) k = (k + 1) & (room - 1);
      slots[k] = (uint32_t)i + 1;
    }
    free(t->slots);
    t->slots = slots;
    t->room = room;
  }
  uint32_t mask = t->room - 1, k = (uint32_t)(hash_of(kind, low) >> 32) & mask;
  for (; t->slots[k]; k = (k + 1) & mask) {
    const Tally *a = t->all.items + t->slots[k] - 1;
    if (a->kind == kind && a->length == low.length && memcmp(a->word, low.at, low.length) == 0) break;
  }
  if (!t->slots[k]) {
    AZA_PUSH(&t->all, ((Tally){.word = aza_put_str(&t->arena, low).at, .length = (uint32_t)low.length, .kind = kind}));
    t->slots[k] = (uint32_t)t->all.count;
  }
  Tally *a = t->all.items + t->slots[k] - 1;
  a->count++;
  if (kind == 'w') {
    AzaBuf form = {0};
    if (aza_same(word, low)) a->lows++;
    else {
      add_upper(&form, low, false);
      if (aza_same(aza_all(&form), word)) a->highs++;
      else {
        aza_clear(&form);
        add_upper(&form, low, true);
        if (aza_same(aza_all(&form), word)) a->alls++;
        else tally(t, 'x', word, word);
      }
    }
    aza_free(&form);
  }
  return 0;
}
static int commonest(const void *a, const void *b) {
  const Tally *x = a, *y = b;
  if (x->count != y->count) return x->count < y->count ? 1 : -1;
  int by = memcmp(x->word, y->word, x->length < y->length ? x->length : y->length);
  return by ? by : x->length != y->length ? (x->length > y->length ? 1 : -1) : x->kind - y->kind;
}
static uint32_t best_ends(const Tally *all, size_t count) {   // how many bytes end a code, for the least bytes in all
  uint64_t least = UINT64_MAX, *upto = AZA_ARRAY(uint64_t, count + 1);
  uint32_t best = 192;
  for (size_t i = 0; i < count; i++) upto[i + 1] = upto[i] + all[i].count;
  for (uint32_t s = 128; s < 252; s += 4) {
    uint64_t bytes = 0, from = 0, many = s - OWN;
    for (int n = 1; from < count && n < 6; n++) {
      uint64_t to = from + many < count ? from + many : count;
      bytes += (uint64_t)n * (upto[to] - upto[from]);
      from = to;
      many = (n == 1 ? s : many) * (256 - s);
    }
    if (bytes < least) least = bytes, best = s;
  }
  free(upto);
  return best;
}

typedef struct { Place place; uint64_t text; uint32_t order; } Song;
static int by_text(const void *a, const void *b) {
  const Song *x = a, *y = b;
  return x->text != y->text ? (x->text > y->text) - (x->text < y->text) : (x->order > y->order) - (x->order < y->order);
}
typedef struct { const char *word; uint32_t length, rank; } Folded;
static int by_letters(const void *a, const void *b) {
  const Folded *x = a, *y = b;
  int by = memcmp(x->word, y->word, x->length < y->length ? x->length : y->length);
  return by ? by : x->length != y->length ? (x->length > y->length) - (x->length < y->length) : (x->rank > y->rank) - (x->rank < y->rank);
}
typedef struct { int file; uint64_t length; bool good; AzaBuf held; } Sink;
static void flush(Sink *s) {
  for (size_t at = 0; s->good && at < s->held.length;) {
    ssize_t n = write(s->file, s->held.at + at, s->held.length - at);
    if (n > 0) at += (size_t)n;
    else s->good = n < 0 && errno == EINTR;
  }
  aza_clear(&s->held);
}
static uint64_t section(Sink *s, const void *at, size_t bytes) {
  while (s->length % 8) aza_add_byte(&s->held, 0), s->length++;
  uint64_t is = s->length;
  const char *from = at;
  for (size_t done = 0; done < bytes && s->good;) {
    size_t n = bytes - done < 1 << 20 ? bytes - done : 1 << 20;
    aza_add(&s->held, aza_bytes(from + done, n));
    done += n;
    if (s->held.length >= 1 << 20) flush(s);
  }
  s->length += bytes;
  return is;
}
static uint32_t slots_for(size_t n) {
  uint32_t room = 16;
  while (room < n + n / 2) room *= 2;
  return room;
}

// Makes the file anew from all there is in `v`, which stays as it is. It is on the disk for good before it takes the old one's place.
static bool build(const Verses *v) {
  AZA_LIST(Song) songs = {0};
  for (uint32_t i = 0; i < v->head.songs; i++)
    if (!(v->gone[i / 8] >> i % 8 & 1)) AZA_PUSH(&songs, ((Song){.place = {true, i}}));
  for (uint32_t i = 0; i < v->more_song_room; i++)
    if (v->more_song_slots[i]) AZA_PUSH(&songs, ((Song){.place = {false, v->more_song_slots[i] - 1}}));
  // First what words there are, then the same again with their codes.
  Tallies t = {0};
  Verses new = {.head = {.ends = 192}};
  Room room = {0};
  AzaBuf text = {0}, heads = {0};
  uint32_t *rest_at = AZA_ARRAY(uint32_t, songs.count + 1), *text_at = AZA_ARRAY(uint32_t, songs.count + 1);
  uint32_t found = 0, texts = 0;
  uint64_t raw = 0;
  AzaBuf blob = {0};
  uint32_t *word_at = NULL, *slots = NULL;
  for (int pass = 0; pass < 2; pass++) {
    uint64_t last = 0;
    uint32_t last_at = 0;
    bool last_high = false;
    for (size_t i = 0; i < songs.count; i++) {
      Song *s = songs.items + i;
      char name[256];
      const uint8_t *at = head_of(v, s->place), *stop = heads_end(v, s->place);
      AzaStr song = take_name(&at, stop, name);
      About about = take_about(at, stop);
      if (about.flags & IS_NONE) {
        s->text = UINT64_MAX;
        if (pass) {
          rest_at[i] = (uint32_t)heads.length;
          text_at[i] = NOWHERE;
          add_head(&heads, song, NULL, about.none_at, false);
        }
        continue;
      }
      AzaArena arena = {0};
      StreamLyrics l;
      Bytes its = text_of(v, s->place);
      read_song(v, &about, stop, its.at, its.end, &arena, &l);
      if (!pass) {
        uint64_t h = 1;
        for (uint32_t k = 0; k < l.line_count; k++) h = (h ^ aza_hash(aza_str(l.lines[k].text))) * 0x9E3779B97F4A7C15 + 1;
        s->text = h == UINT64_MAX ? 0 : h;
        s->order = (uint32_t)i;
        Writing w = {.v = &new, .room = &room, .seen = tally, .context = &t};
        write_text(&w, &l);
      } else {
        found++;
        raw += plain_size(&l);
        rest_at[i] = (uint32_t)heads.length;
        if (s->text == last && texts) text_at[i] = last_at;
        else {
          text_at[i] = last_at = (uint32_t)text.length;
          Writing w = {.v = &new, .room = &room, .out = &text};
          write_text(&w, &l);
          last_high = w.capitals;
          texts++;
        }
        last = s->text;
        add_head(&heads, song, &l, 0, last_high);
      }
      aza_arena_free(&arena);
    }
    if (pass) break;
    qsort(songs.items, songs.count, sizeof *songs.items, by_text);
    qsort(t.all.items, t.all.count, sizeof *t.all.items, commonest);
    new.head.ends = best_ends(t.all.items, t.all.count);
    new.head.words = (uint32_t)t.all.count;
    new.head.word_slots = slots_for(t.all.count);
    word_at = AZA_ARRAY(uint32_t, t.all.count + 1);
    slots = AZA_ARRAY(uint32_t, new.head.word_slots);
    for (size_t i = 0; i < t.all.count; i++) {
      const Tally *a = t.all.items + i;
      AzaStr low = {a->word, a->length};
      word_at[i] = (uint32_t)blob.length;
      aza_add_byte(&blob, (uint8_t)a->kind);
      aza_add_byte(&blob, 0);
      size_t from = blob.length;
      if (a->kind == 'w' && a->highs > a->lows && a->highs >= a->alls) add_upper(&blob, low, false);
      else if (a->kind == 'w' && a->alls > a->lows) add_upper(&blob, low, true);
      else aza_add(&blob, low);
      blob.at[from - 1] = (char)(blob.length - from);
      uint32_t k = (uint32_t)(hash_of(a->kind, low) >> 32) & (new.head.word_slots - 1);
      while (slots[k]) k = (k + 1) & (new.head.word_slots - 1);
      slots[k] = (uint32_t)i + 1;
    }
    new.word_at = word_at;
    new.slot_of_word = slots;
    new.blob = (const uint8_t *)blob.at;
    new.head.slot_of_word = blob.length;          // how long they are, for `entry`
  }
  // The words again, in the order of their letters, to find those that begin alike.
  Folded *fold = AZA_ARRAY(Folded, t.all.count + 1);
  AzaArena letters = {0};
  uint32_t fold_n = 0;
  uint8_t *weight = AZA_ARRAY(uint8_t, t.all.count + 1);
  for (size_t i = 0; i < t.all.count; i++) {
    weight[i] = (uint8_t)fmin(255, log2((double)t.all.items[i].count) * 8);
    if (t.all.items[i].kind == 's') continue;
    aza_clear(&room.other);
    add_plain(&room.other, (AzaStr){t.all.items[i].word, t.all.items[i].length});
    fold[fold_n++] = (Folded){room.other.length ? aza_put_str(&letters, aza_all(&room.other)).at : "", (uint32_t)room.other.length, (uint32_t)i};
  }
  qsort(fold, fold_n, sizeof *fold, by_letters);
  uint32_t *folded = AZA_ARRAY(uint32_t, t.all.count + 1), song_slots = slots_for(songs.count), *of_song = AZA_ARRAY(uint32_t, song_slots);
  for (uint32_t i = 0; i < fold_n; i++) folded[i] = fold[i].rank;
  for (size_t i = fold_n; i < t.all.count; i++) folded[i] = NOWHERE;
  for (size_t i = 0; i < songs.count; i++) {
    char name[256];
    const uint8_t *at = (const uint8_t *)heads.at + rest_at[i], *stop = (const uint8_t *)heads.at + heads.length;
    uint32_t k = (uint32_t)(aza_hash(take_name(&at, stop, name)) * 0x9E3779B97F4A7C15 >> 32) & (song_slots - 1);
    while (of_song[k]) k = (k + 1) & (song_slots - 1);
    of_song[k] = (uint32_t)i + 1;
  }
  Head h = {.ends = new.head.ends, .words = new.head.words, .songs = (uint32_t)songs.count, .found = found, .texts = texts, .word_slots = new.head.word_slots, .song_slots = song_slots, .rest = fold_n, .raw = raw};
  memcpy(h.magic, MAGIC, 8);
  AzaBuf beside = {0};
  aza_add_format(&beside, "%s.made", v->path);
  Sink file = {.file = open(beside.at, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600), .good = true};
  file.good = file.file >= 0 && new.more_words.count == 0;
  section(&file, &h, sizeof h);
  h.word_at = section(&file, word_at, 4ull * h.words);
  h.weight = section(&file, weight, h.words);
  h.folded = section(&file, folded, 4ull * h.words);
  h.blob = section(&file, blob.at, blob.length);
  h.slot_of_word = section(&file, slots, 4ull * h.word_slots);
  h.rest_at = section(&file, rest_at, 4 * songs.count);
  h.text_at = section(&file, text_at, 4 * songs.count);
  h.slot_of_song = section(&file, of_song, 4ull * song_slots);
  h.heads = section(&file, heads.at, heads.length);
  h.text = section(&file, text.at, text.length);
  h.text_size = text.length;
  h.size = file.length;
  h.check = check_of(&h);
  flush(&file);
  bool made = file.good && text.length < NOWHERE && heads.length < NOWHERE && pwrite(file.file, &h, sizeof h, 0) == sizeof h && fcntl(file.file, F_FULLFSYNC) == 0;
  if (file.file >= 0) close(file.file);
  made = made && rename(beside.at, v->path) == 0;
  if (!made) unlink(beside.at);
  aza_free(&beside);
  aza_free(&file.held);
  aza_free(&blob);
  aza_free(&text);
  aza_free(&heads);
  aza_free(&room.low);
  aza_free(&room.other);
  aza_free(&new.more_blob);
  free(new.more_words.items);
  free(new.more_word_slots);
  aza_arena_free(&letters);
  aza_arena_free(&t.arena);
  free(t.all.items);
  free(t.slots);
  free(songs.items);
  free(rest_at);
  free(text_at);
  free(word_at);
  free(slots);
  free(fold);
  free(folded);
  free(weight);
  free(of_song);
  return made;
}

static void *copied(const void *at, size_t bytes) {
  void *out = malloc(bytes ? bytes : 1);
  if (!out) abort();
  if (bytes) memcpy(out, at, bytes);
  return out;
}
static AzaBuf copied_buf(const AzaBuf *buf) {
  AzaBuf out = {0};
  aza_add(&out, aza_all(buf));
  return out;
}
// As it is now, to make a file of while songs go on being put into the other. The file it was opened from is shared.
static Verses *copy_of(const Verses *v) {
  Verses *c = AZA_NEW(Verses);
  *c = *v;
  c->gone = copied(v->gone, v->gone ? v->head.songs / 8 + 1 : 0);
  c->more_blob = copied_buf(&v->more_blob);
  c->more_heads = copied_buf(&v->more_heads);
  c->more_text = copied_buf(&v->more_text);
  c->more_words.items = copied(v->more_words.items, v->more_words.count * sizeof *v->more_words.items);
  c->more_rest_at.items = copied(v->more_rest_at.items, v->more_rest_at.count * sizeof *v->more_rest_at.items);
  c->more_text_at.items = copied(v->more_text_at.items, v->more_text_at.count * sizeof *v->more_text_at.items);
  c->more_word_slots = copied(v->more_word_slots, v->more_word_room * sizeof *v->more_word_slots);
  c->more_song_slots = copied(v->more_song_slots, v->more_song_room * sizeof *v->more_song_slots);
  return c;
}
// The new file, and what came while it was made. What came before is only forgotten once it is in the file: if the app is gone between the two, it is
// taken in twice, which changes nothing.
static void take_place(Verses *v) {
  Verses new = {.path = v->path, .tail_path = v->tail_path, .tail = v->tail, .packing = v->packing, .busy = v->busy, .least = TAIL_LEAST, .tail_size = v->tail_size};
  open_packed(&new);
  if (!new.map) {                               // it was there a moment ago; what is held is as good, and the next time the app opens it reads it
    v->unread = true;
    aza_free(&v->since);
    return;
  }
  AzaBuf since = v->since;
  let_go(v);
  static_assert(offsetof(Verses, lock) == 0);
  memcpy((char *)v + sizeof v->lock, (char *)&new + sizeof v->lock, sizeof *v - sizeof v->lock);   // the lock stays: others are waiting at it
  read_tail(v, aza_all(&since));
  AzaBuf beside = {0};
  aza_add_format(&beside, "%s.made", v->tail_path);
  int tail = open(beside.at, O_WRONLY | O_CREAT | O_TRUNC | O_APPEND | O_CLOEXEC, 0600);
  if (tail >= 0 && write(tail, since.at, since.length) == (ssize_t)since.length && fsync(tail) == 0 && rename(beside.at, v->tail_path) == 0) {
    if (v->tail >= 0) close(v->tail);
    v->tail = tail;
    v->tail_size = (off_t)since.length;
  } else if (tail >= 0) {
    close(tail);
    unlink(beside.at);
  }
  aza_free(&beside);
  aza_free(&since);
}
// Once, by whoever set `busy`.
static void pack(void *context) {
  Verses *v = context;
  pthread_rwlock_rdlock(&v->lock);
  Verses *now = copy_of(v);
  uint32_t count = (uint32_t)v->more_rest_at.count;
  pthread_rwlock_unlock(&v->lock);
  bool made = build(now);
  free(now->gone);
  let_more_go(now);
  free(now);
  pthread_rwlock_wrlock(&v->lock);
  if (made) take_place(v);
  else {
    aza_log("the words of songs couldn't be packed");
    v->least = count * 2 > TAIL_LEAST ? count * 2 : TAIL_LEAST;   // not again for every song: the disk may be full
    aza_free(&v->since);
  }
  v->busy = false;
  pthread_rwlock_unlock(&v->lock);
}
// With the lock held to write. What comes from here on is noted beside the copy that is about to be made: it's in both, and twice changes nothing.
static bool begins(Verses *v) {
  if (v->busy || v->unread) return false;
  aza_clear(&v->since);
  return v->busy = true;
}
static bool is_time(const Verses *v) { return v->more_rest_at.count >= v->least && v->more_rest_at.count * 4 >= v->head.songs; }
static void pack_soon(Verses *v) {
  if (is_time(v) && begins(v)) dispatch_group_async_f(v->packing, dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), v, pack);
}

// ---- from outside

Verses *verses_open(const char *path) {
  Verses *v = AZA_NEW(Verses);
  pthread_rwlock_init(&v->lock, NULL);
  v->path = aza_text(aza_str(path));
  AzaBuf tail = {0};
  aza_add_format(&tail, "%s.new", path);
  v->tail_path = aza_text(aza_all(&tail));
  v->packing = dispatch_group_create();
  v->least = TAIL_LEAST;
  open_packed(v);
  aza_clear(&tail);
  bool none = access(v->tail_path, F_OK) != 0 && errno == ENOENT, read = !none && aza_read_file(&tail, v->tail_path, NULL);
  if (read) v->tail_size = (off_t)read_tail(v, aza_all(&tail));
  aza_free(&tail);
  if (!read && !none) v->unread = true;
  v->tail = open(v->tail_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
  if (v->tail >= 0 && read) ftruncate(v->tail, v->tail_size);
  if (v->tail >= 0 && !read && !none) v->tail_size = lseek(v->tail, 0, SEEK_END);
  pack_soon(v);
  return v;
}
void verses_close(Verses *v) {
  if (!v) return;
  dispatch_group_wait(v->packing, DISPATCH_TIME_FOREVER);
  dispatch_release(v->packing);
  aza_free(&v->since);
  if (v->tail >= 0) close(v->tail);
  let_go(v);
  pthread_rwlock_destroy(&v->lock);
  free(v->path);
  free(v->tail_path);
  free(v);
}
void verses_put(Verses *v, AzaStr song, const StreamLyrics *lyrics, int64_t at) {
  if (!song.length || song.length > 253 || (lyrics && lyrics->line_count > MOST_LINES)) return;
  AzaBuf given = {0};
  add_given(&given, song, lyrics, at);
  pthread_rwlock_wrlock(&v->lock);
  if (v->tail >= 0 && write(v->tail, given.at, given.length) == (ssize_t)given.length) v->tail_size += (off_t)given.length;
  else {
    aza_log("a song's words couldn't be kept");
    if (v->tail >= 0) ftruncate(v->tail, v->tail_size);   // half of them would hide all that come after
  }
  if (v->busy) aza_add(&v->since, aza_all(&given));
  take_in(v, song, lyrics, at);
  pack_soon(v);
  pthread_rwlock_unlock(&v->lock);
  aza_free(&given);
}
void verses_pack(Verses *v) {
  dispatch_group_wait(v->packing, DISPATCH_TIME_FOREVER);
  pthread_rwlock_wrlock(&v->lock);
  bool mine = (v->more_rest_at.count || !v->head.songs) && begins(v);
  pthread_rwlock_unlock(&v->lock);
  if (mine) pack(v);
}
VersesState verses_get(Verses *v, AzaStr song, AzaArena *arena, StreamLyrics *lyrics, int64_t *none_at) {
  Place p;
  VersesState state = VERSES_UNKNOWN;
  pthread_rwlock_rdlock(&v->lock);
  if (find_song(v, song, &p)) {
    char name[256];
    const uint8_t *at = head_of(v, p), *end = heads_end(v, p);
    take_name(&at, end, name);
    About about = take_about(at, end);
    state = about.flags & IS_NONE ? VERSES_NONE : VERSES_FOUND;
    if (state == VERSES_NONE && none_at) *none_at = about.none_at;
    if (state == VERSES_FOUND && lyrics) {
      Bytes its = text_of(v, p);
      read_song(v, &about, end, its.at, its.end, arena, lyrics);
    }
  }
  pthread_rwlock_unlock(&v->lock);
  return state;
}
bool verses_has(Verses *v, AzaStr song) {
  Place p;
  pthread_rwlock_rdlock(&v->lock);
  bool has = find_song(v, song, &p);
  pthread_rwlock_unlock(&v->lock);
  return has;
}
VersesSize verses_size(Verses *v) {
  pthread_rwlock_rdlock(&v->lock);
  uint32_t more = (uint32_t)v->more_rest_at.count;
  VersesSize s = {.songs = v->head.found, .none = v->head.songs - v->head.found, .texts = v->head.texts, .words = word_count(v), .raw = v->head.raw + v->more_raw,
                  .text = v->head.text_size + v->more_text.length, .times = v->head.text - v->head.heads + v->more_heads.length, .all = v->head.size};
  for (uint32_t i = 0; i < more; i++) v->more_text_at.items[i] == NOWHERE ? s.none++ : s.songs++;
  struct stat is;
  if (v->tail >= 0 && fstat(v->tail, &is) == 0) s.all += (uint64_t)is.st_size;
  pthread_rwlock_unlock(&v->lock);
  return s;
}

// ---- looking for a line

enum { WORDS = 12, RANKS = 48, KEEP = 512 };
typedef struct { uint32_t rank[RANKS]; uint32_t n; double count; float weight; AzaStr plain; } Wanted;
typedef struct { const uint8_t *text; size_t size; bool packed; } Part;
typedef struct { bool packed; uint32_t text_at, line, next; float score; } Hit;   // where its text begins, and the line in it
typedef struct { Hit all[KEEP]; uint32_t n; } Hits;

static double count_of(const Verses *v, uint32_t n) { return n < v->head.words ? exp2(v->weight[n] / 8.0) : v->more_words.items[n - v->head.words].count; }
static void want(const Verses *v, Wanted *w, uint32_t n) {
  double count = count_of(v, n);
  w->count += count;
  if (w->n < RANKS) {
    w->rank[w->n++] = n;
    return;
  }
  uint32_t least = 0;
  for (uint32_t i = 1; i < RANKS; i++)
    if (count_of(v, w->rank[i]) < count_of(v, w->rank[least])) least = i;
  if (count > count_of(v, w->rank[least])) w->rank[least] = n;
}
static AzaStr plain_of(const Verses *v, uint32_t n, AzaBuf *room, char *kind) {
  aza_clear(room);
  add_plain(room, entry(v, n, kind));
  return aza_all(room);
}
static bool one_off(AzaStr a, AzaStr b) {       // a letter more, less, other, or two the wrong way round
  if (a.length > b.length) {
    AzaStr c = a;
    a = b;
    b = c;
  }
  if (b.length - a.length > 1) return false;
  size_t i = 0;
  while (i < a.length && a.at[i] == b.at[i]) i++;
  if (a.length != b.length) return memcmp(a.at + i, b.at + i + 1, a.length - i) == 0;
  if (i == a.length || memcmp(a.at + i + 1, b.at + i + 1, a.length - i - 1) == 0) return true;
  return i + 1 < a.length && a.at[i] == b.at[i + 1] && a.at[i + 1] == b.at[i] && memcmp(a.at + i + 2, b.at + i + 2, a.length - i - 2) == 0;
}
static void find_ranks(const Verses *v, Wanted *w, bool begun) {
  AzaBuf room = {0};
  char kind;
  uint32_t lo = 0, hi = v->head.rest;
  while (lo < hi) {
    uint32_t mid = lo + (hi - lo) / 2;
    if (aza_compare(plain_of(v, v->folded[mid], &room, &kind), w->plain) < 0) lo = mid + 1;
    else hi = mid;
  }
  uint32_t most = 1 << 14;
  for (uint32_t i = lo; i < v->head.rest && most--; i++) {
    AzaStr its = plain_of(v, v->folded[i], &room, &kind);
    if (begun ? !aza_starts(its, w->plain) : !aza_same(its, w->plain)) break;
    want(v, w, v->folded[i]);
  }
  for (uint32_t i = v->head.words; i < word_count(v); i++) {
    AzaStr its = plain_of(v, i, &room, &kind);
    if (kind != 's' && (begun ? aza_starts(its, w->plain) : aza_same(its, w->plain))) want(v, w, i);
  }
  // Nothing: something like it, that begins with the same letter.
  if (!w->n && w->plain.length >= 4) {
    AzaStr first = {w->plain.at, 1};
    lo = 0, hi = v->head.rest;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo) / 2;
      if (aza_compare(plain_of(v, v->folded[mid], &room, &kind), first) < 0) lo = mid + 1;
      else hi = mid;
    }
    for (uint32_t i = lo; i < v->head.rest; i++) {
      AzaStr its = plain_of(v, v->folded[i], &room, &kind);
      if (!aza_starts(its, first)) break;
      if (one_off(its, w->plain)) want(v, w, v->folded[i]);
    }
    for (uint32_t i = v->head.words; i < word_count(v); i++)
      if (one_off(plain_of(v, i, &room, &kind), w->plain) && kind != 's') want(v, w, i);
  }
  aza_free(&room);
}

typedef struct { const Verses *v; const Wanted *want; uint32_t want_n; } Query;
static int which(const Query *q, uint32_t rank, int after) {  // the word looked for that this is, the one expected next if it can be
  for (uint32_t k = 0; k < q->want_n; k++) {
    uint32_t i = ((uint32_t)(after + 1) + k) % q->want_n;
    for (uint32_t r = 0; r < q->want[i].n; r++)
      if (q->want[i].rank[r] == rank) return (int)i;
  }
  return -1;
}
// How well a line and the one after it fit: what share of the words, by how rare they are, comes in order, a little less for what stands between them.
typedef struct { const Query *q; float has[WORDS]; int last, at, count; float got, lost; bool any[WORDS]; float line_got[2]; const uint8_t *second; } Fit;
static void fit_words(Fit *f, const uint8_t *at, const uint8_t *end) {
  uint32_t ends = f->q->v->head.ends;
  int line = 0;
  while (at < end && line < 2) {
    uint32_t n = take_code(&at, end, ends);
    if (n == END) {
      if (!line++) f->second = at;
      continue;
    }
    if (n == AGAIN || n == RUN) {
      take_code(&at, end, ends);
      if (n == RUN) take_code(&at, end, ends);
      if (line) line++;
      continue;
    }
    if (n < OWN) continue;
    char kind;
    if (n - OWN < f->q->v->head.words && (entry(f->q->v, n - OWN, &kind), kind == 's')) continue;
    f->at++;
    int i = which(f->q, n - OWN, f->last);
    if (i < 0) continue;
    if (f->any[i]) continue;
    f->any[i] = true;
    float w = f->q->want[i].weight;
    bool next = i == f->last + 1;
    if (f->last >= 0) f->lost += next && f->count ? .02f * (float)(f->at - f->count - 1 < 6 ? f->at - f->count - 1 : 6) * w : .35f * w;
    f->got += w;
    f->line_got[line] += w;
    f->last = i;
    f->count = f->at;
  }
}
static void keep_hit(Hits *h, Hit hit) {
  for (uint32_t i = 0; i < h->n; i++)
    if (h->all[i].packed == hit.packed && h->all[i].text_at == hit.text_at) {
      if (hit.score > h->all[i].score) h->all[i] = hit;
      return;
    }
  if (h->n < KEEP) {
    h->all[h->n++] = hit;
    return;
  }
  uint32_t least = 0;
  for (uint32_t i = 1; i < KEEP; i++)
    if (h->all[i].score < h->all[least].score) least = i;
  if (hit.score > h->all[least].score) h->all[least] = hit;
}

static uint32_t text_start(const Verses *v, bool packed, uint32_t pos) {
  uint32_t lo = 0, hi = packed ? v->head.found : (uint32_t)v->more_text_at.count;
  if (!hi) return 0;
  if (packed) {
    while (hi - lo > 1) {
      uint32_t mid = lo + (hi - lo) / 2;
      if (v->text_at[mid] <= pos) lo = mid;
      else hi = mid;
    }
    return v->text_at[lo];
  }
  uint32_t best = 0;
  for (uint32_t i = 0; i < hi; i++)
    if (v->more_text_at.items[i] != NOWHERE && v->more_text_at.items[i] <= pos) best = v->more_text_at.items[i];
  return best;
}
static void look_at(const Query *q, const Part *part, uint32_t pos, float total, Hits *hits) {
  const uint8_t *t = part->text;
  uint32_t ends = q->v->head.ends, a = pos, most = 512;
  while (a > 0 && most-- && !(t[a - 1] == END && (a < 2 || t[a - 2] < ends))) a--;
  Fit f = {.q = q, .last = -1};
  // The line, and the one before it with it: what is looked for may go over both.
  fit_words(&f, t + a, t + part->size);
  float score = (f.got - f.lost) / total;
  uint32_t line = f.second && f.line_got[1] > f.line_got[0] ? (uint32_t)(f.second - t) : a, words = 0;
  for (uint32_t i = 0; i < q->want_n; i++) words += f.any[i];
  if (a > 1) {
    uint32_t b = a - 1;
    most = 512;
    while (b > 0 && most-- && !(t[b - 1] == END && (b < 2 || t[b - 2] < ends))) b--;
    Fit g = {.q = q, .last = -1};
    fit_words(&g, t + b, t + part->size);
    float other = (g.got - g.lost) / total;
    if (other > score + .01f) {
      score = other;
      line = g.second && g.line_got[1] > g.line_got[0] ? (uint32_t)(g.second - t) : b;
      words = 0;
      for (uint32_t i = 0; i < q->want_n; i++) words += g.any[i];
    }
  }
  if (score < .5f || words < (q->want_n > 1 ? 2 : 1)) return;
  uint32_t text = text_start(q->v, part->packed, pos);
  if (line < text) line = text;
  keep_hit(hits, (Hit){part->packed, text, line, 0, score});
}

// Every place these bytes begin a code, or codes. Sixteen at a time, by their first and last.
typedef struct { uint8_t at[16]; size_t n; } Pattern;
static void scan(const Query *q, const Part *part, size_t from, size_t to, const Pattern *p, float total, uint32_t *left, Hits *hits) {
  const uint8_t *t = part->text;
  uint32_t ends = q->v->head.ends;
  size_t last = p->n - 1, stop = part->size >= p->n ? part->size - p->n + 1 : 0;
  if (to > stop) to = stop;
  uint8x16_t a = vdupq_n_u8(p->at[0]), z = vdupq_n_u8(p->at[last]);
  size_t i = from;
  while (i < to && *left) {
    uint64_t mask;
    if (i + 16 + last <= part->size) {
      uint8x16_t both = vandq_u8(vceqq_u8(vld1q_u8(t + i), a), vceqq_u8(vld1q_u8(t + i + last), z));
      mask = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(both), 4)), 0);
    } else {
      mask = 0;
      for (size_t k = 0; k < 16 && i + k < stop; k++)
        if (t[i + k] == p->at[0] && t[i + k + last] == p->at[last]) mask |= 0xfull << (k * 4);
    }
    for (; mask; mask &= ~(0xfull << (__builtin_ctzll(mask) & ~3))) {
      size_t at = i + (size_t)(__builtin_ctzll(mask) >> 2);
      if (at >= to || memcmp(t + at, p->at, p->n) != 0 || (at && t[at - 1] >= ends)) continue;
      look_at(q, part, (uint32_t)at, total, hits);
      if (!--*left) return;
    }
    i += 16;
  }
}

static int best_hit(const void *a, const void *b) {
  const Hit *x = a, *y = b;
  return x->score != y->score ? (x->score < y->score) - (x->score > y->score) : (x->text_at > y->text_at) - (x->text_at < y->text_at);
}
typedef struct { const Query *q; Verse *verse; int last; } Marking;
static void mark(void *context, uint32_t word, size_t from, size_t to) {
  Marking *m = context;
  int i = which(m->q, word, m->last);
  if (i < 0 || m->verse->mark_count == 8 || to > 255) return;
  Verse *v = m->verse;
  m->last = i;
  if (v->mark_count && v->marks[v->mark_count - 1][1] + 1u >= from) v->marks[v->mark_count - 1][1] = (uint8_t)to;
  else memcpy(v->marks[v->mark_count++], (uint8_t[]){(uint8_t)from, (uint8_t)to}, 2);
}

size_t verses_find(Verses *v, AzaArena *arena, const char *query, Verse *found, size_t most) {
  Wanted want_[WORDS] = {0};
  uint32_t n = 0;
  AzaStr rest = aza_str(query), piece;
  bool open = rest.length && rest.at[rest.length - 1] != ' ';
  AzaBuf room = {0};
  for (Piece kind; n < WORDS && (kind = take_piece(&rest, &piece)) != NOTHING;) {
    if (kind == BETWEEN) continue;
    aza_clear(&room);
    add_plain(&room, piece);
    if (room.length) want_[n++].plain = aza_put_str(arena, aza_all(&room));
  }
  aza_free(&room);
  if (!n || (n == 1 && want_[0].plain.length < 4)) return 0;
  pthread_rwlock_rdlock(&v->lock);
  for (uint32_t i = 0; i < n; i++) {
    find_ranks(v, want_ + i, open && i == n - 1);
  }
  float total = 0;
  double texts = v->head.texts + (double)v->more_text_at.count + 1;
  for (uint32_t i = 0; i < n; i++) {
    want_[i].weight = (float)(.35 + log2(1 + texts * 64 / (want_[i].count + 1)));
    if (!want_[i].n) want_[i].weight = 4;       // a word no song has: it counts against all of them alike
    total += want_[i].weight;
  }
  Query q = {v, want_, n};
  // By the two rarest of its words; where even those are everywhere, by two that stand side by side.
  Pattern patterns[96];
  uint32_t pattern_n = 0, ends = v->head.ends;
  int one = -1, two = -1;
  for (uint32_t i = 0; i < n; i++) {
    if (!want_[i].n) continue;
    if (one < 0 || want_[i].count < want_[one].count) two = one, one = (int)i;
    else if (two < 0 || want_[i].count < want_[two].count) two = (int)i;
  }
  if (one >= 0 && want_[one].count > 4096 && n > 1) {
    for (uint32_t i = 0; i + 1 < n; i++)
      for (uint32_t a = 0; a < want_[i].n && a < 4; a++)
        for (uint32_t b = 0; b < want_[i + 1].n && b < 4 && pattern_n < 96; b++) {
          Pattern *p = patterns + pattern_n++;
          p->n = put_code(p->at, ends, OWN + want_[i].rank[a]);
          p->n += put_code(p->at + p->n, ends, OWN + want_[i + 1].rank[b]);
        }
  } else {
    int each[2] = {one, n > 2 ? two : -1};
    for (int e = 0; e < 2; e++)
      for (uint32_t r = 0; each[e] >= 0 && r < want_[each[e]].n && pattern_n < 96; r++) {
        Pattern *p = patterns + pattern_n++;
        p->n = put_code(p->at, ends, OWN + want_[each[e]].rank[r]);
      }
  }
  Part parts[2] = {{v->text, v->head.text_size, true}, {(const uint8_t *)v->more_text.at, v->more_text.length, false}};
  enum { PIECE = 1 << 20 };
  size_t pieces = 1 + parts[0].size / PIECE;
  Hits *hits = AZA_ARRAY(Hits, pieces + 1);
  const Query *asked = &q;
  const Pattern *all_patterns = patterns;
  const Part *both = parts;
  dispatch_apply(pieces + 1, DISPATCH_APPLY_AUTO, ^(size_t k) {
    uint32_t left = 1 << 12;                    // of the commonest words the first so many are as good as any
    const Part *part = k == pieces ? both + 1 : both;
    size_t from = k == pieces ? 0 : k * PIECE, to = k == pieces ? part->size : from + PIECE;
    for (uint32_t p = 0; p < pattern_n && part->size; p++) scan(asked, part, from, to < part->size ? to : part->size, all_patterns + p, total, &left, hits + k);
  });
  for (size_t k = 1; k <= pieces; k++)
    for (uint32_t i = 0; i < hits[k].n; i++) keep_hit(hits, hits[k].all[i]);
  qsort(hits->all, hits->n, sizeof *hits->all, best_hit);
  size_t count = 0;
  AzaBuf line = {0};
  for (uint32_t i = 0; i < hits->n && count < most; i++) {
    const Hit *h = hits->all + i;
    AZA_LIST(const char *) songs = {0};
    int64_t start = -1;
    uint32_t to = h->packed ? v->head.found : (uint32_t)v->more_text_at.count, lo = 0;
    if (h->packed)
      for (uint32_t hi = to; lo < hi;) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (v->text_at[mid] < h->text_at) lo = mid + 1;
        else hi = mid;
      }
    const Part *its = parts + (h->packed ? 0 : 1);
    const uint8_t *begins_at = its->text + h->line, *ends_at = its->text + its->size;
    for (int skip = 0; skip < 64 && begins_at < ends_at; skip++) {   // what was sung before stands between, as numbers
      const uint8_t *was = begins_at;
      uint32_t code = take_code(&begins_at, ends_at, ends);
      if (code != AGAIN && code != RUN) {
        begins_at = was;
        break;
      }
      take_code(&begins_at, ends_at, ends);
      if (code == RUN) take_code(&begins_at, ends_at, ends);
    }
    bool capitals = false;
    for (uint32_t s = lo; s < to; s++) {
      uint32_t at = h->packed ? v->text_at[s] : v->more_text_at.items[s];
      if (at != h->text_at) {
        if (h->packed) break;
        continue;
      }
      Place p = {h->packed, s}, is;
      char name[256];
      const uint8_t *head = head_of(v, p);
      AzaStr song = take_name(&head, heads_end(v, p), name);
      if (!find_song(v, song, &is) || is.packed != p.packed || is.n != p.n) continue;   // another took its place
      About about = take_about(head, heads_end(v, p));
      capitals = about.flags & HAS_CAPITALS;
      if (!songs.count && about.flags & HAS_TIMES) {  // which line it is, by counting those before it
        const uint8_t *c = its->text + h->text_at, *stop = begins_at;
        uint32_t row = 0;
        while (c < stop) {
          uint32_t code = take_code(&c, stop, ends);
          if (code == AGAIN) take_code(&c, stop, ends), row++;
          else if (code == RUN) take_code(&c, stop, ends), row += take_code(&c, stop, ends);
          else row += code == END;
        }
        In in = {.at = about.times, .end = heads_end(v, p)};
        int k = (int)get_bits(&in, 5);
        int64_t last = 0;
        for (uint32_t r = 0; r <= row && r < about.lines; r++) {
          uint32_t d = get_rice(&in, k);
          if (d) last += unzigzag(d - 1) * (about.flags & FINE ? 1 : 10);
          if (r == row && d) start = last;
        }
      }
      AZA_PUSH(&songs, aza_put_text(arena, song));
    }
    if (!songs.count) {
      free(songs.items);
      continue;
    }
    Verse *verse = found + count++;
    *verse = (Verse){.song_count = (uint32_t)songs.count, .start_ms = start, .score = h->score};
    const char **kept = AZA_PUTS(arena, const char *, songs.count);
    memcpy(kept, songs.items, songs.count * sizeof *kept);
    verse->songs = kept;
    free(songs.items);
    aza_clear(&line);
    Marking m = {&q, verse, -1};
    const uint8_t *at = begins_at, *end = ends_at;
    read_words(v, &at, end, capitals, &line, mark, &m);
    verse->line = aza_put_text(arena, line.length ? aza_all(&line) : AZA_STR(""));
  }
  aza_free(&line);
  free(hits);
  pthread_rwlock_unlock(&v->lock);
  return count;
}
