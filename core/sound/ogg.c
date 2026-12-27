// Ogg (RFC 3533): pages, the packets in them, and which frames those are. For Vorbis, Opus (RFC 7845) and FLAC.
// A file may be several streams one behind the other; each is a part of it here.
#include <pthread.h>
#include <stdlib.h>

#include "inside.h"

enum { PAGE_HEAD = 27, PAGE_MOST = PAGE_HEAD + 255 + 255 * 255, PACKET_MOST = 1 << 24, NO_SERIAL = -1 };

// ---- pages ----------------------------------------------------------------------------------------

static uint32_t crc_table[8][256];

static void make_table(void) {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t crc = i << 24;
    for (int bit = 0; bit < 8; bit++) crc = crc & 1u << 31 ? crc << 1 ^ 0x04c11db7 : crc << 1;
    crc_table[0][i] = crc;
  }
  for (uint32_t i = 0; i < 256; i++) {
    for (int k = 1; k < 8; k++) crc_table[k][i] = crc_table[k - 1][i] << 8 ^ crc_table[0][crc_table[k - 1][i] >> 24];
  }
}

uint32_t ogg_crc(uint32_t crc, const void *bytes, size_t length) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, make_table);
  const uint32_t(*t)[256] = crc_table;
  const uint8_t *b = bytes;
  for (; length >= 8; length -= 8, b += 8) {
    crc ^= aza_be32(b);
    crc = t[7][crc >> 24] ^ t[6][crc >> 16 & 255] ^ t[5][crc >> 8 & 255] ^ t[4][crc & 255] ^ t[3][b[4]] ^ t[2][b[5]] ^ t[1][b[6]] ^ t[0][b[7]];
  }
  while (length--) crc = crc << 8 ^ t[0][crc >> 24 ^ *b++];
  return crc;
}

typedef struct {
  uint64_t start;  // in the file
  uint64_t end;
  bool goes_on;    // its first packet began on the page before
  bool first;
  bool last;
  int64_t granule;  // the time at its end; -1: no packet ends on it
  int64_t serial;
  uint32_t number;
  uint32_t segments;
  uint8_t *bytes;   // of the whole page
} Page;

static const uint8_t *page_body(const Page *page) {
  return page->bytes + PAGE_HEAD + page->segments;
}

// The next page that's whole. False at the end, or when the file broke.
static bool read_page(Reader *reader, Page *page) {
  for (;;) {
    size_t got = 0;
    const uint8_t *b = reader_look(reader, 4096, &got);
    if (!b || got < PAGE_HEAD) return false;
    const uint8_t *sync = memmem(b, got, "OggS", 4);
    if (!sync) {
      reader->next += got - 3;
      continue;
    }
    reader->next += (size_t)(sync - b);
    page->start = reader_at(reader);
    uint8_t *bytes = page->bytes;
    if (!reader_read(reader, bytes, PAGE_HEAD)) return false;
    page->segments = bytes[26];
    if (bytes[4] != 0 || bytes[5] & 0xf8) {
      reader_seek(reader, page->start + 4);
      continue;
    }
    size_t size = 0;
    bool whole = reader_read(reader, bytes + PAGE_HEAD, page->segments);
    for (uint32_t i = 0; whole && i < page->segments; i++) size += bytes[PAGE_HEAD + i];
    whole = whole && reader_read(reader, bytes + PAGE_HEAD + page->segments, size);
    if (reader_broke(reader)) return false;
    uint32_t said = aza_le32(bytes + 22);
    memset(bytes + 22, 0, 4);
    if (!whole || ogg_crc(0, bytes, PAGE_HEAD + page->segments + size) != said) {
      reader_seek(reader, page->start + 4);
      continue;
    }
    page->goes_on = bytes[5] & 1;
    page->first = bytes[5] & 2;
    page->last = bytes[5] & 4;
    page->granule = (int64_t)aza_le64(bytes + 6);
    page->serial = aza_le32(bytes + 14);
    page->number = aza_le32(bytes + 18);
    page->end = reader_at(reader);
    return true;
  }
}

// ---- a stream -------------------------------------------------------------------------------------

typedef struct {
  AzaStr data;
  int64_t at;
  uint32_t frames;
  uint32_t late;
} Waiting;

typedef struct {
  uint64_t begin;   // of its first page
  uint64_t start;   // of its first page with sound
  uint64_t end;     // of its last page; 0: nobody looked yet
  uint64_t frames;  // up to its end, as it counts; 0: not known
  bool last;        // nothing comes behind it
} Extent;

