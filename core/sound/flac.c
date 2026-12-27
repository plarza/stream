// FLAC: its stream, cut into frames by their checksums, and the decoder (RFC 9639).
#include <pthread.h>
#include <stdlib.h>

#include "inside.h"

enum { CHANNELS = 8, BLOCK = 1 << 16, FRAME_MOST = 1 << 24 };

// ---- checksums ------------------------------------------------------------------------------------

static uint8_t crc8_table[256];
static uint16_t crc16_table[8][256];

static void make_tables(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t eight = i;
    uint32_t sixteen = i << 8;
    for (int bit = 0; bit < 8; bit++) {
      eight = eight & 0x80 ? eight << 1 ^ 0x07 : eight << 1;
      sixteen = sixteen & 0x8000 ? sixteen << 1 ^ 0x8005 : sixteen << 1;
    }
    crc8_table[i] = (uint8_t)eight;
    crc16_table[0][i] = (uint16_t)sixteen;
  }
  for (uint32_t i = 0; i < 256; i++) {
    for (int k = 1; k < 8; k++) crc16_table[k][i] = (uint16_t)(crc16_table[k - 1][i] << 8 ^ crc16_table[0][crc16_table[k - 1][i] >> 8]);
  }
}

static void need_tables(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, make_tables);
}

static uint16_t crc16(uint16_t crc, const uint8_t *b, size_t length) {
  const uint16_t(*t)[256] = crc16_table;
  for (; length >= 8; length -= 8, b += 8) {
    crc = t[7][b[0] ^ crc >> 8] ^ t[6][b[1] ^ (crc & 255)] ^ t[5][b[2]] ^ t[4][b[3]] ^ t[3][b[4]] ^ t[2][b[5]] ^ t[1][b[6]] ^ t[0][b[7]];
  }
  while (length--) crc = (uint16_t)(crc << 8 ^ t[0][(crc >> 8 ^ *b++) & 255]);
  return crc;
}

// ---- headers --------------------------------------------------------------------------------------

bool flac_info(AzaStr streaminfo, FlacInfo *info) {
  need_tables();
  if (streaminfo.length < 34) return false;
  const uint8_t *b = (const uint8_t *)streaminfo.at;
  uint64_t packed = aza_be64(b + 10);
  *info = (FlacInfo){
      .rate = (uint32_t)(packed >> 44),
      .channels = (uint32_t)(packed >> 41 & 7) + 1,
      .bits = (uint32_t)(packed >> 36 & 31) + 1,
      .most = aza_be16(b + 2),
      .total = packed & 0xfffffffffull,
  };
  return info->rate > 0 && info->bits >= 4;
}

// A number written as UTF-8 writes a character, up to 36 bits.
static bool coded_number(const uint8_t *b, size_t length, size_t *at, uint64_t *number) {
  if (*at >= length) return false;
  uint8_t first = b[(*at)++];
  int more = 0;
  while (more < 8 && first & 0x80 >> more) more++;
  if (more == 0) {
    *number = first;
    return true;
  }
  if (more == 1 || more == 8) return false;
  uint64_t value = first & (0x7fu >> more);
  for (int i = 1; i < more; i++) {
    if (*at >= length || (b[*at] & 0xc0) != 0x80) return false;
    value = value << 6 | (b[(*at)++] & 0x3f);
  }
  *number = value;
  return true;
}

