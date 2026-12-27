// Vorbis I, as its specification has it. The cosine transform is the system's.
#include <Accelerate/Accelerate.h>
#include <math.h>
#include <stdlib.h>

#include "inside.h"
#include "vorbis.inc"

enum { MOST_CHANNELS = 32, MOST_ENTRIES = 1 << 17, MOST_FLOATS = 1 << 22, ROOT = 10, POINTS = 65 };

// The first bit is the lowest of the first byte. Past the end there are zeros, and `over` says so.
typedef struct {
  const uint8_t *at;
  const uint8_t *end;
  uint64_t held;
  uint32_t count;
  bool over;
} Low;

static Low low_of(AzaStr bytes) {
  return (Low){.at = (const uint8_t *)bytes.at, .end = (const uint8_t *)bytes.at + bytes.length};
}

static inline void fill(Low *bits) {
  if (__builtin_expect(bits->end - bits->at >= 8, 1)) {
    bits->held |= aza_le64(bits->at) << bits->count;
    uint32_t bytes = (63 - bits->count) >> 3;
    bits->at += bytes;
    bits->count += bytes * 8;
    return;
  }
  while (bits->count <= 56 && bits->at < bits->end) {
    bits->held |= (uint64_t)*bits->at++ << bits->count;
    bits->count += 8;
  }
}

static inline void drop(Low *bits, uint32_t n) {
  if (__builtin_expect(n > bits->count, 0)) {
    bits->over = true;
    bits->held = 0;
    bits->count = 0;
    return;
  }
  bits->held >>= n;
  bits->count -= n;
}

// 32 at most.
static inline uint32_t take(Low *bits, uint32_t n) {
  if (bits->count < n) fill(bits);
  uint32_t value = (uint32_t)(bits->held & ((1ull << n) - 1));
  drop(bits, n);
  return value;
}

// How many bits a number has.
static uint32_t size_of(uint32_t n) {
  return n ? 32 - (uint32_t)__builtin_clz(n) : 0;
}

// ---- the header -----------------------------------------------------------------------------------

typedef struct {
  uint32_t value;
  uint8_t length;
  uint8_t more;  // bits of the second table, which is at `value`
} Code;

// Longer than any packet has bits left for: what no code begins with ends the packet.
#define NO_CODE ((Code){.length = 255})

typedef struct {
  uint32_t dimensions;
  uint32_t entries;
  Code *codes;
  float *vectors;  // `dimensions` for each entry, or NULL
} Book;

typedef struct {
  uint8_t dimensions;
  uint8_t bits;
  uint8_t main;
  int16_t books[8];  // below 0: none
} Class;

typedef struct {
  uint32_t kind;
  // Of kind 1: a line through points.
  uint32_t parts;
  uint8_t part[32];
  Class classes[16];
  uint32_t times;
  uint32_t range;
  uint32_t count;
  uint32_t x[POINTS];
  uint8_t sorted[POINTS];
  uint8_t below[POINTS];
  uint8_t above[POINTS];
  // Of kind 0: a filter's response.
  uint32_t order;
  uint32_t map_size;
  uint32_t amplitude_bits;
  uint32_t amplitude_offset;
  uint32_t book_count;
  uint8_t books[16];
  int32_t *maps[2];
} Floor;

typedef struct {
  uint32_t kind;
  uint32_t begin;
  uint32_t end;
  uint32_t part;
  uint32_t classes;
  uint32_t book;
  uint32_t passes;
  int16_t books[64][8];  // below 0: none
} Residue;

typedef struct {
  uint32_t couplings;
  uint8_t magnitude[256];
  uint8_t angle[256];
  uint32_t submaps;
  uint8_t mux[MOST_CHANNELS];
  uint8_t floors[16];
  uint8_t residues[16];
} Mapping;

typedef struct {
  bool wide;
  uint8_t mapping;
} Mode;

typedef struct {
  Codec codec;
  VorbisInfo info;
  Book *books;
  Floor *floors;
  Residue *residues;
  Mapping *mappings;
  Mode modes[64];
  uint32_t book_count;
  uint32_t floor_count;
  uint32_t residue_count;
  uint32_t mapping_count;
  uint32_t mode_count;
  size_t floats;

  vDSP_DFT_Setup transforms[2];
  float *windows[2];
  float *curves[MOST_CHANNELS];
  float *residue[MOST_CHANNELS];
  float *overlap[MOST_CHANNELS];
  bool unused[MOST_CHANNELS];
  float *turned;    // what comes out of the transform
  float *plane;     // a channel's frames
  float *together;  // the channels of a residue of kind 2, one value of each in turn
  uint8_t *parts;   // the class of each part of a residue
  size_t part_room;
  float *out;
  int before;  // whether the block before was a long one; below 0: there was none
} Vorbis;

static uint32_t half_of(const Vorbis *vorbis, bool wide) {
  return (wide ? vorbis->info.longer : vorbis->info.shorter) / 2;
}