typedef struct {
  Box box;
  CodecKind codec;
  int64_t serial;
  uint32_t channels;
  uint32_t headers;  // packets still to come before the sound; for FLAC maybe not all of them
  bool ready;
  VorbisInfo vorbis;
  AzaBuf setup;

  Page page;
  Page looking;      // for looking about without losing the page above
  AzaBuf partial;    // of a packet that goes on on the next page
  AzaBuf joined;     // one that did
  Waiting waiting[256];
  uint32_t count;
  uint32_t given;
  uint32_t number;   // of the page before
  bool numbered;
  uint32_t block;    // the size of the last one, for Vorbis
  int64_t time;      // at the end of the page before
  bool timed;
  bool beginning;    // the next page with sound is the stream's first
  Extent extent;
  AZA_LIST(Extent) parts;  // those before this one
} Ogg;

// How long a packet of Opus is, in frames.
static uint32_t opus_frames(AzaStr packet) {
  static const uint16_t FRAMES[32] = {480, 960, 1920, 2880, 480, 960, 1920, 2880, 480, 960, 1920, 2880, 480, 960, 480, 960,
                                      120, 240, 480,  960,  120, 240, 480,  960,  120, 240, 480,  960,  120, 240, 480, 960};
  if (packet.length == 0) return 0;
  uint8_t head = (uint8_t)packet.at[0];
  uint32_t count = (head & 3) == 0 ? 1 : (head & 3) < 3 ? 2 : packet.length > 1 ? packet.at[1] & 63 : 0;
  uint32_t frames = count * FRAMES[head >> 3];
  return frames <= 5760 ? frames : 0;
}

// Its frames; 0 when it isn't sound. `lost`: those of them nobody can hear, since there was no block before.
static uint32_t packet_frames(Ogg *ogg, AzaStr packet, uint32_t *lost) {
  *lost = 0;
  if (ogg->codec == CODEC_OPUS) return opus_frames(packet);
  if (ogg->codec == CODEC_FLAC) {
    FlacHeader header;
    return flac_header(packet, &header) ? header.frames : 0;
  }
  uint32_t block = vorbis_block(&ogg->vorbis, packet);
  if (block == 0) return 0;
  uint32_t before = ogg->block ? ogg->block : block;
  if (ogg->block == 0) *lost = block / 2;
  ogg->block = block;
  return (before + block) / 4;
}

// True when the packet was one of those before the sound.
static bool take_header(Ogg *ogg, AzaStr packet) {
  switch (ogg->codec) {
    case CODEC_OPUS:
      if (ogg->ready) return false;
      ogg->ready = aza_starts(packet, AZA_STR("OpusTags"));
      return true;
    case CODEC_FLAC:
      ogg->ready = packet.length > 0 && (uint8_t)packet.at[0] == 0xff;
      return !ogg->ready;
    default:
      if (packet.length == 0 || !(packet.at[0] & 1)) return !ogg->ready;
      if (!ogg->ready && aza_starts(packet, AZA_STR("\5vorbis"))) {
        aza_add(&ogg->setup, packet);
        ogg->ready = vorbis_modes(packet, &ogg->vorbis);
      }
      return true;
  }
}

static void take_packet(Ogg *ogg, AzaStr packet, uint32_t *lost) {
  if (take_header(ogg, packet)) return;
  uint32_t none = 0;
  uint32_t frames = packet_frames(ogg, packet, &none);
  if (frames == 0) return;
  *lost += none;
  ogg->waiting[ogg->count++] = (Waiting){.data = packet, .frames = frames};
}

// Gives each of the page's packets its time. The page says when it ends; what's before that is counted from
// the page before, or back from the end where there was none.
static void give_times(Ogg *ogg, const Page *page, uint32_t lost) {
  uint64_t all = 0;
  for (uint32_t i = 0; i < ogg->count; i++) all += ogg->waiting[i].frames;
  int64_t end = page->granule;
  int64_t at = ogg->time;
  if (!ogg->timed) {
    at = end - (int64_t)all;
    // The only page: what's too much then is behind the song, not before it.
    if (page->last && ogg->beginning && at < -(int64_t)lost) at = -(int64_t)lost;
  }
  for (uint32_t i = 0; i < ogg->count; i++) {
    Waiting *one = &ogg->waiting[i];
    one->at = at;
    at += one->frames;
    if (at > end) one->late = at - end < one->frames ? (uint32_t)(at - end) : one->frames;
  }
  ogg->time = end;
  ogg->timed = true;
  ogg->beginning = false;
}