bool flac_header(AzaStr bytes, FlacHeader *header) {
  static const uint32_t RATES[] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
  static const uint32_t BITS[] = {0, 8, 12, 0, 16, 20, 24, 32};
  const uint8_t *b = (const uint8_t *)bytes.at;
  if (bytes.length < 6 || b[0] != 0xff || (b[1] & 0xfe) != 0xf8 || b[3] & 1) return false;
  uint32_t size = b[2] >> 4;
  uint32_t rate = b[2] & 15;
  uint32_t assignment = b[3] >> 4;
  uint32_t bits = b[3] >> 1 & 7;
  if (size == 0 || rate == 15 || assignment > 10 || bits == 3) return false;
  *header = (FlacHeader){
      .variable = b[1] & 1,
      .rate = rate < 12 ? RATES[rate] : 0,
      .bits = BITS[bits],
      .assignment = assignment,
      .channels = assignment < 8 ? assignment + 1 : 2,
  };
  size_t at = 4;
  if (!coded_number(b, bytes.length, &at, &header->number)) return false;
  size_t rest = (size == 6 ? 1u : size == 7 ? 2u : 0u) + (rate == 12 ? 1u : rate > 12 ? 2u : 0u);
  if (at + rest >= bytes.length) return false;
  if (size == 1) header->frames = 192;
  else if (size <= 5) header->frames = 576u << (size - 2);
  else if (size == 6) header->frames = b[at++] + 1u;
  else if (size == 7) header->frames = aza_be16(b + at) + 1u, at += 2;
  else header->frames = 256u << (size - 8);
  if (rate == 12) header->rate = b[at++] * 1000u;
  else if (rate > 12) header->rate = aza_be16(b + at) * (rate == 14 ? 10u : 1u), at += 2;
  uint8_t crc = 0;
  for (size_t i = 0; i < at; i++) crc = crc8_table[crc ^ b[i]];
  header->size = (uint32_t)at + 1;
  return crc == b[at] && header->frames <= BLOCK;
}

// ---- the stream -----------------------------------------------------------------------------------

typedef struct {
  Box box;
  FlacInfo info;
  uint8_t setup[34];
  uint64_t start;  // of the first frame
  AzaBuf frame;    // the one being given
  FlacHeader header;
  uint32_t block;  // frames in every block but the last, where all are as long
  AZA_LIST(struct { uint64_t frame; uint64_t byte; }) places;
} Flac;

enum { HEADER_MOST = 16 };

static uint64_t first_frame(const Flac *flac, const FlacHeader *header) {
  return header->variable ? header->number : header->number * flac->block;
}

static bool fits(const Flac *flac, const FlacHeader *header) {
  return header->channels == flac->info.channels && (header->rate == 0 || header->rate == flac->info.rate) &&
         (header->bits == 0 || header->bits == flac->info.bits);
}

// To the next header there is, which is read but not moved past. False at the end, or when it broke.
static bool flac_sync(Flac *flac, FlacHeader *header) {
  Reader *reader = flac->box.reader;
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, READER_LOOK / 8, &got);
    if (!b || got < 6) return false;
    for (size_t i = 0; i + 1 < got; i++) {
      const uint8_t *sync = memchr(b + i, 0xff, got - 1 - i);
      if (!sync) break;
      i = (size_t)(sync - b);
      if ((b[i + 1] & 0xfe) != 0xf8) continue;
      if (i + HEADER_MOST > got && got == READER_LOOK / 8) {
        got = i + 1;  // looked at whole the next time
        break;
      }
      if (!flac_header(aza_bytes(b + i, got - i), header) || !fits(flac, header)) continue;
      reader->next += i;
      return true;
    }
    reader->next += got - 1;
  }
}

static bool follows(const Flac *flac, const FlacHeader *next) {
  const FlacHeader *now = &flac->header;
  if (now->variable != next->variable) return false;
  return next->number == now->number + (now->variable ? now->frames : 1);
}

// Takes the frame that begins here: up to the next header, which either the checksum before it or its own
// number says is one.
static bool flac_take(Flac *flac) {
  Reader *reader = flac->box.reader;
  AzaBuf *frame = &flac->frame;
  aza_clear(frame);
  uint16_t crc = 0;
  size_t whole = 0;  // where the checksum last was right: for the end of the file, with something behind the last frame
  size_t checked = 0;
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, READER_LOOK / 4, &got);
    if (!b) return false;
    bool last = got < READER_LOOK / 4;
    size_t end = last ? got : got - HEADER_MOST;
    for (size_t i = frame->length == 0 ? flac->header.size : 0; i < end; i++) {
      const uint8_t *sync = memchr(b + i, 0xff, end - i);
      if (!sync) break;
      i = (size_t)(sync - b);
      FlacHeader next;
      if (i + 1 >= got || (b[i + 1] & 0xfe) != 0xf8) continue;
      if (!flac_header(aza_bytes(b + i, got - i), &next) || !fits(flac, &next)) continue;
      size_t done = checked - frame->length;
      crc = crc16(crc, b + done, i - done);
      checked = frame->length + i;
      if (crc != 0 && !follows(flac, &next)) continue;
      aza_add(frame, aza_bytes(b, i));
      reader->next += i;
      return true;
    }
    size_t done = checked - frame->length;
    if (last) {
      for (size_t i = done; i < end; i++) {
        crc = (uint16_t)(crc << 8 ^ crc16_table[0][(crc >> 8 ^ b[i]) & 255]);
        if (crc == 0) whole = frame->length + i + 1;
      }
    } else {
      crc = crc16(crc, b + done, end - done);
    }
    aza_add(frame, aza_bytes(b, end));
    checked = frame->length;
    reader->next += end;
    if (last) {
      if (whole) frame->length = whole;
      return true;
    }
    if (frame->length > FRAME_MOST) return true;  // it isn't one: the decoder will say so
  }
}

