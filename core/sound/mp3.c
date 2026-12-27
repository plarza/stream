// MPEG audio layer III (ISO/IEC 11172-3, 13818-3), into floats that may go past full scale as the song does.
#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#include "inside.h"
#include "mp3.inc"

// Four neighbours at a time: subbands in the first half of the way, moments in the second.
typedef float V4 __attribute__((ext_vector_type(4)));

enum { LINES = 576, BANDS = 32, TIMES = 18, RESERVOIR = 1 << 12, BEHIND = 15 };

typedef enum { LONG, START, SHORT, STOP } Shape;

typedef struct {
  uint32_t length;  // bits of factors and lines
  uint32_t big;     // lines in pairs
  uint32_t gain;
  uint32_t compress;
  Shape shape;
  bool mixed;
  uint32_t table[3];
  uint32_t subgain[3];
  uint32_t region[2];
  bool preemphasis;
  uint32_t scale;
  uint32_t quads;
  uint8_t factors[40];
  uint32_t zero;  // from this line on there is nothing
} Channel;

typedef struct {
  Codec codec;
  uint8_t bits[RESERVOIR + 8];
  size_t held;
  float lines[2][LINES];
  V4 echo[2][BANDS / 4][TIMES];              // the second half of what was, by subband
  float slots[2][(BEHIND + TIMES + 2) * 64] __attribute__((aligned(16)));  // of the filter bank, oldest first
  float out[2 * 2 * LINES];
} Mp3;

// ---- tables ---------------------------------------------------------------------------------------

// Looked up by the next 8 bits: a value and its length, or where to look with the bits after those.
typedef struct {
  uint16_t value;
  uint8_t length;
  uint8_t more;  // bits of the second table
} Code;

enum { ROOT = 8, CODES = 1 << 13 };
static Code codes[CODES];
static struct {
  const Code *at;
  uint32_t linear;  // bits added to a 15
} tables[32];
static const Code *quads[2];
static float powers[8207];
static float window[512];
static float windows[4][36];
static float twice_72[TIMES];  // 1 / 2cos((2n+1)π/72)
static float twice_36[TIMES / 2];
static float dct9_even[5][5];
static float dct9_odd[4][4];
static float cos12[6][6];
static float dct_twice[5][16];
static float alias_cs[8];
static float alias_ca[8];
static float ratios_1[7][2];
static float ratios_2[2][32][2];

static size_t code_count;

static const Code *make_codes(const uint16_t *words, const uint8_t *lengths, uint32_t count, uint32_t wide) {
  Code *root = codes + code_count;
  code_count += 1 << ROOT;
  for (uint32_t i = 0; i < count; i++) {
    uint32_t length = lengths[i];
    if (length <= ROOT) continue;
    Code *at = &root[words[i] >> (length - ROOT)];
    if (length - ROOT > at->more) at->more = (uint8_t)(length - ROOT);
  }
  for (uint32_t i = 0; i < 1 << ROOT; i++) {
    if (!root[i].more) continue;
    root[i].value = (uint16_t)(code_count - (size_t)(root - codes));
    code_count += 1u << root[i].more;
  }
  for (uint32_t i = 0; i < count; i++) {
    uint32_t length = lengths[i];
    Code code = {.value = (uint16_t)((i / wide) << 4 | i % wide), .length = (uint8_t)length};
    Code *to = root;
    uint32_t place = words[i];
    uint32_t room = ROOT;
    if (length > ROOT) {
      const Code *at = &root[words[i] >> (length - ROOT)];
      to = root + at->value;
      room = at->more;
      length -= ROOT;
      place = words[i] & ((1u << length) - 1);
    }
    for (uint32_t k = 0; k < 1u << (room - length); k++) to[place << (room - length) | k] = code;
  }
  return root;
}

#define TABLE(n, wide) (tables[n].at = make_codes(CODES_##n, LENGTHS_##n, sizeof LENGTHS_##n, wide))

static void make_codebooks(void) {
  static const uint8_t LINEAR[32] = {[16] = 1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13};
  TABLE(1, 2);
  TABLE(2, 3);
  TABLE(3, 3);
  TABLE(5, 4);
  TABLE(6, 4);
  TABLE(7, 6);
  TABLE(8, 6);
  TABLE(9, 6);
  TABLE(10, 8);
  TABLE(11, 8);
  TABLE(12, 8);
  TABLE(13, 16);
  TABLE(15, 16);
  TABLE(16, 16);
  TABLE(24, 16);
  for (int i = 17; i < 32; i++) {
    if (i != 24) tables[i].at = tables[i < 24 ? 16 : 24].at;
  }
  for (int i = 0; i < 32; i++) tables[i].linear = LINEAR[i];
  quads[0] = make_codes(CODES_A, LENGTHS_A, 16, 16);
  // The other one is four bits as they are, all turned over.
  uint16_t plain[16];
  uint8_t four[16];
  for (int i = 0; i < 16; i++) {
    plain[i] = (uint16_t)(15 - i);
    four[i] = 4;
  }
  quads[1] = make_codes(plain, four, 16, 16);
}