static void take_page(Ogg *ogg) {
  const Page *page = &ogg->page;
  ogg->count = 0;
  ogg->given = 0;
  if (page->serial != ogg->serial) return;
  bool gap = ogg->numbered && page->number != ogg->number + 1;
  ogg->number = page->number;
  ogg->numbered = true;
  if (gap) ogg->timed = false;
  if (gap || !page->goes_on) aza_clear(&ogg->partial);
  bool skip = page->goes_on && ogg->partial.length == 0;
  const uint8_t *body = page_body(page);
  uint32_t lost = 0;
  size_t length = 0;
  for (uint32_t i = 0; i < page->segments; i++) {
    uint8_t segment = page->bytes[PAGE_HEAD + i];
    length += segment;
    if (segment == 255) continue;
    AzaStr packet = aza_bytes(body, length);
    body += length;
    length = 0;
    if (skip) {
      skip = false;
      continue;
    }
    if (ogg->partial.length) {
      aza_clear(&ogg->joined);
      aza_add(&ogg->joined, aza_all(&ogg->partial));
      aza_add(&ogg->joined, packet);
      aza_clear(&ogg->partial);
      packet = aza_all(&ogg->joined);
    }
    take_packet(ogg, packet, &lost);
  }
  if (length && !skip && ogg->partial.length + length <= PACKET_MOST) aza_add(&ogg->partial, aza_bytes(body, length));
  if (ogg->count && page->granule >= 0) give_times(ogg, page, lost);
  else ogg->count = 0;
}

static void forget(Ogg *ogg) {
  aza_clear(&ogg->partial);
  ogg->count = 0;
  ogg->given = 0;
  ogg->numbered = false;
  ogg->block = 0;
  ogg->timed = false;
  ogg->beginning = false;
}

// ---- opening one ----------------------------------------------------------------------------------

static bool identify(Ogg *ogg, AzaStr packet) {
  const uint8_t *b = (const uint8_t *)packet.at;
  VorbisInfo info;
  if (vorbis_identity(packet, &info)) {
    ogg->codec = CODEC_VORBIS;
    ogg->vorbis = info;
    ogg->box.sound = (Sound){.rate = info.rate, .channels = info.channels};
  } else if (packet.length >= 19 && aza_starts(packet, AZA_STR("OpusHead")) && b[8] <= 15) {
    ogg->codec = CODEC_OPUS;
    ogg->box.sound = (Sound){.rate = 48000, .channels = b[9], .lead = aza_le16(b + 10), .warmup = 1 << 16};
  } else if (packet.length >= 51 && memcmp(b, "\x7f"
                                              "FLAC",
                                           5) == 0) {
    FlacInfo flac;
    if (!flac_info(aza_from(packet, 17), &flac)) return false;
    ogg->codec = CODEC_FLAC;
    ogg->box.sound = (Sound){.rate = flac.rate, .channels = flac.channels, .bits = flac.bits};
    packet = aza_from(packet, 17);
  } else {
    return false;
  }
  if (ogg->box.sound.channels == 0) return false;
  aza_clear(&ogg->setup);
  aza_add(&ogg->setup, packet);
  return true;
}

// The stream that begins with the page just read, up to its first sound.
static bool open_part(Ogg *ogg) {
  Reader *reader = ogg->box.reader;
  forget(ogg);
  ogg->serial = NO_SERIAL;
  ogg->ready = false;
  ogg->vorbis = (VorbisInfo){0};
  ogg->extent = (Extent){.begin = ogg->page.start};
  // Those side by side, such as a film's, all have their first page before anything else.
  while (ogg->page.first) {
    if ((ogg->serial == NO_SERIAL || ogg->page.serial < ogg->serial) && ogg->page.segments) {
      size_t length = 0;
      for (uint32_t i = 0; i < ogg->page.segments; i++) {
        length += ogg->page.bytes[PAGE_HEAD + i];
        if (ogg->page.bytes[PAGE_HEAD + i] < 255) break;
      }
      if (identify(ogg, aza_bytes(page_body(&ogg->page), length))) ogg->serial = ogg->page.serial;
    }
    if (!read_page(reader, &ogg->page)) return false;
  }
  if (ogg->serial == NO_SERIAL) return false;
  ogg->beginning = true;
  for (;;) {
    take_page(ogg);
    if (ogg->count) break;
    if (!read_page(reader, &ogg->page) || ogg->page.first) return false;
  }
  ogg->extent.start = ogg->page.start;
  Sound *sound = &ogg->box.sound;
  sound->codec = ogg->codec;
  sound->tick = 1.0 / sound->rate;
  sound->end = NO_END;
  sound->setup = aza_all(&ogg->setup);
  return true;
}