static Took flac_next(Box *box, Packet *packet, AzaError *error) {
  Flac *flac = (Flac *)box;
  if (!flac_sync(flac, &flac->header) || !flac_take(flac)) {
    if (!reader_broke(box->reader)) return ENDED;
    return aza_failed_with(error, box->reader->broke), BROKE;
  }
  *packet = (Packet){.at = (int64_t)first_frame(flac, &flac->header), .frames = flac->header.frames, .data = aza_all(&flac->frame)};
  return TOOK;
}

static bool flac_seek(Box *box, int64_t to, AzaError *error) {
  Flac *flac = (Flac *)box;
  uint64_t want = (uint64_t)to;
  if (flac->info.total && want > flac->info.total) return aza_fail(error, AZA_FAILED, "that's past the end of the song");
  uint64_t low = flac->start;
  uint64_t high = reader_length(box->reader);
  for (size_t i = 0; i < flac->places.count; i++) {
    uint64_t byte = flac->start + flac->places.items[i].byte;
    if (high && byte >= high) break;
    if (flac->places.items[i].frame <= want) {
      low = byte;
    } else {
      high = byte;
      break;
    }
  }
  FlacHeader header;
  // Halves of what's left, as long as it's more than a frame or two.
  while (high > low && high - low > READER_LOOK) {
    uint64_t middle = low + (high - low) / 2;
    reader_seek(box->reader, middle);
    bool found = flac_sync(flac, &header);
    if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
    if (found && first_frame(flac, &header) <= want) low = reader_at(box->reader);
    else high = middle;
  }
  reader_seek(box->reader, low);
  for (;;) {
    if (!flac_sync(flac, &header)) return reader_broke(box->reader) ? aza_failed_with(error, box->reader->broke) : true;
    uint64_t first = first_frame(flac, &header);
    if (first + header.frames > want) return true;
    flac->header = header;
    if (!flac_take(flac)) return aza_failed_with(error, box->reader->broke);
  }
}

static void flac_close(Box *box) {
  Flac *flac = (Flac *)box;
  aza_free(&flac->frame);
  free(flac->places.items);
  free(flac);
}

static bool read_places(Flac *flac, uint32_t length) {
  for (uint32_t i = 0; i < length / 18; i++) {
    uint8_t b[18];
    if (!reader_read(flac->box.reader, b, sizeof b)) return false;
    uint64_t frame = aza_be64(b);
    if (frame == UINT64_MAX) continue;
    size_t count = flac->places.count;
    uint64_t byte = aza_be64(b + 8);
    // Only as long as they go up, as they have to.
    if (count && (flac->places.items[count - 1].frame >= frame || flac->places.items[count - 1].byte >= byte)) continue;
    if (byte > INT64_MAX) continue;
    flac->places.count++;
    if (count == flac->places.room) {
      flac->places.room = count ? count * 2 : 64;
      flac->places.items = aza_grow(flac->places.items, aza_times(flac->places.room, sizeof *flac->places.items));
    }
    flac->places.items[count].frame = frame;
    flac->places.items[count].byte = byte;
  }
  return true;
}