static void make_transforms(void) {
  for (int i = 0; i < 36; i++) {
    double wide = sin(M_PI / 36 * (i + 0.5));
    windows[LONG][i] = (float)wide;
    windows[START][i] = (float)(i < 18 ? wide : i < 24 ? 1 : i < 30 ? sin(M_PI / 12 * (i - 18 + 0.5)) : 0);
    windows[SHORT][i] = (float)(i < 12 ? sin(M_PI / 12 * (i + 0.5)) : 0);
    windows[STOP][i] = (float)(i < 6 ? 0 : i < 12 ? sin(M_PI / 12 * (i - 6 + 0.5)) : i < 18 ? 1 : wide);
  }
  for (int n = 0; n < TIMES; n++) twice_72[n] = (float)(0.5 / cos((2 * n + 1) * M_PI / 72));
  for (int n = 0; n < TIMES / 2; n++) twice_36[n] = (float)(0.5 / cos((2 * n + 1) * M_PI / 36));
  for (int n = 0; n < 5; n++) {
    for (int k = 0; k < 5; k++) dct9_even[n][k] = (float)cos((2 * n + 1) * 2 * k * M_PI / 18);
  }
  for (int n = 0; n < 4; n++) {
    for (int k = 0; k < 4; k++) dct9_odd[n][k] = (float)cos((2 * n + 1) * (2 * k + 1) * M_PI / 18);
  }
  for (int i = 0; i < 6; i++) {
    for (int k = 0; k < 6; k++) cos12[i][k] = (float)cos(M_PI / 24 * (2 * (i + 3) + 7) * (2 * k + 1));
  }
  for (int e = 0; e < 5; e++) {
    int n = 2 << e;
    for (int k = 0; k < n / 2; k++) dct_twice[e][k] = (float)(0.5 / cos((2 * k + 1) * M_PI / (2 * n)));
  }
}

static void make_stereo(void) {
  for (int i = 0; i < 7; i++) {
    double t = tan(M_PI / 12 * i);
    ratios_1[i][0] = i == 6 ? 1 : (float)(t / (1 + t));
    ratios_1[i][1] = i == 6 ? 0 : (float)(1 / (1 + t));
  }
  for (int s = 0; s < 2; s++) {
    double by = s ? M_SQRT1_2 : sqrt(M_SQRT1_2);
    for (int i = 0; i < 32; i++) {
      float down = (float)pow(by, (i + 1) / 2);
      ratios_2[s][i][0] = i & 1 ? down : 1;
      ratios_2[s][i][1] = i & 1 ? 1 : down;
    }
  }
}

static void make_all(void) {
  static const double ALIAS[8] = {-0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037};
  make_codebooks();
  make_transforms();
  make_stereo();
  for (int i = 0; i < 8207; i++) powers[i] = (float)pow(i, 4.0 / 3.0);
  for (int i = 0; i < 512; i++) window[i] = (float)WINDOW[i] / 65536.0f;
  for (int i = 0; i < 8; i++) {
    double root = sqrt(1 + ALIAS[i] * ALIAS[i]);
    alias_cs[i] = (float)(1 / root);
    alias_ca[i] = (float)(ALIAS[i] / root);
  }
}

// ---- what comes before the lines ------------------------------------------------------------------

static bool read_channel(Bits *bits, const MpegHeader *header, Channel *channel) {
  bool one = header->version == 10;
  channel->length = bits_read(bits, 12);
  channel->big = bits_read(bits, 9);
  channel->gain = bits_read(bits, 8);
  channel->compress = bits_read(bits, one ? 4 : 9);
  if (channel->big > LINES / 2) return false;
  const uint16_t *bands = LONG_BANDS[header->rate_index];
  if (bits_read(bits, 1)) {
    channel->shape = (Shape)bits_read(bits, 2);
    channel->mixed = bits_read(bits, 1) && channel->shape == SHORT;
    if (channel->shape == LONG) return false;
    for (int i = 0; i < 2; i++) channel->table[i] = bits_read(bits, 5);
    for (int i = 0; i < 3; i++) channel->subgain[i] = bits_read(bits, 3);
    if (header->version == 25) channel->region[0] = bands[channel->shape == SHORT && !channel->mixed ? 6 : 8];
    else channel->region[0] = one || channel->shape == SHORT ? 36 : 54;
    channel->region[1] = LINES;
  } else {
    for (int i = 0; i < 3; i++) channel->table[i] = bits_read(bits, 5);
    uint32_t first = bits_read(bits, 4) + 1;
    uint32_t second = first + bits_read(bits, 3) + 1;
    channel->region[0] = bands[first];
    channel->region[1] = second <= 22 ? bands[second] : LINES;
  }
  channel->preemphasis = one && bits_read(bits, 1);
  channel->scale = bits_read(bits, 1) + 1;
  channel->quads = bits_read(bits, 1);
  return true;
}

