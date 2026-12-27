#include <stdlib.h>

#include "inside.h"

typedef struct {
  Codec codec;
  Sound sound;
  float *out;
  size_t room;
  float table[256];  // for what has a byte to a sample
} Pcm;

static float alaw(uint8_t byte) {
  uint8_t b = byte ^ 0x55;
  int32_t value = (b & 0x0f) << 4;
  int32_t segment = (b & 0x70) >> 4;
  if (segment == 0) value += 8;
  else value = (value + 0x108) << (segment - 1);
  return (float)(b & 0x80 ? value : -value) / 32768.0f;
}

static float mulaw(uint8_t byte) {
  uint8_t b = (uint8_t)~byte;
  int32_t value = (((b & 0x0f) << 3) + 0x84) << ((b & 0x70) >> 4);
  return (float)(b & 0x80 ? 0x84 - value : value - 0x84) / 32768.0f;
}

static void make_table(Pcm *pcm) {
  for (int i = 0; i < 256; i++) {
    uint8_t byte = (uint8_t)i;
    switch (pcm->sound.pcm) {
      case PCM_ALAW: pcm->table[i] = alaw(byte); break;
      case PCM_MULAW: pcm->table[i] = mulaw(byte); break;
      case PCM_UNSIGNED: pcm->table[i] = (float)(i - 128) / 128.0f; break;
      default: pcm->table[i] = (float)(int8_t)byte / 128.0f; break;
    }
  }
}

static void from_16(const uint8_t *in, float *out, size_t count, bool big) {
  for (size_t i = 0; i < count; i++) {
    uint16_t n = aza_le16(in + i * 2);
    if (big) n = __builtin_bswap16(n);
    out[i] = (float)(int16_t)n * 0x1p-15f;
  }
}

static void from_24(const uint8_t *in, float *out, size_t count, bool big) {
  for (size_t i = 0; i < count; i++) {
    const uint8_t *b = in + i * 3;
    uint32_t n = big ? (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 : (uint32_t)b[2] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[0] << 8;
    out[i] = (float)(int32_t)n * 0x1p-31f;
  }
}

static void from_32(const uint8_t *in, float *out, size_t count, bool big) {
  for (size_t i = 0; i < count; i++) {
    uint32_t n = big ? aza_be32(in + i * 4) : aza_le32(in + i * 4);
    out[i] = (float)(int32_t)n * 0x1p-31f;
  }
}

static void from_float(const uint8_t *in, float *out, size_t count, bool big) {
  for (size_t i = 0; i < count; i++) {
    uint32_t n = big ? aza_be32(in + i * 4) : aza_le32(in + i * 4);
    memcpy(&out[i], &n, 4);
  }
}

static void from_double(const uint8_t *in, float *out, size_t count, bool big) {
  for (size_t i = 0; i < count; i++) {
    uint64_t n = big ? aza_be64(in + i * 8) : aza_le64(in + i * 8);
    double value;
    memcpy(&value, &n, 8);
    out[i] = (float)value;
  }
}

static bool pcm_decode(Codec *codec, const Packet *packet, const float **samples, size_t *frames) {
  Pcm *pcm = (Pcm *)codec;
  const Sound *sound = &pcm->sound;
  size_t size = sound->bits / 8;
  *frames = packet->data.length / (size * sound->channels);
  size_t count = *frames * sound->channels;
  if (count > pcm->room) {
    pcm->room = count;
    pcm->out = aza_grow(pcm->out, aza_times(count, sizeof(float)));
  }
  const uint8_t *in = (const uint8_t *)packet->data.at;
  if (size == 1) {
    for (size_t i = 0; i < count; i++) pcm->out[i] = pcm->table[in[i]];
  } else if (sound->pcm == PCM_FLOAT) {
    (size == 4 ? from_float : from_double)(in, pcm->out, count, sound->big);
  } else {
    (size == 2 ? from_16 : size == 3 ? from_24 : from_32)(in, pcm->out, count, sound->big);
  }
  *samples = pcm->out;
  return true;
}

static void pcm_reset(Codec *codec) {
  (void)codec;
}

static void pcm_close(Codec *codec) {
  free(((Pcm *)codec)->out);
  free(codec);
}

Codec *codec_pcm(const Sound *sound, AzaError *error) {
  bool wide = sound->pcm == PCM_FLOAT;
  bool narrow = sound->pcm == PCM_ALAW || sound->pcm == PCM_MULAW || sound->pcm == PCM_UNSIGNED;
  bool known = wide ? sound->bits == 32 || sound->bits == 64 : narrow ? sound->bits == 8 : sound->bits % 8 == 0 && sound->bits >= 8 && sound->bits <= 32;
  if (!known || sound->channels == 0) {
    aza_fail(error, AZA_MALFORMED, "samples of %u bits can't be played", sound->bits);
    return NULL;
  }
  Pcm *pcm = AZA_NEW(Pcm);
  pcm->codec = (Codec){pcm_decode, pcm_reset, pcm_close, sound->rate, sound->channels};
  pcm->sound = *sound;
  make_table(pcm);
  return &pcm->codec;
}