Box *box_flac(Reader *reader, AzaError *error) {
  need_tables();
  Flac *flac = AZA_NEW(Flac);
  flac->box = (Box){.next = flac_next, .seek = flac_seek, .close = flac_close, .reader = reader};
  reader_skip(reader, 4);
  bool known = false;
  for (bool last = false; !last;) {
    uint8_t head[4];
    if (!reader_read(reader, head, 4)) goto failed;
    last = head[0] & 0x80;
    uint32_t length = aza_be32(head) & 0xffffff;
    uint64_t start = reader_at(reader);
    if ((head[0] & 0x7f) == 0 && length == 34 && !known) {
      if (!reader_read(reader, flac->setup, 34)) goto failed;
      known = flac_info(aza_bytes(flac->setup, 34), &flac->info);
    } else if ((head[0] & 0x7f) == 3 && !read_places(flac, length)) {
      goto failed;
    }
    reader_seek(reader, start + length);
  }
  if (!known) goto failed;
  FlacHeader first;
  if (!flac_sync(flac, &first)) {
    if (reader_broke(reader)) goto failed;
    first = (FlacHeader){.frames = flac->info.most};
  }
  flac->block = first.frames;
  // A stream that begins somewhere in the middle, with a shorter block, can't be told from its first one.
  if (!first.variable && flac->info.most > flac->block) flac->block = flac->info.most;
  flac->start = reader_at(reader);
  flac->box.sound = (Sound){
      .codec = CODEC_FLAC,
      .rate = flac->info.rate,
      .channels = flac->info.channels,
      .tick = 1.0 / flac->info.rate,
      .total = flac->info.total,
      .end = NO_END,
      .bits = flac->info.bits,
      .setup = aza_bytes(flac->setup, 34),
  };
  return &flac->box;
failed:
  box_failed(reader, error, "the file's FLAC header is damaged");
  flac_close(&flac->box);
  return NULL;
}

// ---- the decoder ----------------------------------------------------------------------------------

typedef struct {
  Codec codec;
  FlacInfo info;
  int32_t *planes[CHANNELS];
  int64_t *wide;  // the difference of two channels of 32 bits has 33
  float *out;
  uint32_t room;  // frames
} Decoder;

static void make_room(Decoder *decoder, uint32_t frames) {
  if (frames <= decoder->room) return;
  decoder->room = frames;
  for (uint32_t c = 0; c < decoder->info.channels; c++) decoder->planes[c] = aza_grow(decoder->planes[c], aza_times(frames, sizeof(int32_t)));
  if (decoder->info.bits == 32) decoder->wide = aza_grow(decoder->wide, aza_times(frames, sizeof(int64_t)));
  decoder->out = aza_grow(decoder->out, aza_times(frames, decoder->info.channels * sizeof(float)));
}

// Negative numbers are the odd ones.
static inline int32_t unfold(uint32_t n) {
  return (int32_t)(n >> 1) ^ -(int32_t)(n & 1);
}

static bool read_rice(Bits *in, int32_t *out, uint32_t count, uint32_t parameter) {
  Bits bits = *in;
  for (uint32_t i = 0; i < count; i++) {
    bits_fill(&bits);
    uint32_t zeros = 0;
    if (__builtin_expect(bits.held >> 8 == 0, 0)) {
      // A long run of zeros: rare, and in a damaged file maybe without an end.
      while (bits.count && bits.held >> (64 - bits.count) == 0) {
        zeros += bits.count;
        bits_drop(&bits, bits.count);
        bits_fill(&bits);
      }
      if (bits.count == 0) return false;
    }
    uint32_t here = (uint32_t)__builtin_clzll(bits.held | 1);
    bits_drop(&bits, here + 1);
    if (bits.over) return false;
    zeros += here;
    out[i] = unfold(zeros << parameter | bits_read(&bits, parameter));
  }
  *in = bits;
  return !bits.over;
}