static void read_some(Bits *bits, uint8_t *factors, uint32_t count, uint32_t size) {
  for (uint32_t i = 0; i < count; i++) factors[i] = (uint8_t)bits_read(bits, size);
}

// `share`: which groups are those of the granule before.
static void read_factors_1(Bits *bits, Channel *channel, const Channel *before, uint32_t share) {
  static const uint8_t SIZES[16][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {3, 0}, {1, 1}, {1, 2}, {1, 3}, {2, 1}, {2, 2}, {2, 3}, {3, 1}, {3, 2}, {3, 3}, {4, 2}, {4, 3}};
  static const uint8_t GROUPS[5] = {0, 6, 11, 16, 21};
  const uint8_t *sizes = SIZES[channel->compress];
  if (channel->shape == SHORT) {
    uint32_t low = channel->mixed ? 17 : 18;
    read_some(bits, channel->factors, low, sizes[0]);
    read_some(bits, channel->factors + low, 18, sizes[1]);
    return;
  }
  for (uint32_t i = 0; i < 4; i++) {
    uint32_t count = GROUPS[i + 1] - GROUPS[i];
    if (before && share >> (3 - i) & 1) memcpy(channel->factors + GROUPS[i], before->factors + GROUPS[i], count);
    else read_some(bits, channel->factors + GROUPS[i], count, sizes[i / 2]);
  }
}

static void read_factors_2(Bits *bits, Channel *channel, bool intensity) {
  static const uint8_t COUNTS[6][3][4] = {
      {{7, 7, 7, 0}, {12, 12, 12, 0}, {6, 15, 12, 0}}, {{6, 6, 6, 3}, {12, 9, 9, 6}, {6, 12, 9, 6}}, {{8, 8, 5, 0}, {15, 12, 9, 0}, {6, 18, 9, 0}},
      {{6, 5, 5, 5}, {9, 9, 9, 9}, {6, 9, 9, 9}},      {{6, 5, 7, 3}, {9, 9, 12, 6}, {6, 9, 12, 6}}, {{11, 10, 0, 0}, {18, 18, 0, 0}, {15, 18, 0, 0}},
  };
  uint32_t sizes[4] = {0};
  uint32_t row = 0;
  uint32_t c = channel->compress;
  if (intensity) {
    c >>= 1;
    if (c < 180) {
      sizes[0] = c / 36;
      sizes[1] = c % 36 / 6;
      sizes[2] = c % 6;
    } else if (c < 244) {
      row = 1;
      c -= 180;
      sizes[0] = c >> 4;
      sizes[1] = c >> 2 & 3;
      sizes[2] = c & 3;
    } else {
      row = 2;
      sizes[0] = (c - 244) / 3;
      sizes[1] = (c - 244) % 3;
    }
  } else if (c < 400) {
    row = 3;
    sizes[0] = (c >> 4) / 5;
    sizes[1] = (c >> 4) % 5;
    sizes[2] = c >> 2 & 3;
    sizes[3] = c & 3;
  } else if (c < 500) {
    row = 4;
    c -= 400;
    sizes[0] = (c >> 2) / 5;
    sizes[1] = (c >> 2) % 5;
    sizes[2] = c & 3;
  } else {
    row = 5;
    channel->preemphasis = true;
    sizes[0] = (c - 500) / 3;
    sizes[1] = (c - 500) % 3;
  }
  const uint8_t *counts = COUNTS[row][channel->shape != SHORT ? 0 : channel->mixed ? 2 : 1];
  uint8_t *to = channel->factors;
  for (int i = 0; i < 4; i++) {
    read_some(bits, to, counts[i], sizes[i]);
    to += counts[i];
  }
}

// ---- the lines ------------------------------------------------------------------------------------

static inline uint32_t read_code(Bits *bits, const Code *root, uint32_t *used) {
  Code code = root[bits->held >> (64 - ROOT)];
  if (code.more) code = root[code.value + (bits->held << ROOT >> (64 - code.more))];
  *used += code.length;
  bits_drop(bits, code.length);
  return code.value;
}