// ---- how far it goes ------------------------------------------------------------------------------

// Reads on in `looking`, up to `end`; the last page of this stream is its end.
static bool find_last(Ogg *ogg, uint64_t from, uint64_t end) {
  Page *page = &ogg->looking;
  bool found = false;
  reader_seek(ogg->box.reader, from);
  while (reader_at(ogg->box.reader) < end && read_page(ogg->box.reader, page)) {
    if (page->serial != ogg->serial) {
      if (page->first) break;
      continue;
    }
    ogg->extent.end = page->end;
    if (page->granule >= 0) ogg->extent.frames = (uint64_t)page->granule;
    found = true;
  }
  return found;
}

// Finds out where the stream ends, and when. Costs a look at the file's end, so only when somebody asks.
static void measure(Ogg *ogg) {
  Reader *reader = ogg->box.reader;
  uint64_t length = reader_length(reader);
  if (ogg->extent.end || length == 0) return;
  uint64_t back = reader_at(reader);
  if (!ogg->looking.bytes) ogg->looking.bytes = aza_alloc(PAGE_MOST);
  uint64_t low = ogg->extent.start;
  uint64_t tail = length > low + 2 * PAGE_MOST ? length - 2 * PAGE_MOST : low;
  if (!find_last(ogg, tail, length) && !reader_broke(reader)) {
    // Another stream is behind this one: halves, until where they meet is close.
    uint64_t high = tail;
    while (high - low > PAGE_MOST && !reader_broke(reader)) {
      uint64_t middle = low + (high - low) / 2;
      reader_seek(reader, middle);
      if (read_page(reader, &ogg->looking) && ogg->looking.serial == ogg->serial) low = middle;
      else high = middle;
    }
    find_last(ogg, low, length);
  }
  reader_seek(reader, ogg->extent.end);
  ogg->extent.last = !read_page(reader, &ogg->looking) || !ogg->looking.first;
  reader_seek(reader, back);
}

static uint64_t frames_of(const Ogg *ogg) {
  uint64_t frames = ogg->extent.frames;
  return frames > ogg->box.sound.lead ? frames - ogg->box.sound.lead : 0;
}

static uint64_t ogg_total(Box *box) {
  Ogg *ogg = (Ogg *)box;
  measure(ogg);
  return frames_of(ogg);
}

// ---- reading on -----------------------------------------------------------------------------------

static Took ogg_next(Box *box, Packet *packet, AzaError *error) {
  Ogg *ogg = (Ogg *)box;
  while (ogg->given == ogg->count) {
    if (!read_page(box->reader, &ogg->page)) {
      if (!reader_broke(box->reader)) return ENDED;
      return aza_failed_with(error, box->reader->broke), BROKE;
    }
    if (ogg->page.first) {
      Extent before = ogg->extent;
      if (open_part(ogg)) {
        AZA_PUSH(&ogg->parts, before);
        return ANEW;
      }
      if (!reader_broke(box->reader)) return ENDED;
      return aza_failed_with(error, box->reader->broke), BROKE;
    }
    take_page(ogg);
  }
  const Waiting *one = &ogg->waiting[ogg->given++];
  *packet = (Packet){.at = one->at, .frames = one->frames, .late = one->late, .data = one->data};
  return TOOK;
}

// The last page that ends before `to`, and isn't the stream's last: from the one behind it on, every packet's
// time is known. 0 when there's none.
static uint64_t page_before(Ogg *ogg, int64_t to) {
  Reader *reader = ogg->box.reader;
  if (!ogg->looking.bytes) ogg->looking.bytes = aza_alloc(PAGE_MOST);
  Page *page = &ogg->looking;
  uint64_t best = 0;
  uint64_t low = ogg->extent.start;
  uint64_t high = ogg->extent.end ? ogg->extent.end : UINT64_MAX;
  while (high != UINT64_MAX && high > low && high - low > 2 * PAGE_MOST) {
    uint64_t middle = low + (high - low) / 2;
    reader_seek(reader, middle);
    bool found = false;
    while (!found && reader_at(reader) < high && read_page(reader, page)) found = page->serial == ogg->serial && page->granule >= 0;
    if (reader_broke(reader)) return 0;
    if (found && page->granule <= to && !page->last) {
      best = page->start;
      low = page->end;
    } else {
      high = middle;
    }
  }
  reader_seek(reader, low);
  while (read_page(reader, page)) {
    if (page->serial != ogg->serial) {
      if (page->first) break;
      continue;
    }
    if (page->granule < 0) continue;
    if (page->granule > to || page->last) break;
    best = page->start;
  }
  return best;
}