static bool read_residual(Bits *bits, int32_t *out, uint32_t frames, uint32_t order) {
  uint32_t method = bits_read(bits, 2);
  if (method > 1) return false;
  uint32_t width = method ? 5 : 4;
  uint32_t escape = method ? 31 : 15;
  uint32_t split = bits_read(bits, 4);
  uint32_t each = frames >> split;
  if (each << split != frames || each < order) return false;
  uint32_t at = order;
  for (uint32_t part = 0; part < 1u << split; part++) {
    uint32_t count = part ? each : each - order;
    uint32_t parameter = bits_read(bits, width);
    if (parameter == escape) {
      uint32_t size = bits_read(bits, 5);
      for (uint32_t i = 0; i < count; i++) out[at + i] = size ? (int32_t)(bits_read(bits, size) << (32 - size)) >> (32 - size) : 0;
      if (bits->over) return false;
    } else if (!read_rice(bits, out + at, count, parameter)) {
      return false;
    }
    at += count;
  }
  return true;
}

static int64_t read_signed(Bits *bits, uint32_t size) {
  uint64_t value = size > 32 ? (uint64_t)bits_read(bits, size - 32) << 32 | bits_read(bits, 32) : bits_read(bits, size);
  return (int64_t)(value << (64 - size)) >> (64 - size);
}

// Sums wrap around as a damaged file has them, never undefined.
static void undo_fixed(int32_t *s, uint32_t frames, uint32_t order) {
  uint32_t *u = (uint32_t *)s;
  switch (order) {
    case 1:
      for (uint32_t i = 1; i < frames; i++) u[i] += u[i - 1];
      break;
    case 2:
      for (uint32_t i = 2; i < frames; i++) u[i] += 2 * u[i - 1] - u[i - 2];
      break;
    case 3:
      for (uint32_t i = 3; i < frames; i++) u[i] += 3 * u[i - 1] - 3 * u[i - 2] + u[i - 3];
      break;
    case 4:
      for (uint32_t i = 4; i < frames; i++) u[i] += 4 * u[i - 1] - 6 * u[i - 2] + 4 * u[i - 3] - u[i - 4];
      break;
    default: break;
  }
}

#define PREDICT(name, order, Sum, Signed)                                                                                \
  static void name(int32_t *s, uint32_t frames, const int32_t *restrict by, uint32_t many, uint32_t shift) {    \
    (void)many;                                                                                                  \
    for (uint32_t i = (order); i < frames; i++) {                                                                \
      const int32_t *before = s + i - (order);                                                                   \
      Sum sum = 0;                                                                                               \
      for (uint32_t k = 0; k < (order); k++) sum += (Sum)(Signed)by[k] * (Sum)(Signed)before[k];                 \
      s[i] = (int32_t)((uint32_t)s[i] + (uint32_t)((Signed)sum >> shift));                                       \
    }                                                                                                            \
  }
// Those encoders use have a loop of their own, that a processor runs a few times faster.
PREDICT(predict_8, 8, uint32_t, int32_t)
PREDICT(predict_12, 12, uint32_t, int32_t)
PREDICT(predict_wide_8, 8, uint64_t, int64_t)
PREDICT(predict_wide_12, 12, uint64_t, int64_t)
PREDICT(predict_any, many, uint64_t, int64_t)

static bool fits_32(uint32_t bits, uint32_t precision, uint32_t order) {
  return bits + precision + (32 - (uint32_t)__builtin_clz(order)) <= 32;
}

static bool read_predicted(Bits *bits, int32_t *out, uint32_t frames, uint32_t order, uint32_t size) {
  if (order > frames || size > 32) return false;
  for (uint32_t i = 0; i < order; i++) out[i] = (int32_t)read_signed(bits, size);
  uint32_t precision = bits_read(bits, 4) + 1;
  int32_t shift = (int32_t)read_signed(bits, 5);
  if (precision == 16 || shift < 0) return false;
  int32_t by[32];
  // The one for the sample just before comes first in the file, and last here.
  for (uint32_t i = order; i-- > 0;) by[i] = (int32_t)read_signed(bits, precision);
  if (!read_residual(bits, out, frames, order)) return false;
  bool narrow = fits_32(size, precision, order);
  if (order == 8) (narrow ? predict_8 : predict_wide_8)(out, frames, by, order, (uint32_t)shift);
  else if (order == 12) (narrow ? predict_12 : predict_wide_12)(out, frames, by, order, (uint32_t)shift);
  else predict_any(out, frames, by, order, (uint32_t)shift);
  return true;
}