static inline float read_value(Bits *bits, uint32_t value, uint32_t linear, uint32_t *used) {
  if (value == 0) return 0;
  if (value == 15 && linear) {
    value += bits_read(bits, linear);
    *used += linear;
  }
  float size = powers[value];
  *used += 1;
  return bits_read(bits, 1) ? -size : size;
}

// Answers false when they go past the end of what there is.
static bool read_lines(Bits *in, Channel *channel, uint32_t length, float *lines) {
  Bits bits = *in;
  uint32_t used = 0;
  uint32_t i = 0;
  uint32_t big = channel->big * 2;
  uint32_t ends[3] = {channel->region[0], channel->region[1], LINES};
  for (int r = 0; r < 3 && length; r++) {
    uint32_t end = ends[r] < big ? ends[r] : big;
    const Code *root = tables[channel->table[r]].at;
    uint32_t linear = tables[channel->table[r]].linear;
    for (; !root && i < end; i++) lines[i] = 0;
    while (i < end && used < length) {
      bits_fill(&bits);
      uint32_t both = read_code(&bits, root, &used);
      lines[i++] = read_value(&bits, both >> 4, linear, &used);
      lines[i++] = read_value(&bits, both & 15, linear, &used);
    }
  }
  while (i <= LINES - 4 && used < length) {
    bits_fill(&bits);
    uint32_t four = read_code(&bits, quads[channel->quads], &used);
    for (int k = 0; k < 4; k++) {
      bool there = four >> (3 - k) & 1;
      lines[i + k] = !there ? 0 : bits_read(&bits, 1) ? -1.0f : 1.0f;
      used += there;
    }
    i += 4;
  }
  // The last four went over the end: they weren't meant.
  if (used > length && i > big) i -= 4;
  memset(lines + i, 0, (LINES - i) * sizeof(float));
  channel->zero = i;
  return !bits.over;
}

static float power(int32_t quarter) {
  return (float)exp2(0.25 * quarter);
}

static void louder(float *lines, uint32_t from, uint32_t to, float by) {
  for (uint32_t i = from; i < to; i++) lines[i] *= by;
}

static uint32_t least(uint32_t a, uint32_t b) {
  return a < b ? a : b;
}

typedef struct {
  const uint16_t *bands;  // where each begins, and where the last ends
  uint32_t count;
  uint32_t longs;         // of them, those of long blocks at the beginning
} Layout;

static Layout layout_of(const MpegHeader *header, const Channel *channel) {
  static const uint8_t SWITCH[9] = {8, 8, 8, 6, 6, 6, 6, 6, 3};
  uint32_t rate = header->rate_index;
  if (channel->shape != SHORT) return (Layout){LONG_BANDS[rate], 22, 22};
  if (!channel->mixed) return (Layout){SHORT_BANDS[rate], 39, 0};
  uint32_t longs = SWITCH[rate];
  return (Layout){MIXED_BANDS[rate], rate < 3 ? 38 : rate < 8 ? 36 : 39, longs};
}

static void scale_lines(const Layout *layout, const Channel *channel, float *lines) {
  static const uint8_t EMPHASIS[22] = {[11] = 1, 1, 1, 1, 2, 2, 3, 3, 3, 2};
  int32_t gain = (int32_t)channel->gain - 210;
  for (uint32_t i = 0; i < layout->count && layout->bands[i] < channel->zero; i++) {
    uint32_t down = channel->factors[i];
    int32_t less = 0;
    if (i < layout->longs) down += channel->preemphasis ? EMPHASIS[i] : 0;
    else less = 8 * (int32_t)channel->subgain[(i - layout->longs) % 3];
    float by = power(gain - less - (int32_t)(down << channel->scale));
    louder(lines, layout->bands[i], least(layout->bands[i + 1], channel->zero), by);
  }
}

// ---- two channels as one --------------------------------------------------------------------------

static void middle_side(float *restrict a, float *restrict b, uint32_t from, uint32_t to) {
  const float half = (float)M_SQRT1_2;
  for (uint32_t i = from; i < to; i++) {
    float left = (a[i] + b[i]) * half;
    float right = (a[i] - b[i]) * half;
    a[i] = left;
    b[i] = right;
  }
}

static bool silent(const float *lines, uint32_t from, uint32_t to) {
  for (uint32_t i = from; i < to; i++) {
    if (lines[i] != 0) return false;
  }
  return true;
}

typedef struct {
  const float (*ratios)[2];
  uint32_t most;
  bool middle;
} Intensity;

static void place(const Intensity *how, uint32_t position, float *restrict a, float *restrict b, uint32_t from, uint32_t to) {
  if (position < how->most) {
    float left = how->ratios[position][0];
    float right = how->ratios[position][1];
    for (uint32_t i = from; i < to; i++) {
      b[i] = a[i] * right;
      a[i] *= left;
    }
  } else if (how->middle) {
    middle_side(a, b, from, to);
  }
}