static bool ogg_seek(Box *box, int64_t to, AzaError *error) {
  Ogg *ogg = (Ogg *)box;
  measure(ogg);
  if (ogg->extent.end && to > (int64_t)ogg->extent.frames) return aza_fail(error, AZA_FAILED, "that's past the end of the song");
  // A block of Vorbis is only whole with the one before it.
  uint64_t start = page_before(ogg, to - (int64_t)ogg->vorbis.longer / 2);
  if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
  forget(ogg);
  ogg->beginning = start == 0;
  reader_seek(box->reader, start ? start : ogg->extent.start);
  return true;
}

// To the stream that has this frame, counted over all of them; it's counted from that one's start after.
static bool ogg_part(Box *box, uint64_t *frame, bool *anew, AzaError *error) {
  Ogg *ogg = (Ogg *)box;
  if (ogg->parts.count) {
    ogg->extent = ogg->parts.items[0];
    ogg->parts.count = 0;
    reader_seek(box->reader, ogg->extent.begin);
    *anew = true;
    if (!read_page(box->reader, &ogg->page) || !open_part(ogg)) return box_failed(box->reader, error, "the file is damaged");
  }
  for (;;) {
    measure(ogg);
    uint64_t frames = frames_of(ogg);
    if (reader_broke(box->reader)) return aza_failed_with(error, box->reader->broke);
    if (ogg->extent.last || ogg->extent.end == 0 || *frame < frames) return true;
    Extent before = ogg->extent;
    uint64_t rate = ogg->box.sound.rate;
    reader_seek(box->reader, before.end);
    if (!read_page(box->reader, &ogg->page) || !ogg->page.first || !open_part(ogg)) return box_failed(box->reader, error, "the file is damaged");
    AZA_PUSH(&ogg->parts, before);
    // Two streams may have two rates: the place is a moment, not a number.
    *frame = (*frame - frames) * ogg->box.sound.rate / rate;
    *anew = true;
  }
}

static void ogg_close(Box *box) {
  Ogg *ogg = (Ogg *)box;
  aza_free(&ogg->setup);
  aza_free(&ogg->partial);
  aza_free(&ogg->joined);
  free(ogg->page.bytes);
  free(ogg->looking.bytes);
  free(ogg->parts.items);
  free(ogg);
}

Box *box_ogg(Reader *reader, AzaError *error) {
  Ogg *ogg = AZA_NEW(Ogg);
  ogg->box = (Box){.next = ogg_next, .seek = ogg_seek, .close = ogg_close, .total = ogg_total, .part = ogg_part, .reader = reader};
  ogg->page.bytes = aza_alloc(PAGE_MOST);
  if (read_page(reader, &ogg->page) && open_part(ogg)) return &ogg->box;
  box_failed(reader, error, "there's no sound in the file that can be played");
  ogg_close(&ogg->box);
  return NULL;
}

// ---- for the tags ---------------------------------------------------------------------------------

bool ogg_headers(Reader *reader, AzaBuf *first, AzaBuf *second) {
  Page page = {.bytes = aza_alloc(PAGE_MOST)};
  AzaBuf *packet = first;
  int64_t serial = NO_SERIAL;
  while (packet && read_page(reader, &page)) {
    if (serial == NO_SERIAL) serial = page.serial;
    if (page.serial != serial) continue;
    const uint8_t *body = page_body(&page);
    for (uint32_t i = 0; packet && i < page.segments; i++) {
      uint8_t segment = page.bytes[PAGE_HEAD + i];
      if (packet->length + segment <= 4 * PACKET_MOST) aza_add(packet, aza_bytes(body, segment));
      body += segment;
      if (segment < 255) packet = packet == first ? second : NULL;
    }
  }
  free(page.bytes);
  return packet == NULL;
}

uint64_t ogg_end(Reader *reader) {
  Page page = {.bytes = aza_alloc(PAGE_MOST)};
  uint64_t length = reader_length(reader);
  uint64_t end = 0;
  reader_seek(reader, length > PAGE_MOST ? length - PAGE_MOST : 0);
  while (read_page(reader, &page)) {
    if (page.granule >= 0) end = (uint64_t)page.granule;
  }
  free(page.bytes);
  return end;
}