static bool read_channel(Bits *bits, int32_t *out, uint32_t frames, uint32_t size) {
  if (bits_read(bits, 1)) return false;
  uint32_t kind = bits_read(bits, 6);
  uint32_t wasted = 0;
  if (bits_read(bits, 1)) {
    for (wasted = 1; !bits_read(bits, 1); wasted++) {
      if (bits->over || wasted >= size) return false;
    }
    if (wasted >= size) return false;
    size -= wasted;
  }
  if (kind == 0) {
    int32_t value = (int32_t)read_signed(bits, size);
    for (uint32_t i = 0; i < frames; i++) out[i] = value;
  } else if (kind == 1) {
    for (uint32_t i = 0; i < frames; i++) out[i] = (int32_t)read_signed(bits, size);
  } else if (kind >= 8 && kind <= 12) {
    uint32_t order = kind - 8;
    if (order > frames) return false;
    for (uint32_t i = 0; i < order; i++) out[i] = (int32_t)read_signed(bits, size);
    if (!read_residual(bits, out, frames, order)) return false;
    undo_fixed(out, frames, order);
  } else if (kind >= 32) {
    if (!read_predicted(bits, out, frames, kind - 31, size)) return false;
  } else {
    return false;
  }
  if (wasted) {
    for (uint32_t i = 0; i < frames; i++) out[i] = (int32_t)((uint32_t)out[i] << wasted);
  }
  return !bits->over;
}

// The same for the one channel that may have 33 bits: slower, and hardly ever there.
static bool read_wide(Bits *bits, int32_t *residual, int64_t *out, uint32_t frames, uint32_t size) {
  if (bits_read(bits, 1)) return false;
  uint32_t kind = bits_read(bits, 6);
  uint32_t wasted = 0;
  if (bits_read(bits, 1)) {
    for (wasted = 1; !bits_read(bits, 1); wasted++) {
      if (bits->over || wasted >= size) return false;
    }
    if (wasted >= size) return false;
    size -= wasted;
  }
  int32_t by[32] = {0};
  uint32_t order = 0;
  uint32_t shift = 0;
  if (kind <= 1) {
    int64_t value = kind == 0 ? read_signed(bits, size) : 0;
    for (uint32_t i = 0; i < frames; i++) out[i] = kind ? read_signed(bits, size) : value;
  } else {
    static const int32_t FIXED[5][4] = {{0}, {1}, {-1, 2}, {1, -3, 3}, {-1, 4, -6, 4}};
    bool fixed = kind >= 8 && kind <= 12;
    if (!fixed && kind < 32) return false;
    order = fixed ? kind - 8 : kind - 31;
    if (order > frames) return false;
    for (uint32_t i = 0; i < order; i++) out[i] = read_signed(bits, size);
    if (fixed) {
      memcpy(by, FIXED[order], sizeof FIXED[order]);
    } else {
      uint32_t precision = bits_read(bits, 4) + 1;
      int32_t said = (int32_t)read_signed(bits, 5);
      if (precision == 16 || said < 0) return false;
      shift = (uint32_t)said;
      for (uint32_t i = order; i-- > 0;) by[i] = (int32_t)read_signed(bits, precision);
    }
    if (!read_residual(bits, residual, frames, order)) return false;
    for (uint32_t i = order; i < frames; i++) {
      __int128 sum = 0;
      for (uint32_t k = 0; k < order; k++) sum += (__int128)by[k] * out[i - order + k];
      out[i] = (int64_t)((uint64_t)(int64_t)(sum >> shift) + (uint64_t)(int64_t)residual[i]);
    }
  }
  for (uint32_t i = 0; wasted && i < frames; i++) out[i] = (int64_t)((uint64_t)out[i] << wasted);
  return !bits->over;
}

