// What the files of this folder say to each other.
#pragma once

#include "sound.h"

// ---- reading --------------------------------------------------------------------------------------

// A `StreamBytes` through a buffer, so that looking a little ahead or back costs nothing and never asks a
// source on the network to start somewhere else.
typedef struct {
  StreamBytes *bytes;
  uint8_t *buf;
  uint64_t first;   // where in the file `buf` begins
  size_t held;
  size_t next;      // in `buf`
  uint64_t theirs;  // where `bytes` stands
  AzaError broke;   // the source's own error: what comes after it is never the end of a song
} Reader;

enum { READER_ROOM = 1 << 16, READER_LOOK = 1 << 15 };

void reader_open(Reader *reader, StreamBytes *bytes);
void reader_close(Reader *reader);
// So many bytes, exactly; false at the end, or when it broke.
bool reader_read(Reader *reader, void *out, size_t length);
// The next bytes without moving past them, `READER_LOOK` at most: fewer only at the end. NULL when it broke.
const uint8_t *reader_look(Reader *reader, size_t want, size_t *got);
bool reader_skip(Reader *reader, uint64_t length);  // past the end is fine, and found out by reading
void reader_seek(Reader *reader, uint64_t to);
uint64_t reader_at(const Reader *reader);
uint64_t reader_length(Reader *reader);  // 0: not known
bool reader_broke(const Reader *reader);

// ---- bits -----------------------------------------------------------------------------------------

// The first bit is the highest of the first byte: FLAC, MPEG. Past the end there are zeros, and `over` says so.
typedef struct {
  const uint8_t *at;
  const uint8_t *end;
  uint64_t held;   // the next bits, from the top
  uint32_t count;  // of them
  bool over;
} Bits;

static inline Bits bits_of(const void *at, size_t length) {
  return (Bits){.at = at, .end = (const uint8_t *)at + length};
}

static inline void bits_fill(Bits *bits) {
  if (__builtin_expect(bits->end - bits->at >= 8, 1)) {
    bits->held |= aza_be64(bits->at) >> bits->count;
    uint32_t bytes = (63 - bits->count) >> 3;
    bits->at += bytes;
    bits->count += bytes * 8;
    return;
  }
  while (bits->count <= 56 && bits->at < bits->end) {
    bits->held |= (uint64_t)*bits->at++ << (56 - bits->count);
    bits->count += 8;
  }
}

static inline void bits_drop(Bits *bits, uint32_t n) {
  if (__builtin_expect(n > bits->count, 0)) {
    bits->over = true;
    bits->held = 0;
    bits->count = 0;
    return;
  }
  bits->held <<= n;
  bits->count -= n;
}

// 32 at most.
static inline uint32_t bits_read(Bits *bits, uint32_t n) {
  if (n == 0) return 0;
  if (bits->count < n) bits_fill(bits);
  uint32_t value = (uint32_t)(bits->held >> (64 - n));
  bits_drop(bits, n);
  return value;
}

// ---- from a file to packets, and from packets to sound ---------------------------------------------

typedef enum { CODEC_PCM, CODEC_FLAC, CODEC_MP3, CODEC_VORBIS, CODEC_AAC, CODEC_ALAC, CODEC_OPUS } CodecKind;

typedef enum { PCM_INT, PCM_UNSIGNED, PCM_FLOAT, PCM_ALAW, PCM_MULAW } PcmKind;

// What a container says is in it.
typedef struct {
  CodecKind codec;
  uint32_t rate;
  uint32_t channels;
  double tick;       // seconds one of the container's own units of time takes
  uint64_t total;    // frames, 0: not known
  uint64_t lead;     // frames of silence before the song, which the container counts
  uint64_t end;      // the first frame after the song, counted from the same place; `NO_END` when it doesn't say
  uint32_t warmup;   // frames before a place that have to be decoded for it to sound as it should
  PcmKind pcm;
  uint32_t bits;
  bool big;          // the high byte comes first
  AzaStr setup;      // the codec's own header; the container's memory
} Sound;
#define NO_END UINT64_MAX

typedef struct {
  int64_t at;       // where its first frame is, in ticks
  uint32_t frames;  // that it's long, silence that's cut off included; 0: as many as come out
  uint32_t late;    // of them, to leave out at its end
  AzaStr data;      // good until the next one
} Packet;

typedef enum {
  TOOK,
  ENDED,
  ANEW,  // another stream begins here: `sound` is another, and its time begins at 0 again
  BROKE,
} Took;

typedef struct Box Box;
struct Box {
  Took (*next)(Box *box, Packet *packet, AzaError *error);
  bool (*seek)(Box *box, int64_t to, AzaError *error);  // so that the next packet has `to` in it or comes before
  void (*close)(Box *box);
  Reader *reader;
  Sound sound;
  // Of a file whose length costs a look at its end; NULL where `sound.total` has it.
  uint64_t (*total)(Box *box);
  // For a file of several streams, one behind the other: goes to the one with this frame, which is counted
  // from its start after. `anew`: `sound` is another now. NULL: there's only one.
  bool (*part)(Box *box, uint64_t *frame, bool *anew, AzaError *error);
};

// Each at the start of what it can read. NULL when it isn't that after all, or with `reader->broke`.
Box *box_flac(Reader *reader, AzaError *error);
Box *box_mpeg(Reader *reader, AzaError *error);
Box *box_adts(Reader *reader, AzaError *error);
Box *box_mp4(Reader *reader, AzaError *error);
Box *box_ogg(Reader *reader, AzaError *error);
Box *box_wav(Reader *reader, AzaError *error);
Box *box_aiff(Reader *reader, AzaError *error);