bool vorbis_identity(AzaStr packet, VorbisInfo *info) {
  if (packet.length != 30 || memcmp(packet.at, "\1vorbis", 7) != 0) return false;
  const uint8_t *b = (const uint8_t *)packet.at;
  uint32_t shorter = b[28] & 15;
  uint32_t longer = b[28] >> 4;
  *info = (VorbisInfo){.rate = aza_le32(b + 12), .channels = b[11], .shorter = 1u << shorter, .longer = 1u << longer};
  return aza_le32(b + 7) == 0 && info->rate && info->channels && shorter >= 6 && longer <= 13 && shorter <= longer && b[29] == 1;
}

uint32_t vorbis_block(const VorbisInfo *info, AzaStr packet) {
  if (packet.length == 0 || packet.at[0] & 1 || info->modes == 0) return 0;
  uint32_t mode = (uint32_t)((uint8_t)packet.at[0] >> 1) & ((1u << size_of(info->modes - 1)) - 1);
  if (mode >= info->modes) return 0;
  return info->long_modes >> mode & 1 ? info->longer : info->shorter;
}

// Gives every entry its code: always the first one free that's as long as it is to be. False when they don't
// fit, or leave some out.
static bool give_codes(const uint8_t *lengths, uint32_t count, uint32_t *words) {
  uint32_t next[33] = {0};
  for (uint32_t e = 0; e < count; e++) {
    uint32_t length = lengths[e];
    if (length == 0) continue;
    uint32_t word = next[length];
    if (length < 32 && word >> length) return false;
    words[e] = word;
    for (uint32_t i = length; i > 0; i--) {
      if (next[i] & 1) {
        if (i == 1) next[1]++;
        else next[i] = next[i - 1] << 1;
        break;
      }
      next[i]++;
    }
    uint32_t branch = next[length];
    for (uint32_t i = 1; length + i <= 32; i++) {
      if (next[length + i] != word << i) break;
      next[length + i] = branch << i;
    }
  }
  for (uint32_t i = 1; i <= 32; i++) {
    if (next[i] & UINT32_MAX >> (32 - i)) return false;
  }
  return true;
}

static uint32_t turned_over(uint32_t word, uint32_t length) {
  return __builtin_bitreverse32(word) >> (32 - length);
}

static bool make_codes(Book *book, const uint8_t *lengths, const uint32_t *words) {
  uint8_t more[1 << ROOT] = {0};
  for (uint32_t e = 0; e < book->entries; e++) {
    if (lengths[e] <= ROOT) continue;
    uint32_t at = turned_over(words[e], lengths[e]) & ((1 << ROOT) - 1);
    if (lengths[e] - ROOT > more[at]) more[at] = (uint8_t)(lengths[e] - ROOT);
  }
  size_t size = 1 << ROOT;
  for (int i = 0; i < 1 << ROOT; i++) size += more[i] ? (size_t)1 << more[i] : 0;
  // Codes of up to 32 bits make a table of any size: no encoder's are so far from each other.
  if (size > MOST_FLOATS) return false;
  book->codes = AZA_ARRAY(Code, size);
  for (size_t i = 0; i < size; i++) book->codes[i] = NO_CODE;
  uint32_t next = 1 << ROOT;
  for (int i = 0; i < 1 << ROOT; i++) {
    if (!more[i]) continue;
    book->codes[i] = (Code){.value = next, .more = more[i]};
    next += 1u << more[i];
  }
  for (uint32_t e = 0; e < book->entries; e++) {
    uint32_t length = lengths[e];
    if (length == 0) continue;
    uint32_t word = turned_over(words[e], length);
    Code *to = book->codes;
    uint32_t room = ROOT;
    if (length > ROOT) {
      const Code *at = &book->codes[word & ((1 << ROOT) - 1)];
      to += at->value;
      room = at->more;
      word >>= ROOT;
      length -= ROOT;
    }
    for (uint32_t k = word; k < 1u << room; k += 1u << length) to[k] = (Code){.value = e, .length = (uint8_t)length};
  }
  return true;
}

static float unpack_float(uint32_t n) {
  float value = ldexpf((float)(n & 0x1fffff), (int)(n >> 21 & 0x3ff) - 788);
  return n >> 31 ? -value : value;
}

// The most values with which all their combinations are still among the entries.
static uint32_t values_of(uint32_t entries, uint32_t dimensions) {
  uint32_t values = 0;
  for (;;) {
    uint64_t all = 1;
    for (uint32_t i = 0; i < dimensions && all <= entries; i++) all *= values + 1;
    if (all > entries) return values;
    values++;
  }
}

static bool read_vectors(Vorbis *vorbis, Low *bits, Book *book, uint32_t kind) {
  float least = unpack_float(take(bits, 32));
  float step = unpack_float(take(bits, 32));
  uint32_t size = take(bits, 4) + 1;
  bool summed = take(bits, 1);
  uint32_t values = kind == 1 ? values_of(book->entries, book->dimensions) : book->entries * book->dimensions;
  vorbis->floats += (size_t)book->entries * book->dimensions;
  if (vorbis->floats > MOST_FLOATS || (uint64_t)values * size > (uint64_t)(bits->end - bits->at) * 8 + bits->count) return false;
  uint16_t *factors = AZA_ARRAY(uint16_t, values + 1);
  for (uint32_t i = 0; i < values; i++) factors[i] = (uint16_t)take(bits, size);
  book->vectors = AZA_ARRAY(float, (size_t)book->entries * book->dimensions + 1);
  float *to = book->vectors;
  for (uint32_t e = 0; e < book->entries; e++) {
    float last = 0;
    uint32_t rest = e;
    for (uint32_t d = 0; d < book->dimensions; d++) {
      uint32_t from = kind == 1 ? rest % values : e * book->dimensions + d;
      if (kind == 1) rest /= values;
      *to = (float)factors[from] * step + least + last;
      if (summed) last = *to;
      to++;
    }
  }
  free(factors);
  return !bits->over;
}