static void join(uint32_t assignment, int32_t *restrict a, int32_t *restrict b, uint32_t frames) {
  uint32_t *x = (uint32_t *)a;
  uint32_t *y = (uint32_t *)b;
  if (assignment == 8) {
    for (uint32_t i = 0; i < frames; i++) y[i] = x[i] - y[i];
  } else if (assignment == 9) {
    for (uint32_t i = 0; i < frames; i++) x[i] += y[i];
  } else {
    for (uint32_t i = 0; i < frames; i++) {
      uint32_t middle = x[i] << 1 | (y[i] & 1);
      x[i] = (uint32_t)((int32_t)(middle + y[i]) >> 1);
      y[i] = (uint32_t)((int32_t)(middle - y[i]) >> 1);
    }
  }
}

static void join_wide(uint32_t assignment, int32_t *a, int32_t *b, const int64_t *side, uint32_t frames) {
  for (uint32_t i = 0; i < frames; i++) {
    uint64_t s = (uint64_t)side[i];
    if (assignment == 8) {
      b[i] = (int32_t)((uint64_t)(int64_t)a[i] - s);
    } else if (assignment == 9) {
      a[i] = (int32_t)((uint64_t)(int64_t)b[i] + s);
    } else {
      uint64_t middle = (uint64_t)(int64_t)a[i] << 1 | (s & 1);
      a[i] = (int32_t)((int64_t)(middle + s) >> 1);
      b[i] = (int32_t)((int64_t)(middle - s) >> 1);
    }
  }
}

static bool flac_decode(Codec *codec, const Packet *packet, const float **samples, size_t *frames) {
  Decoder *decoder = (Decoder *)codec;
  FlacHeader header;
  if (!flac_header(packet->data, &header) || header.channels != decoder->info.channels) return false;
  Bits bits = bits_of(packet->data.at + header.size, packet->data.length - header.size);
  uint32_t size = header.bits ? header.bits : decoder->info.bits;
  uint32_t difference = header.assignment == 8 || header.assignment == 10 ? 1 : header.assignment == 9 ? 0 : CHANNELS;
  bool wide = size == 32 && difference < CHANNELS && decoder->info.bits == 32;
  if (size > decoder->info.bits && size == 32) return false;
  make_room(decoder, header.frames);
  for (uint32_t c = 0; c < header.channels; c++) {
    bool read = wide && c == difference ? read_wide(&bits, decoder->planes[c], decoder->wide, header.frames, 33)
                                        : read_channel(&bits, decoder->planes[c], header.frames, size + (c == difference));
    if (!read) return false;
  }
  int32_t **planes = decoder->planes;
  if (wide) join_wide(header.assignment, planes[0], planes[1], decoder->wide, header.frames);
  else if (difference < CHANNELS) join(header.assignment, planes[0], planes[1], header.frames);
  float scale = 1.0f / (float)(1ull << (size - 1));
  float *out = decoder->out;
  uint32_t channels = header.channels;
  if (channels == 2) {
    const int32_t *restrict left = planes[0];
    const int32_t *restrict right = planes[1];
    for (uint32_t i = 0; i < header.frames; i++) {
      out[2 * i] = (float)left[i] * scale;
      out[2 * i + 1] = (float)right[i] * scale;
    }
  } else {
    for (uint32_t c = 0; c < channels; c++) {
      for (uint32_t i = 0; i < header.frames; i++) out[i * channels + c] = (float)planes[c][i] * scale;
    }
  }
  if (header.rate) codec->rate = header.rate;
  *samples = out;
  *frames = header.frames;
  return true;
}

static void flac_reset(Codec *codec) {
  (void)codec;
}

static void flac_free(Codec *codec) {
  Decoder *decoder = (Decoder *)codec;
  for (int c = 0; c < CHANNELS; c++) free(decoder->planes[c]);
  free(decoder->wide);
  free(decoder->out);
  free(decoder);
}

Codec *codec_flac(const Sound *sound, AzaError *error) {
  FlacInfo info;
  if (!flac_info(sound->setup, &info)) {
    aza_fail(error, AZA_MALFORMED, "the file's FLAC header is damaged");
    return NULL;
  }
  Decoder *decoder = AZA_NEW(Decoder);
  decoder->codec = (Codec){flac_decode, flac_reset, flac_free, info.rate, info.channels};
  decoder->info = info;
  make_room(decoder, info.most);
  return &decoder->codec;
}