// Above the last line of the second channel there is only one sound, and where it is. Answers the line up to
// which there are two.
static uint32_t intensity(const Layout *layout, const Intensity *how, const Channel *second, float *a, float *b, uint32_t end) {
  uint8_t positions[40];
  memcpy(positions, second->factors, sizeof positions);
  uint32_t shorts = layout->count - layout->longs;
  if (shorts) memcpy(positions + layout->count - 3, positions + layout->count - 6, 3);
  else positions[21] = positions[20];
  uint32_t bound = end;
  const uint16_t *bands = layout->bands;
  bool zero[3] = {true, true, true};
  uint32_t i = layout->count;
  while (i > layout->longs) {
    for (int w = 2; w >= 0; w--) {
      i--;
      zero[w] = zero[w] && silent(b, bands[i], bands[i + 1]);
      if (zero[w]) place(how, positions[i], a, b, bands[i], bands[i + 1]);
      else if (how->middle) middle_side(a, b, bands[i], bands[i + 1]);
    }
    bound = bands[i];
    if (!zero[0] && !zero[1] && !zero[2]) return bound;
  }
  while (i > 0 && silent(b, bands[i - 1], bands[i])) {
    i--;
    place(how, positions[i], a, b, bands[i], bands[i + 1]);
    bound = bands[i];
  }
  return bound;
}

static void join(const MpegHeader *header, Channel channels[2], float lines[2][LINES]) {
  bool middle = header->extension & 2;
  if (header->mode != 1 || header->extension == 0) return;
  uint32_t end = channels[0].zero > channels[1].zero ? channels[0].zero : channels[1].zero;
  uint32_t both = end;
  if (header->extension & 1) {
    Layout layout = layout_of(header, &channels[1]);
    Intensity how = {ratios_1, 7, middle};
    if (header->version != 10) how = (Intensity){ratios_2[channels[1].compress & 1], 31, middle};
    both = intensity(&layout, &how, &channels[1], lines[0], lines[1], end);
  }
  if (middle) middle_side(lines[0], lines[1], 0, both);
  channels[0].zero = end;
  channels[1].zero = end;
}

// ---- from lines to subbands -----------------------------------------------------------------------

// Three short blocks lie one behind the other: here one line of each in turn.
static void reorder(const Layout *layout, Channel *channel, float *lines) {
  float sorted[LINES];
  const uint16_t *bands = layout->bands;
  uint32_t start = bands[layout->longs];
  uint32_t to = start;
  for (uint32_t i = layout->longs; i + 3 <= layout->count && bands[i] < channel->zero; i += 3) {
    uint32_t wide = bands[i + 1] - bands[i];
    for (uint32_t k = 0; k < wide; k++) {
      for (uint32_t w = 0; w < 3; w++) sorted[to++] = lines[bands[i] + w * wide + k];
    }
  }
  memcpy(lines + start, sorted + start, (to - start) * sizeof(float));
  if (to > channel->zero) channel->zero = to;
}

static void unalias(Channel *channel, float *lines) {
  if (channel->shape == SHORT && !channel->mixed) return;
  uint32_t most = channel->mixed ? 2 : BANDS;
  uint32_t bands = least(channel->zero / TIMES + 2, most);
  if (!channel->mixed || bands * TIMES > channel->zero) channel->zero = bands * TIMES;
  for (uint32_t at = TIMES; at < bands * TIMES; at += TIMES) {
    for (uint32_t i = 0; i < 8; i++) {
      float low = lines[at - 1 - i];
      float high = lines[at + i];
      lines[at - 1 - i] = low * alias_cs[i] - high * alias_ca[i];
      lines[at + i] = high * alias_cs[i] + low * alias_ca[i];
    }
  }
}

static inline void turn(V4 a, V4 b, V4 c, V4 d, V4 out[4]) {
  V4 low1 = __builtin_shufflevector(a, b, 0, 4, 1, 5);
  V4 low2 = __builtin_shufflevector(c, d, 0, 4, 1, 5);
  V4 high1 = __builtin_shufflevector(a, b, 2, 6, 3, 7);
  V4 high2 = __builtin_shufflevector(c, d, 2, 6, 3, 7);
  out[0] = __builtin_shufflevector(low1, low2, 0, 1, 4, 5);
  out[1] = __builtin_shufflevector(low1, low2, 2, 3, 6, 7);
  out[2] = __builtin_shufflevector(high1, high2, 0, 1, 4, 5);
  out[3] = __builtin_shufflevector(high1, high2, 2, 3, 6, 7);
}