static bool read_lengths(Low *bits, Book *book, uint8_t *lengths) {
  if (take(bits, 1)) {
    uint32_t length = take(bits, 5) + 1;
    for (uint32_t e = 0; e < book->entries; length++) {
      uint32_t count = take(bits, size_of(book->entries - e));
      if (bits->over || length > 32 || count > book->entries - e) return false;
      memset(lengths + e, (int)length, count);
      e += count;
    }
    return true;
  }
  bool sparse = take(bits, 1);
  for (uint32_t e = 0; e < book->entries && !bits->over; e++) {
    if (!sparse || take(bits, 1)) lengths[e] = (uint8_t)(take(bits, 5) + 1);
  }
  return !bits->over;
}

static bool read_book(Vorbis *vorbis, Low *bits, Book *book) {
  if (take(bits, 24) != 0x564342) return false;
  book->dimensions = take(bits, 16);
  book->entries = take(bits, 24);
  if (book->dimensions == 0 || book->dimensions > 32 || book->entries == 0 || book->entries > MOST_ENTRIES) return false;
  uint8_t *lengths = AZA_ARRAY(uint8_t, book->entries);
  uint32_t *words = AZA_ARRAY(uint32_t, book->entries);
  bool good = read_lengths(bits, book, lengths);
  uint32_t used = 0;
  uint32_t only = 0;
  for (uint32_t e = 0; good && e < book->entries; e++) {
    if (!lengths[e]) continue;
    used++;
    only = e;
  }
  if (good && used == 1 && lengths[only] == 1) {
    // One entry alone: either bit is its code.
    book->codes = AZA_ARRAY(Code, 1 << ROOT);
    for (int i = 0; i < 1 << ROOT; i++) book->codes[i] = (Code){.value = only, .length = 1};
  } else {
    good = good && give_codes(lengths, book->entries, words) && make_codes(book, lengths, words);
  }
  uint32_t kind = good ? take(bits, 4) : 0;
  if (kind == 1 || kind == 2) good = read_vectors(vorbis, bits, book, kind);
  else if (kind) good = false;
  free(lengths);
  free(words);
  return good && !bits->over;
}

static double bark(double x) {
  return 13.1 * atan(0.00074 * x) + 2.24 * atan(0.0000000185 * x * x) + 0.0001 * x;
}

static int32_t *make_map(uint32_t half, uint32_t rate, uint32_t size) {
  int32_t *map = AZA_ARRAY(int32_t, half);
  double by = size / bark(0.5 * rate);
  for (uint32_t i = 0; i < half; i++) {
    double at = floor(bark((double)rate / (2.0 * half) * i) * by);
    // A rate of 0 has no place for anything.
    map[i] = !(at >= 0) ? 0 : at < size ? (int32_t)at : (int32_t)size - 1;
  }
  return map;
}

static bool read_floor_0(Vorbis *vorbis, Low *bits, Floor *floor) {
  floor->order = take(bits, 8);
  uint32_t rate = take(bits, 16);
  floor->map_size = take(bits, 16);
  floor->amplitude_bits = take(bits, 6);
  floor->amplitude_offset = take(bits, 8);
  floor->book_count = take(bits, 4) + 1;
  for (uint32_t i = 0; i < floor->book_count; i++) {
    floor->books[i] = (uint8_t)take(bits, 8);
    if (floor->books[i] >= vorbis->book_count) return false;
  }
  if (bits->over || floor->map_size == 0) return false;
  for (int w = 0; w < 2; w++) floor->maps[w] = make_map(half_of(vorbis, w), rate, floor->map_size);
  return true;
}

static bool read_class(Vorbis *vorbis, Low *bits, Class *class) {
  class->dimensions = (uint8_t)(take(bits, 3) + 1);
  class->bits = (uint8_t)take(bits, 2);
  if (class->bits) {
    class->main = (uint8_t)take(bits, 8);
    if (class->main >= vorbis->book_count) return false;
  }
  for (uint32_t i = 0; i < 1u << class->bits; i++) {
    class->books[i] = (int16_t)((int32_t)take(bits, 8) - 1);
    if (class->books[i] >= (int32_t)vorbis->book_count) return false;
  }
  return true;
}

// The points on both sides of each, among those before it.
static void find_sides(Floor *floor) {
  for (uint32_t i = 0; i < floor->count; i++) {
    uint32_t low = 0;
    uint32_t high = UINT32_MAX;
    for (uint32_t k = 0; k < i; k++) {
      uint32_t x = floor->x[k];
      if (x > low && x < floor->x[i]) {
        low = x;
        floor->below[i] = (uint8_t)k;
      }
      if (x < high && x > floor->x[i]) {
        high = x;
        floor->above[i] = (uint8_t)k;
      }
    }
    uint32_t to = i;
    for (; to > 0 && floor->x[floor->sorted[to - 1]] > floor->x[i]; to--) floor->sorted[to] = floor->sorted[to - 1];
    floor->sorted[to] = (uint8_t)i;
  }
}

