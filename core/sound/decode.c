#include <math.h>
#include <stdlib.h>

#include "inside.h"

struct StreamDecoder {
  Reader reader;
  Box *box;
  Codec *codec;
  uint32_t rate;
  bool fresh;     // nothing was read yet: it's at its beginning by itself
  int64_t from;   // the first frame wanted, counted as the file does, with its silence before the song
};

// ---- what it is -----------------------------------------------------------------------------------

typedef Box *(*OpenBox)(Reader *reader, AzaError *error);
typedef struct {
  OpenBox open;
  size_t back;  // how far before what's found there it begins
} Kind;

enum { PROBE_MOST = 1 << 20, RATE_MOST = 1 << 20 };

static bool is_mpeg(const uint8_t *b, size_t length) {
  MpegHeader header;
  MpegHeader next;
  if (!mpeg_header(aza_be32(b), &header) || header.layer != 3) return false;
  return length < header.size + 4 || (mpeg_header(aza_be32(b + header.size), &next) && next.layer == 3);
}

static bool is_adts(const uint8_t *b, size_t length) {
  if ((b[1] & 0xf6) != 0xf0) return false;
  size_t size = (size_t)(b[3] & 3) << 11 | (size_t)b[4] << 3 | b[5] >> 5;
  if (size < 7 || (b[2] >> 2 & 15) > 12) return false;
  return length < size + 2 || (b[size] == 0xff && (b[size + 1] & 0xf6) == 0xf0);
}

// `length` is at least 16.
static Kind kind_of(const uint8_t *b, size_t length) {
  if (memcmp(b, "fLaC", 4) == 0) return (Kind){box_flac, 0};
  if (memcmp(b, "OggS", 4) == 0) return (Kind){box_ogg, 0};
  if (memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0) return (Kind){box_wav, 0};
  if (memcmp(b, "FORM", 4) == 0 && (memcmp(b + 8, "AIFF", 4) == 0 || memcmp(b + 8, "AIFC", 4) == 0)) return (Kind){box_aiff, 0};
  if (memcmp(b, "ftyp", 4) == 0) return (Kind){box_mp4, 4};
  if (b[0] == 0xff && is_adts(b, length)) return (Kind){box_adts, 0};
  if (b[0] == 0xff && is_mpeg(b, length)) return (Kind){box_mpeg, 0};
  return (Kind){0};
}

// Tags before the music, however long: they may have a picture in them, and in that anything.
static bool skip_tag(Reader *reader, const uint8_t *b) {
  if (memcmp(b, "ID3", 3) != 0 || b[3] == 0xff || b[4] == 0xff || (b[6] | b[7] | b[8] | b[9]) & 0x80) return false;
  uint32_t size = (uint32_t)b[6] << 21 | (uint32_t)b[7] << 14 | (uint32_t)b[8] << 7 | b[9];
  reader_skip(reader, 10ull + size + (b[5] & 0x10 ? 10 : 0));
  return true;
}

static Box *find_box(Reader *reader, AzaError *error) {
  uint64_t start = reader_at(reader);
  while (reader_at(reader) - start < PROBE_MOST) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, READER_LOOK / 2, &got);
    if (!b) return aza_failed_with(error, reader->broke), NULL;
    if (got < 16) break;
    if (skip_tag(reader, b)) {
      start = reader_at(reader);
      continue;
    }
    size_t end = got == READER_LOOK / 2 ? got / 2 : got - 15;
    size_t i = 0;
    Kind kind = {0};
    for (; i < end; i++) {
      uint8_t c = b[i];
      if (c != 'f' && c != 'O' && c != 'R' && c != 'F' && c != 0xff) continue;
      kind = kind_of(b + i, got - i);
      if (kind.open) break;
    }
    if (kind.open) {
      reader_seek(reader, reader_at(reader) + i - (i >= kind.back ? kind.back : i));
      return kind.open(reader, error);
    }
    reader->next += end;
  }
  aza_fail(error, AZA_MALFORMED, "it isn't a kind of file that can be played");
  return NULL;
}

static Codec *find_codec(const Sound *sound, AzaError *error) {
  if (sound->rate == 0 || sound->rate > RATE_MOST) return aza_fail(error, AZA_MALFORMED, "nothing plays %u frames a second", sound->rate), NULL;
  switch (sound->codec) {
    case CODEC_PCM: return codec_pcm(sound, error);
    case CODEC_FLAC: return codec_flac(sound, error);
    case CODEC_MP3: return codec_mp3(sound, error);
    case CODEC_VORBIS: return codec_vorbis(sound, error);
    default: return codec_apple(sound, error);
  }
}

// ---- the decoder ----------------------------------------------------------------------------------

