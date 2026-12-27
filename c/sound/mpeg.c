// MP3 files: frames one after the other, with a first one that may say how many there are and what silence the
// encoder put around the song. And ADTS, the same idea for AAC.
#include <stdlib.h>

#include "inside.h"

bool mpeg_header(uint32_t word, MpegHeader *header) {
  static const uint16_t BITRATES[2][3][15] = {
      {{0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
       {0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
       {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}},
      {{0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
       {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
       {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}},
  };
  static const uint16_t RATES[3] = {44100, 48000, 32000};
  uint32_t version = word >> 19 & 3;
  uint32_t layer = word >> 17 & 3;
  uint32_t bitrate = word >> 12 & 15;
  uint32_t rate = word >> 10 & 3;
  if (word >> 21 != 0x7ff || version == 1 || layer == 0 || bitrate == 0 || bitrate == 15 || rate == 3) return false;
  uint32_t half = version == 3 ? 0 : version == 2 ? 1 : 2;
  *header = (MpegHeader){
      .version = version == 3 ? 10 : version == 2 ? 20 : 25,
      .layer = 4 - layer,
      .bitrate = BITRATES[half > 0][3 - layer][bitrate],
      .rate = (uint32_t)RATES[rate] >> half,
      .rate_index = half * 3 + rate,
      .channels = (word >> 6 & 3) == 3 ? 1 : 2,
      .mode = word >> 6 & 3,
      .extension = word >> 4 & 3,
      .crc = !(word >> 16 & 1),
  };
  uint32_t padding = word >> 9 & 1;
  if (header->layer == 1) {
    header->frames = 384;
    header->size = (12000 * header->bitrate / header->rate + padding) * 4;
  } else {
    header->frames = header->layer == 3 && half ? 576 : 1152;
    header->size = header->frames / 8 * 1000 * header->bitrate / header->rate + padding;
  }
  return header->size > 4;
}

// ---- MP3 ------------------------------------------------------------------------------------------

// Before a place, so many are decoded for their bits and their echo to be there.
enum { FRAME_MOST = 4096, BEFORE = 8, DECODER_DELAY = 529 };

typedef struct {
  Box box;
  MpegHeader first;
  uint64_t start;  // of the first frame with sound
  int64_t from;    // its time: before 0 by the encoder's silence
  int64_t at;      // the next one's
  bool astray;     // the last one didn't lead here
  uint8_t frame[FRAME_MOST];
} Mpeg;

static bool like(const MpegHeader *a, const MpegHeader *b) {
  return a->version == b->version && a->layer == b->layer && a->rate == b->rate && a->channels == b->channels;
}

static uint32_t side_size(const MpegHeader *header) {
  if (header->version == 10) return header->channels == 1 ? 17 : 32;
  return header->channels == 1 ? 9 : 17;
}

// Whether another frame like this one follows it, or the file ends with it.
static bool leads_on(Reader *reader, const MpegHeader *header) {
  size_t got = 0;
  const uint8_t *b = reader_look(reader, header->size + 4, &got);
  if (!b || got < header->size) return false;
  MpegHeader next;
  return got < header->size + 4 || (mpeg_header(aza_be32(b + header->size), &next) && like(header, &next));
}

// To the next frame: the one here, if it's like the others and `astray` doesn't say to be careful.
static bool mpeg_sync(Reader *reader, const MpegHeader *wanted, bool astray, MpegHeader *header) {
  for (;; astray = true) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, 4096, &got);
    if (!b || got < 4) return false;
    size_t i = 0;
    for (; i + 4 <= got; i++) {
      const uint8_t *sync = memchr(b + i, 0xff, got - 3 - i);
      if (!sync) {
        i = got - 3;
        break;
      }
      i = (size_t)(sync - b);
      if (mpeg_header(aza_be32(b + i), header) && header->layer == 3 && (!wanted || like(wanted, header))) break;
    }
    bool found = i + 4 <= got;
    reader->next += i;
    if (!found) continue;
    if (!astray && i == 0) return true;
    if (leads_on(reader, header)) return true;
    if (reader_broke(reader)) return false;
    reader->next += 1;
  }
}

// The checksum LAME puts over its part of the first frame.
static uint16_t lame_crc(const uint8_t *b, size_t length) {
  uint32_t crc = 0;
  for (size_t i = 0; i < length; i++) {
    crc ^= b[i];
    for (int bit = 0; bit < 8; bit++) crc = crc & 1 ? crc >> 1 ^ 0xa001 : crc >> 1;
  }
  return (uint16_t)crc;
}

typedef struct {
  bool there;
  bool counted;
  uint32_t count;  // of frames
  uint32_t delay;
  uint32_t padding;
} Note;

static bool quiet(const uint8_t *b, size_t from, size_t to) {
  for (size_t i = from; i < to; i++) {
    if (b[i]) return false;
  }
  return true;
}

static void read_lame(const uint8_t *frame, size_t at, size_t size, const MpegHeader *header, Note *note) {
  if (size < at + 24) return;
  const uint8_t *b = frame + at;
  bool lame = memcmp(b, "LAME", 4) == 0;
  bool known = lame || memcmp(b, "Lavf", 4) == 0 || memcmp(b, "Lavc", 4) == 0;
  if (size >= at + 36 && (header->crc || lame)) {
    uint16_t crc = aza_be16(b + 34);
    if (crc && crc != lame_crc(frame, at + 34)) return;
  }
  if (!known) return;
  uint32_t trim = aza_be32(b + 20) & 0xffffff;
  uint32_t padding = trim & 0xfff;
  // The decoder is late by as much as this itself.
  note->delay = DECODER_DELAY + (trim >> 12);
  note->padding = padding > DECODER_DELAY ? padding - DECODER_DELAY : 0;
}

static Note read_note(const uint8_t *frame, const MpegHeader *header) {
  Note note = {0};
  size_t at = 4 + side_size(header);
  size_t head = header->crc ? 6 : 4;
  size_t size = header->size;
  if (size >= at + 8 && (memcmp(frame + at, "Xing", 4) == 0 || memcmp(frame + at, "Info", 4) == 0) && quiet(frame, head, at)) {
    uint32_t flags = aza_be32(frame + at + 4);
    size_t next = at + 8;
    size_t need = next + (flags & 1 ? 4 : 0) + (flags & 2 ? 4 : 0) + (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
    if (need > size) return note;
    note.there = true;
    note.counted = flags & 1;
    if (note.counted) note.count = aza_be32(frame + next);
    read_lame(frame, need, size, header, &note);
  } else if (size >= 36 + 26 && memcmp(frame + 36, "VBRI", 4) == 0 && aza_be16(frame + 40) == 1 && quiet(frame, head, 36)) {
    note = (Note){.there = true, .counted = true, .count = aza_be32(frame + 50)};
  }
  return note;
}

static Took mpeg_next(Box *box, Packet *packet, AzaError *error) {
  Mpeg *mpeg = (Mpeg *)box;
  for (;;) {
    MpegHeader header;
    uint64_t before = reader_at(box->reader);
    if (!mpeg_sync(box->reader, &mpeg->first, mpeg->astray, &header)) break;
    mpeg->astray = reader_at(box->reader) != before;
    if (!reader_read(box->reader, mpeg->frame, header.size)) break;
    mpeg->astray = false;
    if (read_note(mpeg->frame, &header).there) continue;  // of another song, put behind this one: no sound
    *packet = (Packet){.at = mpeg->at, .frames = header.frames, .data = aza_bytes(mpeg->frame, header.size)};
    mpeg->at += header.frames;
    return TOOK;
  }
  if (!reader_broke(box->reader)) return ENDED;
  return aza_failed_with(error, box->reader->broke), BROKE;
}

static bool mpeg_seek(Box *box, int64_t to, AzaError *error) {
  Mpeg *mpeg = (Mpeg *)box;
  uint32_t frames = mpeg->first.frames;
  if (to < mpeg->at) {
    reader_seek(box->reader, mpeg->start);
    mpeg->at = mpeg->from;
    mpeg->astray = false;
  }
  while (mpeg->at + frames <= to) {
    MpegHeader header;
    if (!mpeg_sync(box->reader, &mpeg->first, mpeg->astray, &header)) {
      if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
      return aza_fail(error, AZA_FAILED, "that's past the end of the song");
    }
    reader_skip(box->reader, header.size);
    mpeg->at += frames;
  }
  return true;
}

static void mpeg_close(Box *box) {
  free(box);
}

// How many frames there are, from the first few.
static uint64_t guess(Reader *reader) {
  uint64_t start = reader_at(reader);
  uint64_t length = reader_length(reader);
  uint64_t bytes = 0;
  uint32_t count = 0;
  while (length > start && count <= 16 && bytes <= READER_ROOM / 4) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, 4, &got);
    MpegHeader header;
    if (!b || got < 4 || !mpeg_header(aza_be32(b), &header)) break;
    bytes += header.size;
    count++;
    reader_skip(reader, header.size);
  }
  reader_seek(reader, start);
  return count ? (uint64_t)((double)(length - start) / ((double)bytes / count)) : 0;
}

Box *box_mpeg(Reader *reader, AzaError *error) {
  Mpeg *mpeg = AZA_NEW(Mpeg);
  mpeg->box = (Box){.next = mpeg_next, .seek = mpeg_seek, .close = mpeg_close, .reader = reader};
  MpegHeader *first = &mpeg->first;
  uint64_t start = 0;
  bool found = mpeg_sync(reader, NULL, true, first);
  if (found) start = reader_at(reader);
  if (!found || !reader_read(reader, mpeg->frame, first->size)) {
    box_failed(reader, error, "there's no sound in the file");
    mpeg_close(&mpeg->box);
    return NULL;
  }
  Note note = read_note(mpeg->frame, first);
  uint64_t total = 0;
  if (!note.there) {
    reader_seek(reader, start);
    total = guess(reader) * first->frames;
  } else if (note.counted) {
    total = (uint64_t)note.count * first->frames;
    uint32_t silence = note.delay + note.padding;
    total = total > silence ? total - silence : 0;
  }
  mpeg->start = reader_at(reader);
  mpeg->from = -(int64_t)note.delay;
  mpeg->at = mpeg->from;
  mpeg->box.sound = (Sound){
      .codec = CODEC_MP3,
      .rate = first->rate,
      .channels = first->channels,
      .tick = 1.0 / first->rate,
      .total = total,
      .end = note.there && note.counted ? total : NO_END,
      .warmup = BEFORE * first->frames,
  };
  return &mpeg->box;
}

// ---- ADTS -----------------------------------------------------------------------------------------

typedef struct {
  uint32_t size;  // of it all
  uint32_t head;
  uint32_t profile;
  uint32_t rate_index;
  uint32_t channels;
} AdtsHeader;

typedef struct {
  Box box;
  AdtsHeader first;
  uint64_t start;
  int64_t at;
  uint8_t setup[2];
  uint8_t frame[1 << 13];
} Adts;

static const uint32_t AAC_RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

static bool adts_header(const uint8_t *b, AdtsHeader *header) {
  if (b[0] != 0xff || (b[1] & 0xf6) != 0xf0) return false;
  *header = (AdtsHeader){
      .size = (uint32_t)(b[3] & 3) << 11 | (uint32_t)b[4] << 3 | b[5] >> 5,
      .head = b[1] & 1 ? 7 : 9,
      .profile = (b[2] >> 6) + 1u,
      .rate_index = b[2] >> 2 & 15,
      .channels = (uint32_t)(b[2] & 1) << 2 | b[3] >> 6,
  };
  return header->size > header->head && header->rate_index < 13 && (b[6] & 3) == 0;
}

static bool adts_like(const AdtsHeader *a, const AdtsHeader *b) {
  return a->profile == b->profile && a->rate_index == b->rate_index && a->channels == b->channels;
}

static bool adts_sync(Reader *reader, const AdtsHeader *wanted, AdtsHeader *header) {
  for (bool here = wanted != NULL;; here = false) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, 1 << 14, &got);
    if (!b || got < 7) return false;
    if (adts_header(b, header) && (!wanted || adts_like(wanted, header))) {
      AdtsHeader next;
      if (here || got < header->size + 7 || (adts_header(b + header->size, &next) && adts_like(header, &next))) return true;
    }
    const uint8_t *sync = memchr(b + 1, 0xff, got - 1);
    reader->next += sync ? (size_t)(sync - b) : got;
  }
}