static inline V4 load(const float *at) {
  V4 v;
  memcpy(&v, at, sizeof v);
  return v;
}

static inline void store(float *at, V4 v) {
  memcpy(at, &v, sizeof v);
}

// out[n] = Σ x[k]·cos((2n+1)kπ/18)
static inline void dct9(const V4 x[9], V4 out[9]) {
  for (int n = 0; n < 5; n++) {
    V4 even = x[0];
    for (int k = 1; k < 5; k++) even += x[2 * k] * dct9_even[n][k];
    V4 odd = 0;
    for (int k = 0; n < 4 && k < 4; k++) odd += x[2 * k + 1] * dct9_odd[n][k];
    out[n] = even + odd;
    out[8 - n] = even - odd;
  }
}

// out[n] = Σ x[k]·cos((2n+1)(2k+1)π/72): twice taken apart into sums that are half as long.
static inline void dct18(const V4 x[TIMES], V4 out[TIMES]) {
  V4 sums[TIMES];
  sums[0] = x[0];
  for (int k = 1; k < TIMES; k++) sums[k] = x[k] + x[k - 1];
  V4 even[9];
  V4 odd[9];
  for (int k = 0; k < 9; k++) {
    even[k] = sums[2 * k];
    odd[k] = sums[2 * k + 1] + (k ? sums[2 * k - 1] : 0);
  }
  V4 a[9];
  V4 b[9];
  dct9(even, a);
  dct9(odd, b);
  for (int n = 0; n < 9; n++) {
    V4 o = b[n] * twice_36[n];
    out[n] = (a[n] + o) * twice_72[n];
    out[17 - n] = (a[n] - o) * twice_72[17 - n];
  }
}

static inline void long_block(const V4 x[TIMES], const float *by, V4 now[TIMES], V4 later[TIMES]) {
  V4 y[TIMES];
  dct18(x, y);
  for (int i = 0; i < 9; i++) {
    now[i] = y[i + 9] * by[i];
    now[i + 9] = -y[17 - i] * by[i + 9];
    later[i] = -y[8 - i] * by[i + 18];
    later[i + 9] = -y[i] * by[i + 27];
  }
}

static inline void short_blocks(const V4 x[TIMES], V4 now[TIMES], V4 later[TIMES]) {
  V4 all[36] = {0};
  const float *by = windows[SHORT];
  for (int w = 0; w < 3; w++) {
    V4 y[6];
    for (int i = 0; i < 6; i++) {
      y[i] = 0;
      for (int k = 0; k < 6; k++) y[i] += x[3 * k + w] * cos12[i][k];
    }
    V4 *to = all + 6 + 6 * w;
    for (int i = 0; i < 3; i++) {
      to[2 - i] -= y[i] * by[2 - i];
      to[i + 3] += y[i] * by[i + 3];
      to[i + 6] += y[i + 3] * by[i + 6];
      to[11 - i] += y[i + 3] * by[11 - i];
    }
  }
  memcpy(now, all, TIMES * sizeof(V4));
  memcpy(later, all + TIMES, TIMES * sizeof(V4));
}

// Lines of 32 subbands to 18 moments of each, `times[moment][subband]`.
static void to_times(const Channel *channel, const float *lines, V4 echo[BANDS / 4][TIMES], float times[TIMES + 2][BANDS]) {
  uint32_t used = (channel->zero + TIMES - 1) / TIMES;
  for (uint32_t g = 0; g < BANDS / 4; g++) {
    V4 now[TIMES];
    V4 *before = echo[g];
    if (g * 4 >= used) {
      memcpy(now, before, sizeof now);
      memset(before, 0, sizeof now);
    } else {
      const float *at = lines + (size_t)g * 4 * TIMES;
      V4 x[TIMES + 2];
      for (int k = 0; k < 16; k += 4) turn(load(at + k), load(at + TIMES + k), load(at + 2 * TIMES + k), load(at + 3 * TIMES + k), x + k);
      for (int k = 16; k < TIMES; k++) x[k] = (V4){at[k], at[TIMES + k], at[2 * TIMES + k], at[3 * TIMES + k]};
      V4 later[TIMES];
      if (channel->shape == SHORT) {
        short_blocks(x, now, later);
        if (channel->mixed && g == 0) {
          // The two lowest subbands are of a long block all the same.
          V4 now_long[TIMES];
          V4 later_long[TIMES];
          long_block(x, windows[LONG], now_long, later_long);
          for (int i = 0; i < TIMES; i++) {
            now[i].lo = now_long[i].lo;
            later[i].lo = later_long[i].lo;
          }
        }
      } else {
        long_block(x, windows[channel->shape], now, later);
      }
      for (int i = 0; i < TIMES; i++) {
        now[i] += before[i];
        before[i] = later[i];
      }
    }
    // Every second subband runs backwards.
    for (int i = 0; i < TIMES; i++) store(times[i] + g * 4, i & 1 ? now[i] * (V4){1, -1, 1, -1} : now[i]);
  }
}