StreamDecoder *stream_decoder_open(StreamBytes *bytes, const char *extension, AzaError *error) {
  // What the file begins with says more than its name.
  (void)extension;
  StreamDecoder *decoder = AZA_NEW(StreamDecoder);
  reader_open(&decoder->reader, bytes);
  decoder->box = find_box(&decoder->reader, error);
  if (decoder->box) decoder->codec = find_codec(&decoder->box->sound, error);
  if (!decoder->codec) {
    stream_decoder_close(decoder);
    return NULL;
  }
  decoder->rate = decoder->codec->rate;
  decoder->fresh = true;
  decoder->from = (int64_t)decoder->box->sound.lead;
  return decoder;
}

void stream_decoder_close(StreamDecoder *decoder) {
  if (!decoder) return;
  if (decoder->codec) decoder->codec->close(decoder->codec);
  if (decoder->box) decoder->box->close(decoder->box);
  reader_close(&decoder->reader);
  free(decoder);
}

uint32_t stream_decoder_rate(const StreamDecoder *decoder) {
  return decoder->rate;
}

uint32_t stream_decoder_channels(const StreamDecoder *decoder) {
  return decoder->codec->channels;
}

uint32_t stream_decoder_ms(const StreamDecoder *decoder) {
  Box *box = decoder->box;
  uint64_t total = box->total ? box->total(box) : box->sound.total;
  uint64_t rate = box->sound.rate;
  uint64_t ms = total / rate * 1000 + total % rate * 1000 / rate;
  return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

// Another stream in the same file: what decodes it is made anew.
static bool renew(StreamDecoder *decoder, AzaError *error) {
  decoder->codec->close(decoder->codec);
  decoder->codec = find_codec(&decoder->box->sound, error);
  if (!decoder->codec) {
    decoder->codec = codec_pcm(&(Sound){.rate = decoder->rate, .channels = 1, .bits = 16}, NULL);
    return false;
  }
  decoder->rate = decoder->codec->rate;
  decoder->from = (int64_t)decoder->box->sound.lead;
  return true;
}

bool stream_decoder_seek_frame(StreamDecoder *decoder, uint64_t frame, AzaError *error) {
  Box *box = decoder->box;
  if (frame > INT64_MAX / 4) return aza_fail(error, AZA_FAILED, "that's past the end of the song");
  if (box->part) {
    bool anew = false;
    if (!box->part(box, &frame, &anew, error) || (anew && !renew(decoder, error))) return false;
  }
  const Sound *sound = &box->sound;
  decoder->from = (int64_t)(frame + sound->lead);
  if (decoder->fresh && decoder->from <= sound->warmup) return true;
  decoder->fresh = false;
  int64_t first = decoder->from > sound->warmup ? decoder->from - sound->warmup : 0;
  double per = sound->tick * sound->rate;
  if (!box->seek(box, per == 1 ? first : (int64_t)((double)first / per), error)) return false;
  decoder->codec->reset(decoder->codec);
  return true;
}

bool stream_decoder_seek(StreamDecoder *decoder, uint32_t ms, AzaError *error) {
  return stream_decoder_seek_frame(decoder, (uint64_t)ms * decoder->rate / 1000, error);
}

static int64_t clamp(int64_t n, int64_t most) {
  return n < 0 ? 0 : n > most ? most : n;
}

const float *stream_decoder_next(StreamDecoder *decoder, size_t *frames, AzaError *error) {
  Box *box = decoder->box;
  decoder->fresh = false;
  for (;;) {
    Packet packet;
    switch (box->next(box, &packet, error)) {
      case TOOK: break;
      case ANEW:
        if (!renew(decoder, error)) return NULL;
        continue;
      default: return NULL;
    }
    const Sound *sound = &box->sound;
    int64_t starts = sound->tick * sound->rate == 1 ? packet.at : llround((double)packet.at * sound->tick * sound->rate);
    uint64_t end = sound->end;
    if (end != NO_END && starts >= 0 && (uint64_t)starts >= end) return NULL;
    const float *samples = NULL;
    size_t got = 0;
    // Damage inside a song is left out.
    if (!decoder->codec->decode(decoder->codec, &packet, &samples, &got) || got == 0) continue;
    decoder->rate = decoder->codec->rate;
    int64_t count = (int64_t)got;
    if (packet.frames > got) starts += packet.frames - count;
    // Of these frames, those of the song and after the place asked for.
    int64_t early = clamp(decoder->from - starts, count);
    int64_t late = packet.late;
    if (end != NO_END) late = starts + count - (int64_t)end > late ? starts + count - (int64_t)end : late;
    late = clamp(late, count - early);
    if (early + late == count) continue;
    *frames = (size_t)(count - early - late);
    return samples + (size_t)early * decoder->codec->channels;
  }
}