static Took adts_next(Box *box, Packet *packet, AzaError *error) {
  Adts *adts = (Adts *)box;
  AdtsHeader header;
  if (!adts_sync(box->reader, &adts->first, &header) || !reader_read(box->reader, adts->frame, header.size)) {
    if (!reader_broke(box->reader)) return ENDED;
    return aza_failed_with(error, box->reader->broke), BROKE;
  }
  *packet = (Packet){.at = adts->at, .frames = 1024, .data = aza_bytes(adts->frame + header.head, header.size - header.head)};
  adts->at += 1024;
  return TOOK;
}

static bool adts_seek(Box *box, int64_t to, AzaError *error) {
  Adts *adts = (Adts *)box;
  if (to < adts->at) {
    reader_seek(box->reader, adts->start);
    adts->at = 0;
  }
  while (adts->at + 1024 <= to) {
    AdtsHeader header;
    if (!adts_sync(box->reader, &adts->first, &header)) {
      if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
      return aza_fail(error, AZA_FAILED, "that's past the end of the song");
    }
    reader_skip(box->reader, header.size);
    adts->at += 1024;
  }
  return true;
}

static uint64_t adts_guess(Reader *reader) {
  uint64_t start = reader_at(reader);
  uint64_t length = reader_length(reader);
  uint64_t bytes = 0;
  uint32_t count = 0;
  AdtsHeader header;
  size_t got = 0;
  while (length > start && count < 64) {
    const uint8_t *b = reader_look(reader, 7, &got);
    if (!b || got < 7 || !adts_header(b, &header)) break;
    bytes += header.size;
    count++;
    reader_skip(reader, header.size);
  }
  reader_seek(reader, start);
  return count ? (length - start) * count / bytes * 1024 : 0;
}

Box *box_adts(Reader *reader, AzaError *error) {
  Adts *adts = AZA_NEW(Adts);
  adts->box = (Box){.next = adts_next, .seek = adts_seek, .close = mpeg_close, .reader = reader};
  if (!adts_sync(reader, NULL, &adts->first)) {
    box_failed(reader, error, "there's no sound in the file");
    free(adts);
    return NULL;
  }
  AdtsHeader *first = &adts->first;
  adts->start = reader_at(reader);
  // What MP4 files say of AAC in the same bits.
  aza_put_be16(adts->setup, (uint16_t)(first->profile << 11 | first->rate_index << 7 | first->channels << 3));
  adts->box.sound = (Sound){
      .codec = CODEC_AAC,
      .rate = AAC_RATES[first->rate_index],
      .channels = first->channels == 7 ? 8 : first->channels ? first->channels : 2,
      .tick = 1.0 / AAC_RATES[first->rate_index],
      .total = adts_guess(reader),
      .end = NO_END,
      .warmup = 2048,
      .setup = aza_bytes(adts->setup, 2),
  };
  return &adts->box;
}