static bool read_floor_1(Vorbis *vorbis, Low *bits, Floor *floor) {
  static const uint32_t RANGES[4] = {256, 128, 86, 64};
  floor->parts = take(bits, 5);
  uint32_t classes = 0;
  for (uint32_t i = 0; i < floor->parts; i++) {
    floor->part[i] = (uint8_t)take(bits, 4);
    if (floor->part[i] >= classes) classes = floor->part[i] + 1u;
  }
  for (uint32_t i = 0; i < classes; i++) {
    if (!read_class(vorbis, bits, &floor->classes[i])) return false;
  }
  floor->times = take(bits, 2) + 1;
  floor->range = RANGES[floor->times - 1];
  uint32_t size = take(bits, 4);
  floor->x[0] = 0;
  floor->x[1] = 1u << size;
  floor->count = 2;
  for (uint32_t i = 0; i < floor->parts; i++) {
    uint32_t dimensions = floor->classes[floor->part[i]].dimensions;
    if (floor->count + dimensions > POINTS) return false;
    while (dimensions--) {
      uint32_t x = take(bits, size);
      for (uint32_t k = 0; k < floor->count; k++) {
        if (floor->x[k] == x) return false;
      }
      floor->x[floor->count++] = x;
    }
  }
  find_sides(floor);
  return !bits->over;
}

static bool read_residue(Vorbis *vorbis, Low *bits, Residue *residue) {
  residue->kind = take(bits, 16);
  residue->begin = take(bits, 24);
  residue->end = take(bits, 24);
  residue->part = take(bits, 24) + 1;
  residue->classes = take(bits, 6) + 1;
  residue->book = take(bits, 8);
  if (residue->kind > 2 || residue->end < residue->begin || residue->book >= vorbis->book_count) return false;
  uint8_t used[64];
  for (uint32_t c = 0; c < residue->classes; c++) {
    uint32_t low = take(bits, 3);
    uint32_t high = take(bits, 1) ? take(bits, 5) : 0;
    used[c] = (uint8_t)(high << 3 | low);
  }
  for (uint32_t c = 0; c < residue->classes; c++) {
    for (uint32_t p = 0; p < 8; p++) {
      residue->books[c][p] = -1;
      if (!(used[c] >> p & 1)) continue;
      uint32_t book = take(bits, 8);
      if (book >= vorbis->book_count || !vorbis->books[book].vectors) return false;
      residue->books[c][p] = (int16_t)book;
      if (p >= residue->passes) residue->passes = p + 1;
    }
  }
  return !bits->over;
}

static bool read_mapping(Vorbis *vorbis, Low *bits, Mapping *mapping) {
  uint32_t channels = vorbis->info.channels;
  if (take(bits, 16) != 0) return false;
  mapping->submaps = take(bits, 1) ? take(bits, 4) + 1 : 1;
  if (take(bits, 1)) {
    mapping->couplings = take(bits, 8) + 1;
    uint32_t size = size_of(channels - 1);
    for (uint32_t i = 0; i < mapping->couplings; i++) {
      mapping->magnitude[i] = (uint8_t)take(bits, size);
      mapping->angle[i] = (uint8_t)take(bits, size);
      if (mapping->magnitude[i] == mapping->angle[i] || mapping->magnitude[i] >= channels || mapping->angle[i] >= channels) return false;
    }
  }
  if (take(bits, 2) != 0) return false;
  for (uint32_t c = 0; mapping->submaps > 1 && c < channels; c++) {
    mapping->mux[c] = (uint8_t)take(bits, 4);
    if (mapping->mux[c] >= mapping->submaps) return false;
  }
  for (uint32_t i = 0; i < mapping->submaps; i++) {
    take(bits, 8);
    mapping->floors[i] = (uint8_t)take(bits, 8);
    mapping->residues[i] = (uint8_t)take(bits, 8);
    if (mapping->floors[i] >= vorbis->floor_count || mapping->residues[i] >= vorbis->residue_count) return false;
  }
  return !bits->over;
}