// ---- from subbands to sound -----------------------------------------------------------------------

// x[m] = Σ x[k]·cos((2k+1)mπ/2n), in place: the sums of its two ends, and their differences, each half as long.
#define DCT(n, half, e)                                                          \
  static inline void dct_##n(V4 *x) {                                            \
    V4 a[half];                                                                  \
    V4 b[half];                                                                  \
    for (int k = 0; k < half; k++) {                                             \
      a[k] = x[k] + x[n - 1 - k];                                                \
      b[k] = (x[k] - x[n - 1 - k]) * dct_twice[e][k];                            \
    }                                                                            \
    dct_##half(a);                                                               \
    dct_##half(b);                                                               \
    for (int k = 0; k < half; k++) {                                             \
      x[2 * k] = a[k];                                                           \
      x[2 * k + 1] = k + 1 < half ? b[k] + b[k + 1] : b[k];                      \
    }                                                                            \
  }
static inline void dct_1(V4 *x) {
  (void)x;
}
DCT(2, 1, 0)
DCT(4, 2, 1)
DCT(8, 4, 2)
DCT(16, 8, 3)
DCT(32, 16, 4)

// The 64 values of a slot, from the 32 there really are.
static void spread(const float c[BANDS], float slot[64]) {
  for (int i = 0; i < 16; i++) slot[i] = c[16 + i];
  slot[16] = 0;
  for (int i = 17; i < 48; i++) slot[i] = -c[48 - i];
  for (int i = 48; i < 64; i++) slot[i] = -c[i - 48];
}

static void to_sound(float *slots, float times[TIMES + 2][BANDS], float *out, uint32_t channels) {
  for (int t = 0; t < TIMES; t += 4) {
    V4 x[BANDS];
    for (int b = 0; b < BANDS; b += 4) turn(load(times[t] + b), load(times[t + 1] + b), load(times[t + 2] + b), load(times[t + 3] + b), x + b);
    dct_32(x);
    float by_time[4][BANDS];
    for (int b = 0; b < BANDS; b += 4) {
      V4 four[4];
      turn(x[b], x[b + 1], x[b + 2], x[b + 3], four);
      for (int i = 0; i < 4; i++) store(by_time[i] + b, four[i]);
    }
    for (int i = 0; i < 4 && t + i < TIMES; i++) spread(by_time[i], slots + (size_t)(BEHIND + t + i) * 64);
  }
  for (int t = 0; t < TIMES; t++) {
    const float *newest = slots + (size_t)(BEHIND + t) * 64;
    for (int b = 0; b < BANDS; b += 4) {
      V4 sum = 0;
      for (int i = 0; i < 8; i++) {
        const float *even = newest - i * 128;
        sum += load(even + b) * load(window + i * 64 + b);
        sum += load(even - 64 + 32 + b) * load(window + i * 64 + 32 + b);
      }
      float *to = out + (size_t)(t * BANDS + b) * channels;
      for (int k = 0; k < 4; k++) to[(uint32_t)k * channels] = sum[k];
    }
  }
  memmove(slots, slots + (size_t)TIMES * 64, (size_t)BEHIND * 64 * sizeof(float));
}

// ---- a frame --------------------------------------------------------------------------------------

typedef struct {
  uint32_t share[2];
  Channel channels[2][2];  // of each granule
} Side;

static bool read_side(Bits *bits, const MpegHeader *header, Side *side, uint32_t *back) {
  bool one = header->version == 10;
  bool mono = header->channels == 1;
  *back = bits_read(bits, one ? 9 : 8);
  bits_read(bits, one ? (mono ? 5 : 3) : (mono ? 1 : 2));
  for (uint32_t c = 0; one && c < header->channels; c++) side->share[c] = bits_read(bits, 4);
  for (uint32_t g = 0; g < header->frames / LINES; g++) {
    for (uint32_t c = 0; c < header->channels; c++) {
      if (!read_channel(bits, header, &side->channels[g][c])) return false;
    }
  }
  return !bits->over;
}

