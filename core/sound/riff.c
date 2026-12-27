// WAV and AIFF: chunks, one of which is the samples as they are.
#include <math.h>
#include <stdlib.h>

#include "inside.h"

typedef struct {
  Box box;
  uint64_t start;  // of the samples in the file
  uint64_t end;    // or `NO_END`
  uint32_t frame;  // bytes
  uint8_t *buf;
} Riff;

enum { RIFF_FRAMES = 1 << 11, CHANNELS = 32 };

static Took riff_next(Box *box, Packet *packet, AzaError *error) {
  Riff *riff = (Riff *)box;
  uint64_t at = reader_at(box->reader);
  if (at < riff->start || at >= riff->end) return ENDED;
  uint64_t left = (riff->end - at) / riff->frame;
  size_t want = (size_t)(left < RIFF_FRAMES ? left : RIFF_FRAMES) * riff->frame;
  size_t have = 0;
  while (have < want) {
    size_t got = 0;
    const uint8_t *from = reader_look(box->reader, want - have < READER_LOOK ? want - have : READER_LOOK, &got);
    if (!from) return box_failed(box->reader, error, ""), BROKE;
    if (got == 0) break;
    memcpy(riff->buf + have, from, got);
    box->reader->next += got;
    have += got;
  }
  uint32_t frames = (uint32_t)(have / riff->frame);
  if (frames == 0) return ENDED;
  *packet = (Packet){.at = (int64_t)((at - riff->start) / riff->frame), .frames = frames, .data = aza_bytes(riff->buf, (size_t)frames * riff->frame)};
  return TOOK;
}

static bool riff_seek(Box *box, int64_t to, AzaError *error) {
  Riff *riff = (Riff *)box;
  if (box->sound.total && (uint64_t)to > box->sound.total) return aza_fail(error, AZA_FAILED, "that's past the end of the song");
  reader_seek(box->reader, riff->start + (uint64_t)to * riff->frame);
  return true;
}

static void riff_close(Box *box) {
  free(((Riff *)box)->buf);
  free(box);
}

static Box *riff_open(Reader *reader, Sound sound, uint64_t start, uint64_t length, AzaError *error) {
  if (sound.rate == 0 || sound.channels == 0 || sound.channels > CHANNELS || sound.bits == 0) {
    aza_fail(error, AZA_MALFORMED, "the file doesn't say how its samples are written");
    return NULL;
  }
  Riff *riff = AZA_NEW(Riff);
  riff->box = (Box){.next = riff_next, .seek = riff_seek, .close = riff_close, .reader = reader, .sound = sound};
  riff->frame = sound.bits / 8 * sound.channels;
  riff->start = start;
  riff->end = length == NO_END ? NO_END : start + length;
  riff->buf = aza_alloc((size_t)RIFF_FRAMES * riff->frame);
  riff->box.sound.codec = CODEC_PCM;
  riff->box.sound.tick = 1.0 / sound.rate;
  riff->box.sound.end = NO_END;
  riff->box.sound.total = length == NO_END ? 0 : length / riff->frame;
  reader_seek(reader, start);
  return &riff->box;
}

// ---- WAV ------------------------------------------------------------------------------------------

enum { WAVE_PCM = 1, WAVE_FLOAT = 3, WAVE_ALAW = 6, WAVE_MULAW = 7, WAVE_EXTENSIBLE = 0xfffe };

static bool wav_format(const uint8_t *b, size_t length, Sound *sound) {
  if (length < 16) return false;
  uint32_t format = aza_le16(b);
  sound->channels = aza_le16(b + 2);
  sound->rate = aza_le32(b + 4);
  sound->bits = aza_le16(b + 14);
  // Its real format is the start of a long name.
  if (format == WAVE_EXTENSIBLE) {
    if (length < 40) return false;
    format = aza_le16(b + 24);
  }
  switch (format) {
    case WAVE_PCM: sound->pcm = sound->bits == 8 ? PCM_UNSIGNED : PCM_INT; break;
    case WAVE_FLOAT: sound->pcm = PCM_FLOAT; break;
    case WAVE_ALAW: sound->pcm = PCM_ALAW; break;
    case WAVE_MULAW: sound->pcm = PCM_MULAW; break;
    default: return false;
  }
  return sound->bits >= 8 && sound->bits <= 64 && sound->bits % 8 == 0;
}