static bool read_setup(Vorbis *vorbis, AzaStr packet) {
  if (packet.length < 7 || memcmp(packet.at, "\5vorbis", 7) != 0) return false;
  Low bits = low_of(aza_from(packet, 7));
  vorbis->book_count = take(&bits, 8) + 1;
  vorbis->books = AZA_ARRAY(Book, vorbis->book_count);
  for (uint32_t i = 0; i < vorbis->book_count; i++) {
    if (!read_book(vorbis, &bits, &vorbis->books[i])) return false;
  }
  for (uint32_t i = take(&bits, 6) + 1; i > 0; i--) {
    if (take(&bits, 16) != 0) return false;
  }
  vorbis->floor_count = take(&bits, 6) + 1;
  vorbis->floors = AZA_ARRAY(Floor, vorbis->floor_count);
  for (uint32_t i = 0; i < vorbis->floor_count; i++) {
    Floor *floor = &vorbis->floors[i];
    floor->kind = take(&bits, 16);
    if (floor->kind > 1 || !(floor->kind ? read_floor_1 : read_floor_0)(vorbis, &bits, floor)) return false;
  }
  vorbis->residue_count = take(&bits, 6) + 1;
  vorbis->residues = AZA_ARRAY(Residue, vorbis->residue_count);
  for (uint32_t i = 0; i < vorbis->residue_count; i++) {
    if (!read_residue(vorbis, &bits, &vorbis->residues[i])) return false;
  }
  vorbis->mapping_count = take(&bits, 6) + 1;
  vorbis->mappings = AZA_ARRAY(Mapping, vorbis->mapping_count);
  for (uint32_t i = 0; i < vorbis->mapping_count; i++) {
    if (!read_mapping(vorbis, &bits, &vorbis->mappings[i])) return false;
  }
  vorbis->mode_count = take(&bits, 6) + 1;
  for (uint32_t i = 0; i < vorbis->mode_count; i++) {
    Mode *mode = &vorbis->modes[i];
    mode->wide = take(&bits, 1);
    uint32_t kinds = take(&bits, 32);
    mode->mapping = (uint8_t)take(&bits, 8);
    if (kinds != 0 || mode->mapping >= vorbis->mapping_count) return false;
  }
  return take(&bits, 1) == 1 && !bits.over;
}

static void free_setup(Vorbis *vorbis) {
  for (uint32_t i = 0; vorbis->books && i < vorbis->book_count; i++) {
    free(vorbis->books[i].codes);
    free(vorbis->books[i].vectors);
  }
  for (uint32_t i = 0; vorbis->floors && i < vorbis->floor_count; i++) {
    free(vorbis->floors[i].maps[0]);
    free(vorbis->floors[i].maps[1]);
  }
  free(vorbis->books);
  free(vorbis->floors);
  free(vorbis->residues);
  free(vorbis->mappings);
}

// What the container counts by. The whole header is read for it, since these come last.
bool vorbis_modes(AzaStr setup, VorbisInfo *info) {
  if (info->channels > MOST_CHANNELS) return false;
  Vorbis *vorbis = AZA_NEW(Vorbis);
  vorbis->info = *info;
  bool good = read_setup(vorbis, setup);
  if (good) {
    info->modes = vorbis->mode_count;
    info->long_modes = 0;
    for (uint32_t i = 0; i < info->modes; i++) info->long_modes |= (uint64_t)vorbis->modes[i].wide << i;
  }
  free_setup(vorbis);
  free(vorbis);
  return good;
}

// ---- floors ---------------------------------------------------------------------------------------

static inline uint32_t read_entry(Low *bits, const Book *book) {
  if (bits->count < 32) fill(bits);
  Code code = book->codes[bits->held & ((1 << ROOT) - 1)];
  if (code.more) {
    code = book->codes[code.value + (bits->held >> ROOT & ((1u << code.more) - 1))];
    drop(bits, ROOT);
  }
  drop(bits, code.length);
  return code.value;
}

static inline int32_t between(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x) {
  int32_t dy = y1 - y0;
  int32_t off = (dy < 0 ? -dy : dy) * (x - x0) / (x1 - x0);
  return dy < 0 ? y0 - off : y0 + off;
}

static void draw_line(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t half, float *curve) {
  if (x0 >= half) return;
  int32_t dy = y1 - y0;
  int32_t dx = x1 - x0;
  int32_t base = dy / dx;
  int32_t up = dy < 0 ? base - 1 : base + 1;
  int32_t rest = (dy < 0 ? -dy : dy) - (base < 0 ? -base : base) * dx;
  int32_t end = x1 < half ? x1 : half;
  int32_t error = 0;
  int32_t y = y0;
  curve[x0] = HEIGHTS[y];
  for (int32_t x = x0 + 1; x < end; x++) {
    error += rest;
    if (error >= dx) {
      error -= dx;
      y += up;
    } else {
      y += base;
    }
    curve[x] = HEIGHTS[y];
  }
}

static int32_t clamp(int32_t y) {
  return y < 0 ? 0 : y > 255 ? 255 : y;
}