// Passes on why the source broke, or says that the file isn't as it should be.
bool box_failed(Reader *reader, AzaError *error, const char *why);

// The player's own way back to a place, on the frame, after a source broke.
bool stream_decoder_seek_frame(StreamDecoder *decoder, uint64_t frame, AzaError *error);

typedef struct Codec Codec;
struct Codec {
  // Interleaved samples, good until the next call, and how many frames; those a packet doesn't give (the
  // first after a reset may lack some) are missing at its beginning. False for damage: it's left out.
  bool (*decode)(Codec *codec, const Packet *packet, const float **samples, size_t *frames);
  void (*reset)(Codec *codec);
  void (*close)(Codec *codec);
  uint32_t rate;  // what comes out, where the container said another
  uint32_t channels;
};

Codec *codec_pcm(const Sound *sound, AzaError *error);
Codec *codec_flac(const Sound *sound, AzaError *error);
Codec *codec_mp3(const Sound *sound, AzaError *error);
Codec *codec_vorbis(const Sound *sound, AzaError *error);
Codec *codec_apple(const Sound *sound, AzaError *error);  // AAC, ALAC and Opus, by AudioToolbox

// ---- FLAC, which Ogg and MP4 hold too --------------------------------------------------------------

typedef struct {
  uint32_t rate;
  uint32_t channels;
  uint32_t bits;
  uint32_t most;   // frames in a block
  uint64_t total;  // 0: not known
} FlacInfo;
bool flac_info(AzaStr streaminfo, FlacInfo *info);

typedef struct {
  uint32_t size;      // of the header, in bytes
  uint32_t frames;
  uint32_t rate;      // 0: as the stream's
  uint32_t bits;      // 0: as the stream's
  uint32_t channels;
  uint32_t assignment;  // of the channels
  bool variable;      // `number` counts frames, not blocks
  uint64_t number;
} FlacHeader;
// Checked by its CRC. 16 bytes are always enough.
bool flac_header(AzaStr bytes, FlacHeader *header);

// ---- Ogg pages -------------------------------------------------------------------------------------

uint32_t ogg_crc(uint32_t crc, const void *bytes, size_t length);
// The first two packets of the first stream: what it is, and what is said of it.
bool ogg_headers(Reader *reader, AzaBuf *first, AzaBuf *second);
uint64_t ogg_end(Reader *reader);  // the time at the end of the file's last page; 0: not known

// ---- Vorbis, for the container's count of frames ---------------------------------------------------

typedef struct {
  uint32_t rate;
  uint32_t channels;
  uint32_t shorter;  // the two sizes of a block
  uint32_t longer;
  uint32_t modes;
  uint64_t long_modes;  // a bit for each
} VorbisInfo;
bool vorbis_identity(AzaStr packet, VorbisInfo *info);
bool vorbis_modes(AzaStr setup, VorbisInfo *info);
uint32_t vorbis_block(const VorbisInfo *info, AzaStr packet);  // 0: not a packet of sound

// ---- MPEG audio frames, for the container and the tags -----------------------------------------------

typedef struct {
  uint32_t version;  // 10, 20 or 25
  uint32_t layer;
  uint32_t bitrate;  // kbit/s
  uint32_t rate;
  uint32_t rate_index;  // in the tables of scale factor bands
  uint32_t channels;
  uint32_t mode;     // 0 stereo, 1 joint, 2 dual, 3 mono
  uint32_t extension;
  bool crc;
  uint32_t size;     // of the whole frame
  uint32_t frames;
} MpegHeader;
bool mpeg_header(uint32_t word, MpegHeader *header);

// ---- MP4 -------------------------------------------------------------------------------------------

// The next atom of `rest`, which moves past it: its name and what's in it.
bool mp4_atom(AzaStr *rest, uint32_t *name, AzaStr *body);
AzaStr mp4_find(AzaStr atoms, const char *path);  // "udta.meta"; none if it isn't there
#define ATOM(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
// Frames of silence before the song, and how many are the song's: 0 when it isn't said.
bool mp4_edges(AzaStr moov, uint64_t *lead, uint64_t *count);

// ---- to the device's rate --------------------------------------------------------------------------

// Turns one song after another into frames for the device: stereo, at its rate, at the song's gain. A run of
// songs at one rate goes through one filter, so an album without gaps has none, whatever the device's rate.
typedef struct Tone Tone;
Tone *tone_new(uint32_t to);
void tone_free(Tone *tone);
// What each answers is good until the next call.
// The next song. Answers what's left of the last one, when it can't run on into this.
const float *tone_song(Tone *tone, uint32_t rate, StreamGain gain, size_t *frames);
const float *tone_push(Tone *tone, const float *samples, size_t count, uint32_t channels, size_t *frames);
const float *tone_finish(Tone *tone, size_t *frames);  // the end of the last song
// Frames still inside: what's put in now is heard this many frames after what has come out.
uint64_t tone_behind(const Tone *tone);

// ---- tags -----------------------------------------------------------------------------------------

// Takes the bytes over. `path` only for its ending.
bool read_tags(StreamBytes *bytes, const char *path, AzaArena *arena, StreamTags *tags, AzaError *error);