Box *box_wav(Reader *reader, AzaError *error) {
  Sound sound = {0};
  bool known = false;
  uint8_t head[12];
  if (!reader_read(reader, head, 12)) return box_failed(reader, error, "the file ends in its header"), NULL;
  for (;;) {
    uint8_t chunk[8];
    if (!reader_read(reader, chunk, 8)) return box_failed(reader, error, "there's no sound in the file"), NULL;
    uint32_t length = aza_le32(chunk + 4);
    uint64_t start = reader_at(reader);
    if (memcmp(chunk, "fmt ", 4) == 0) {
      uint8_t format[40] = {0};
      size_t size = length < sizeof format ? length : sizeof format;
      if (!reader_read(reader, format, size)) return box_failed(reader, error, "the file ends in its header"), NULL;
      if (!wav_format(format, size, &sound)) return aza_fail(error, AZA_MALFORMED, "this kind of WAV file can't be played"), NULL;
      known = true;
    } else if (memcmp(chunk, "data", 4) == 0) {
      if (!known) return aza_fail(error, AZA_MALFORMED, "the file doesn't say how its samples are written"), NULL;
      // Written by something that didn't know yet how long it would be.
      return riff_open(reader, sound, start, length == UINT32_MAX ? NO_END : length, error);
    }
    reader_seek(reader, start + length + (length & 1));
  }
}

// ---- AIFF -----------------------------------------------------------------------------------------

// 80 bits: a sign and an exponent, and 64 of a fraction with its 1 written out.
static double extended(const uint8_t *b) {
  int exponent = (aza_be16(b) & 0x7fff) - 16383 - 63;
  return ldexp((double)aza_be64(b + 2), exponent);
}

static bool aiff_format(const uint8_t *b, size_t length, bool compressed, Sound *sound) {
  if (length < (compressed ? 22 : 18)) return false;
  sound->channels = aza_be16(b);
  sound->bits = (aza_be16(b + 6) + 7u) / 8 * 8;
  double rate = extended(b + 8);
  if (!(rate >= 1 && rate <= UINT32_MAX)) return false;
  sound->rate = (uint32_t)rate;
  sound->big = true;
  sound->pcm = PCM_INT;
  if (!compressed) return sound->bits >= 8 && sound->bits <= 32;
  char kind[5] = {0};
  for (int i = 0; i < 4; i++) kind[i] = (char)(b[18 + i] | 0x20);
  if (strcmp(kind, "none") == 0 || strcmp(kind, "twos") == 0) return sound->bits >= 8 && sound->bits <= 32;
  if (strcmp(kind, "in24") == 0) return sound->bits = 24, true;
  if (strcmp(kind, "in32") == 0) return sound->bits = 32, true;
  if (strcmp(kind, "raw ") == 0) return sound->pcm = PCM_UNSIGNED, sound->bits == 8;
  if (strcmp(kind, "fl32") == 0) return sound->pcm = PCM_FLOAT, sound->bits = 32, true;
  if (strcmp(kind, "fl64") == 0) return sound->pcm = PCM_FLOAT, sound->bits = 64, true;
  if (strcmp(kind, "alaw") == 0) return sound->pcm = PCM_ALAW, sound->bits = 8, true;
  if (strcmp(kind, "ulaw") == 0) return sound->pcm = PCM_MULAW, sound->bits = 8, true;
  sound->big = false;
  if (strcmp(kind, "sowt") == 0) return sound->bits >= 8 && sound->bits <= 32;
  if (memcmp(b + 18, "23ni", 4) == 0 || strcmp(kind, "23ni") == 0) return sound->bits = 32, true;
  return false;
}

Box *box_aiff(Reader *reader, AzaError *error) {
  Sound sound = {0};
  bool known = false;
  uint64_t start = 0;
  uint64_t bytes = 0;
  uint8_t head[12];
  if (!reader_read(reader, head, 12)) return box_failed(reader, error, "the file ends in its header"), NULL;
  bool compressed = head[11] == 'C';
  while (!known || !start) {
    uint8_t chunk[8];
    if (!reader_read(reader, chunk, 8)) return box_failed(reader, error, "there's no sound in the file"), NULL;
    uint32_t length = aza_be32(chunk + 4);
    uint64_t at = reader_at(reader);
    if (memcmp(chunk, "COMM", 4) == 0) {
      uint8_t format[22] = {0};
      size_t size = length < sizeof format ? length : sizeof format;
      if (!reader_read(reader, format, size)) return box_failed(reader, error, "the file ends in its header"), NULL;
      if (!aiff_format(format, size, compressed, &sound)) return aza_fail(error, AZA_MALFORMED, "this kind of AIFF file can't be played"), NULL;
      known = true;
    } else if (memcmp(chunk, "SSND", 4) == 0 && length >= 8) {
      uint8_t offset[8];
      if (!reader_read(reader, offset, 8)) return box_failed(reader, error, "the file ends in its header"), NULL;
      uint32_t skip = aza_be32(offset);
      if (skip > length - 8) skip = length - 8;
      start = at + 8 + skip;
      bytes = length - 8 - skip;
    }
    reader_seek(reader, at + length + (length & 1));
  }
  return riff_open(reader, sound, start, bytes, error);
}