// False: this channel has nothing in this block.
static bool draw_floor_1(const Vorbis *vorbis, Low *bits, const Floor *floor, uint32_t half, float *curve) {
  if (!take(bits, 1) || bits->over) return false;
  int32_t read[POINTS];
  uint32_t size = size_of(floor->range - 1);
  read[0] = (int32_t)take(bits, size);
  read[1] = (int32_t)take(bits, size);
  uint32_t at = 2;
  for (uint32_t p = 0; p < floor->parts; p++) {
    const Class *class = &floor->classes[floor->part[p]];
    uint32_t which = class->bits ? read_entry(bits, &vorbis->books[class->main]) : 0;
    for (uint32_t d = 0; d < class->dimensions; d++) {
      int32_t book = class->books[which & ((1u << class->bits) - 1)];
      which >>= class->bits;
      read[at++] = book < 0 ? 0 : (int32_t)read_entry(bits, &vorbis->books[book]);
    }
  }
  if (bits->over) return false;
  int32_t y[POINTS] = {read[0], read[1]};
  bool used[POINTS] = {true, true};
  for (uint32_t i = 2; i < floor->count; i++) {
    uint32_t low = floor->below[i];
    uint32_t high = floor->above[i];
    int32_t expected = between((int32_t)floor->x[low], y[low], (int32_t)floor->x[high], y[high], (int32_t)floor->x[i]);
    y[i] = expected;
    int32_t value = read[i];
    if (value == 0) continue;
    int32_t over = (int32_t)floor->range - expected;
    int32_t under = expected;
    int32_t room = 2 * (over < under ? over : under);
    used[low] = true;
    used[high] = true;
    used[i] = true;
    if (value >= room) y[i] = over > under ? value - under + expected : expected - value + over - 1;
    else y[i] = value & 1 ? expected - (value + 1) / 2 : expected + value / 2;
    // A damaged file's could go anywhere.
    if (y[i] < -(1 << 13) || y[i] > 1 << 13) return false;
  }
  int32_t times = (int32_t)floor->times;
  int32_t x0 = 0;
  int32_t y0 = clamp(y[floor->sorted[0]] * times);
  for (uint32_t k = 1; k < floor->count; k++) {
    uint32_t i = floor->sorted[k];
    if (!used[i]) continue;
    int32_t y1 = clamp(y[i] * times);
    draw_line(x0, y0, (int32_t)floor->x[i], y1, (int32_t)half, curve);
    x0 = (int32_t)floor->x[i];
    y0 = y1;
  }
  if (x0 < (int32_t)half) draw_line(x0, y0, (int32_t)half, y0, (int32_t)half, curve);
  return true;
}

static bool draw_floor_0(const Vorbis *vorbis, Low *bits, const Floor *floor, bool wide, float *curve) {
  uint32_t size = floor->amplitude_bits;
  uint64_t amplitude = take(bits, size < 32 ? size : 32);
  if (size > 32) amplitude |= (uint64_t)take(bits, size - 32) << 32;
  if (amplitude == 0 || bits->over) return false;
  uint32_t which = take(bits, size_of(floor->book_count));
  if (bits->over || which >= floor->book_count) return false;
  const Book *book = &vorbis->books[floor->books[which]];
  if (!book->vectors) return false;
  float around[256 + 32];
  float last = 0;
  for (uint32_t i = 0; i < floor->order; i += book->dimensions) {
    const float *vector = book->vectors + (size_t)read_entry(bits, book) * book->dimensions;
    if (bits->over) return false;
    for (uint32_t d = 0; d < book->dimensions; d++) around[i + d] = last + vector[d];
    last = around[i + book->dimensions - 1];
  }
  for (uint32_t i = 0; i < floor->order; i++) around[i] = 2 * cosf(around[i]);
  const int32_t *map = floor->maps[wide];
  uint32_t half = half_of(vorbis, wide);
  float step = (float)M_PI / (float)floor->map_size;
  float full = (float)((1ull << floor->amplitude_bits) - 1);
  float offset = (float)floor->amplitude_offset;
  for (uint32_t i = 0; i < half;) {
    int32_t place = map[i];
    float cosine = cosf(step * (float)place);
    float p = 1;
    float q = 1;
    uint32_t k = 0;
    for (; k + 1 < floor->order; k += 2) {
      p *= around[k + 1] - 2 * cosine;
      q *= around[k] - 2 * cosine;
    }
    if (k < floor->order) {
      q *= around[k] - 2 * cosine;
      p = p * p * (1 - cosine * cosine);
      q = q * q * 0.25f;
    } else {
      p = p * p * ((1 - cosine) / 2);
      q = q * q * ((1 + cosine) / 2);
    }
    if (p + q == 0) return false;
    float loud = (float)(amplitude * floor->amplitude_offset) / (sqrtf(p + q) * full);
    float value = expf(0.11512925f * (loud - offset));
    for (; i < half && map[i] == place; i++) curve[i] = value;
  }
  return true;
}

// ---- residues -------------------------------------------------------------------------------------

// Adds a part's vectors to it. False at the end of the packet.
static bool add_part(Low *bits, const Book *book, float *restrict out, uint32_t size, bool spread) {
  uint32_t dimensions = book->dimensions;
  uint32_t count = size / dimensions;
  for (uint32_t i = 0; i < count; i++) {
    const float *vector = book->vectors + (size_t)read_entry(bits, book) * dimensions;
    if (bits->over) return false;
    if (spread) {
      for (uint32_t d = 0; d < dimensions; d++) out[i + d * count] += vector[d];
    } else {
      for (uint32_t d = 0; d < dimensions; d++) out[i * dimensions + d] += vector[d];
    }
  }
  return true;
}