static bool read_granule(Mp3 *mp3, const MpegHeader *header, Side *side, uint32_t g, size_t at) {
  for (uint32_t c = 0; c < header->channels; c++) {
    Channel *channel = &side->channels[g][c];
    if (at / 8 > mp3->held) return false;
    Bits bits = bits_of(mp3->bits + at / 8, mp3->held - at / 8);
    bits_read(&bits, at % 8);
    Bits before = bits;
    if (header->version == 10) read_factors_1(&bits, channel, g ? &side->channels[0][c] : NULL, side->share[c]);
    else read_factors_2(&bits, channel, c > 0 && header->mode == 1 && header->extension & 1);
    uint32_t used = (uint32_t)((bits.at - before.at) * 8) + before.count - bits.count;
    if (bits.over || used > channel->length) return false;
    if (!read_lines(&bits, channel, channel->length - used, mp3->lines[c])) return false;
    at += channel->length;
  }
  return true;
}

static void play_granule(Mp3 *mp3, const MpegHeader *header, Channel *channels, float *out) {
  for (uint32_t c = 0; c < header->channels; c++) {
    Layout layout = layout_of(header, &channels[c]);
    scale_lines(&layout, &channels[c], mp3->lines[c]);
  }
  if (header->channels == 2) join(header, channels, mp3->lines);
  for (uint32_t c = 0; c < header->channels; c++) {
    if (channels[c].shape == SHORT) {
      Layout layout = layout_of(header, &channels[c]);
      reorder(&layout, &channels[c], mp3->lines[c]);
    }
    unalias(&channels[c], mp3->lines[c]);
    float times[TIMES + 2][BANDS];
    memset(times[TIMES], 0, sizeof times[0] * 2);
    to_times(&channels[c], mp3->lines[c], mp3->echo[c], times);
    to_sound(mp3->slots[c], times, out + c, header->channels);
  }
}

// Puts a frame's own bits behind those it still needs of the frames before. Answers how many bytes of those
// aren't there.
static uint32_t keep_bits(Mp3 *mp3, AzaStr bits, uint32_t back) {
  uint32_t missing = back > mp3->held ? back - (uint32_t)mp3->held : 0;
  size_t keep = back - missing;
  memmove(mp3->bits, mp3->bits + mp3->held - keep, keep);
  memcpy(mp3->bits + keep, bits.at, bits.length);
  mp3->held = keep + bits.length;
  return missing;
}

static bool mp3_decode(Codec *codec, const Packet *packet, const float **samples, size_t *frames) {
  Mp3 *mp3 = (Mp3 *)codec;
  MpegHeader header;
  if (packet->data.length < 4 || !mpeg_header(aza_be32(packet->data.at), &header)) return false;
  if (header.layer != 3 || header.channels != codec->channels || packet->data.length < header.size) return false;
  size_t head = header.crc ? 6 : 4;
  size_t side_size = header.version == 10 ? (header.channels == 1 ? 17 : 32) : (header.channels == 1 ? 9 : 17);
  if (header.size < head + side_size) return false;
  Side side = {0};
  uint32_t back = 0;
  Bits bits = bits_of(packet->data.at + head, side_size);
  if (!read_side(&bits, &header, &side, &back)) {
    mp3->held = 0;
    return false;
  }
  // What's kept is always the end of what there was, so a frame that's too much for it isn't one.
  if (back + header.size > RESERVOIR) return false;
  uint32_t missing = keep_bits(mp3, aza_from(aza_upto(packet->data, header.size), head + side_size), back);
  int64_t at = -(int64_t)missing * 8;
  uint32_t granules = header.frames / LINES;
  for (uint32_t g = 0; g < granules; g++) {
    Channel *channels = side.channels[g];
    // Begun in a frame that never came: silence, and what was fades out in it.
    if (at < 0) {
      memset(mp3->lines, 0, sizeof mp3->lines);
      channels[0].zero = 0;
      channels[1].zero = 0;
    } else if (!read_granule(mp3, &header, &side, g, (size_t)at)) {
      mp3->held = 0;
      return false;
    }
    for (uint32_t c = 0; c < header.channels; c++) at += channels[c].length;
    play_granule(mp3, &header, channels, mp3->out + (size_t)g * LINES * header.channels);
  }
  *samples = mp3->out;
  *frames = header.frames;
  return true;
}

static void mp3_reset(Codec *codec) {
  Mp3 *mp3 = (Mp3 *)codec;
  mp3->held = 0;
  memset(mp3->echo, 0, sizeof mp3->echo);
  memset(mp3->slots, 0, sizeof mp3->slots);
}

static void mp3_close(Codec *codec) {
  free(codec);
}

Codec *codec_mp3(const Sound *sound, AzaError *error) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  (void)error;
  pthread_once(&once, make_all);
  Mp3 *mp3 = AZA_NEW(Mp3);
  mp3->codec = (Codec){mp3_decode, mp3_reset, mp3_close, sound->rate, sound->channels};
  return &mp3->codec;
}