// `lanes`: where each channel's residue goes, or all of theirs in one.
static void read_lanes(Vorbis *vorbis, Low *bits, const Residue *residue, float *const *lanes, uint32_t count, uint32_t length) {
  const Book *book = &vorbis->books[residue->book];
  uint32_t begin = residue->begin < length ? residue->begin : length;
  uint32_t end = residue->end < length ? residue->end : length;
  uint32_t parts = (end - begin) / residue->part;
  uint32_t together = book->dimensions;
  // Whole words of classes, which may go on behind the last part.
  size_t stride = (size_t)parts + together;
  if (stride * count > vorbis->part_room) {
    vorbis->part_room = stride * count;
    vorbis->parts = aza_grow(vorbis->parts, vorbis->part_room);
  }
  for (uint32_t pass = 0; pass < residue->passes; pass++) {
    for (uint32_t first = 0; first < parts; first += together) {
      for (uint32_t c = 0; pass == 0 && c < count; c++) {
        if (!lanes[c]) continue;
        uint32_t word = read_entry(bits, book);
        if (bits->over) return;
        for (uint32_t k = together; k-- > 0;) {
          vorbis->parts[c * stride + first + k] = (uint8_t)(word % residue->classes);
          word /= residue->classes;
        }
      }
      for (uint32_t p = first; p < parts && p < first + together; p++) {
        for (uint32_t c = 0; c < count; c++) {
          if (!lanes[c]) continue;
          int32_t which = residue->books[vorbis->parts[c * stride + p]][pass];
          if (which < 0) continue;
          float *to = lanes[c] + begin + (size_t)p * residue->part;
          if (!add_part(bits, &vorbis->books[which], to, residue->part, residue->kind == 0)) return;
        }
      }
    }
  }
}

static void read_submap(Vorbis *vorbis, Low *bits, const Mapping *mapping, uint32_t submap, uint32_t half) {
  const Residue *residue = &vorbis->residues[mapping->residues[submap]];
  float *lanes[MOST_CHANNELS];
  uint32_t count = 0;
  bool any = false;
  for (uint32_t c = 0; c < vorbis->info.channels; c++) {
    if (mapping->mux[c] != submap) continue;
    memset(vorbis->residue[c], 0, half * sizeof(float));
    any = any || !vorbis->unused[c];
    lanes[count++] = residue->kind == 2 || !vorbis->unused[c] ? vorbis->residue[c] : NULL;
  }
  if (!any) return;
  if (residue->kind != 2) {
    read_lanes(vorbis, bits, residue, lanes, count, half);
    return;
  }
  memset(vorbis->together, 0, (size_t)half * count * sizeof(float));
  read_lanes(vorbis, bits, residue, &vorbis->together, 1, half * count);
  const float *restrict from = vorbis->together;
  if (count == 2) {
    float *restrict a = lanes[0];
    float *restrict b = lanes[1];
    for (uint32_t i = 0; i < half; i++) {
      a[i] = from[2 * i];
      b[i] = from[2 * i + 1];
    }
    return;
  }
  for (uint32_t c = 0; c < count; c++) {
    for (uint32_t i = 0; i < half; i++) lanes[c][i] = from[i * count + c];
  }
}

static void uncouple(float *restrict magnitude, float *restrict angle, uint32_t half) {
  for (uint32_t i = 0; i < half; i++) {
    float m = magnitude[i];
    float a = angle[i];
    float other = (m > 0) == (a > 0) ? m - a : m + a;
    magnitude[i] = a > 0 ? m : other;
    angle[i] = a > 0 ? other : m;
  }
}

// ---- a block --------------------------------------------------------------------------------------

static void overlap(const float *restrict before, const float *restrict now, const float *restrict window, uint32_t size, float *restrict out) {
  for (uint32_t i = 0; i < size; i++) out[i] = before[i] * window[size - 1 - i] + now[i] * window[i];
}

// From a channel's lines to its frames; keeps the second half for the next block. The transform gives a
// quarter turned around on each side: that's put right as it's used.
static uint32_t synthesize(Vorbis *vorbis, uint32_t c, bool wide, bool before, float *out) {
  uint32_t half = half_of(vorbis, wide);
  uint32_t quarter = half / 2;
  float *turned = vorbis->turned;
  vDSP_DCT_Execute(vorbis->transforms[wide], vorbis->curves[c], turned);
  float *now = turned + half;
  for (uint32_t i = 0; i < quarter; i++) {
    now[i] = turned[quarter + i];
    now[quarter + i] = -turned[half - 1 - i];
  }
  float *kept = vorbis->overlap[c];
  uint32_t last = half_of(vorbis, before);
  uint32_t shorter = half < last ? half : last;
  uint32_t flat = (half > last ? half - last : last - half) / 2;
  const float *window = vorbis->windows[wide && before];
  if (last > half) {
    memcpy(out, kept, flat * sizeof(float));
    overlap(kept + flat, now, window, shorter, out + flat);
  } else {
    overlap(kept, now + flat, window, shorter, out);
    memcpy(out + shorter, now + flat + shorter, flat * sizeof(float));
  }
  for (uint32_t i = 0; i < quarter; i++) {
    kept[i] = -turned[quarter - 1 - i];
    kept[quarter + i] = -turned[i];
  }
  return (half + last) / 2;
}

static uint32_t place_of(uint32_t channels, uint32_t c) {
  static const uint8_t PLACES[9][8] = {{0}, {0}, {0, 1}, {0, 2, 1}, {0, 1, 2, 3}, {0, 2, 1, 3, 4}, {0, 2, 1, 4, 5, 3}, {0, 2, 1, 5, 6, 4, 3}, {0, 2, 1, 6, 7, 4, 5, 3}};
  return channels <= 8 ? PLACES[channels][c] : c;
}

static bool vorbis_decode(Codec *codec, const Packet *packet, const float **samples, size_t *frames) {
  Vorbis *vorbis = (Vorbis *)codec;
  uint32_t channels = vorbis->info.channels;
  Low bits = low_of(packet->data);
  if (take(&bits, 1)) return false;
  uint32_t number = take(&bits, size_of(vorbis->mode_count - 1));
  if (bits.over || number >= vorbis->mode_count) return false;
  const Mode *mode = &vorbis->modes[number];
  const Mapping *mapping = &vorbis->mappings[mode->mapping];
  // The blocks beside it: what they really are is known better by their own.
  if (mode->wide) take(&bits, 2);
  if (bits.over) return false;
  uint32_t half = half_of(vorbis, mode->wide);
  for (uint32_t c = 0; c < channels; c++) {
    const Floor *floor = &vorbis->floors[mapping->floors[mapping->mux[c]]];
    bool there = floor->kind ? draw_floor_1(vorbis, &bits, floor, half, vorbis->curves[c]) : draw_floor_0(vorbis, &bits, floor, mode->wide, vorbis->curves[c]);
    vorbis->unused[c] = !there;
    if (!there) memset(vorbis->curves[c], 0, half * sizeof(float));
  }
  for (uint32_t i = 0; i < mapping->couplings; i++) {
    uint8_t m = mapping->magnitude[i];
    uint8_t a = mapping->angle[i];
    if (vorbis->unused[m] != vorbis->unused[a]) vorbis->unused[m] = vorbis->unused[a] = false;
  }
  for (uint32_t i = 0; i < mapping->submaps; i++) read_submap(vorbis, &bits, mapping, i, half);
  for (uint32_t i = mapping->couplings; i-- > 0;) uncouple(vorbis->residue[mapping->magnitude[i]], vorbis->residue[mapping->angle[i]], half);
  bool first = vorbis->before < 0;
  uint32_t count = 0;
  for (uint32_t c = 0; c < channels; c++) {
    vDSP_vmul(vorbis->curves[c], 1, vorbis->residue[c], 1, vorbis->curves[c], 1, half);
    count = synthesize(vorbis, c, mode->wide, first ? mode->wide : vorbis->before, vorbis->plane);
    float *to = vorbis->out + place_of(channels, c);
    for (uint32_t i = 0; i < count; i++) to[i * channels] = vorbis->plane[i];
  }
  vorbis->before = mode->wide;
  *samples = vorbis->out;
  // The first one has nothing to lie over: it's only for the next.
  *frames = first ? 0 : count;
  return true;
}

static void vorbis_reset(Codec *codec) {
  ((Vorbis *)codec)->before = -1;
}

static void vorbis_close(Codec *codec) {
  Vorbis *vorbis = (Vorbis *)codec;
  free_setup(vorbis);
  for (int i = 0; i < 2; i++) {
    if (vorbis->transforms[i]) vDSP_DFT_DestroySetup(vorbis->transforms[i]);
    free(vorbis->windows[i]);
  }
  for (int c = 0; c < MOST_CHANNELS; c++) {
    free(vorbis->curves[c]);
    free(vorbis->residue[c]);
    free(vorbis->overlap[c]);
  }
  free(vorbis->turned);
  free(vorbis->plane);
  free(vorbis->together);
  free(vorbis->parts);
  free(vorbis->out);
  free(vorbis);
}

static float *make_window(uint32_t size) {
  float *window = AZA_ARRAY(float, size);
  for (uint32_t i = 0; i < size; i++) {
    double part = sin(M_PI_2 * (i + 0.5) / size);
    window[i] = (float)sin(M_PI_2 * part * part);
  }
  return window;
}

// `setup` is the first and the third of its headers, one behind the other.
Codec *codec_vorbis(const Sound *sound, AzaError *error) {
  Vorbis *vorbis = AZA_NEW(Vorbis);
  vorbis->codec = (Codec){vorbis_decode, vorbis_reset, vorbis_close, 0, 0};
  bool good = vorbis_identity(aza_upto(sound->setup, 30), &vorbis->info) && vorbis->info.channels <= MOST_CHANNELS;
  if (!good || !read_setup(vorbis, aza_from(sound->setup, 30))) {
    vorbis_close(&vorbis->codec);
    aza_fail(error, AZA_MALFORMED, "the file's Vorbis header is damaged");
    return NULL;
  }
  vorbis->codec.rate = vorbis->info.rate;
  vorbis->codec.channels = vorbis->info.channels;
  uint32_t half = vorbis->info.longer / 2;
  for (int i = 0; i < 2; i++) {
    vorbis->transforms[i] = vDSP_DCT_CreateSetup(NULL, half_of(vorbis, i), vDSP_DCT_IV);
    vorbis->windows[i] = make_window(half_of(vorbis, i));
  }
  for (uint32_t c = 0; c < vorbis->info.channels; c++) {
    vorbis->curves[c] = AZA_ARRAY(float, half);
    vorbis->residue[c] = AZA_ARRAY(float, half);
    vorbis->overlap[c] = AZA_ARRAY(float, half);
  }
  vorbis->turned = AZA_ARRAY(float, (size_t)half * 2);
  vorbis->plane = AZA_ARRAY(float, half);
  vorbis->together = AZA_ARRAY(float, (size_t)half * vorbis->info.channels);
  vorbis->out = AZA_ARRAY(float, (size_t)half * vorbis->info.channels);
  vorbis->before = -1;
  return &vorbis->codec;
}
