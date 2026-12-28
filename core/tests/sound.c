// From files to frames, and from frames to the device. What's right was asked of the Rust: tests/sound/heard.txt.
#include "tests/test.h"

#include <math.h>

#include "sound/inside.h"
#include "sound/output.h"
#include "sound/queue.h"

// ---- bytes in memory ------------------------------------------------------------------------------

typedef struct {
  StreamBytes bytes;
  AzaStr all;
  size_t at;
  size_t most;     // that a read gives: as they come over a network
  bool measured;   // whether it says how long it is
  uint32_t seeks;
} Memory;

static ptrdiff_t memory_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  (void)error;
  Memory *memory = (Memory *)bytes;
  size_t left = memory->at < memory->all.length ? memory->all.length - memory->at : 0;
  if (length > left) length = left;
  if (length > memory->most) length = memory->most;
  memcpy(out, memory->all.at + (length ? memory->at : 0), length);
  memory->at += length;
  return (ptrdiff_t)length;
}

static bool memory_seek(StreamBytes *bytes, uint64_t to) {
  Memory *memory = (Memory *)bytes;
  memory->seeks++;
  memory->at = to < SIZE_MAX ? (size_t)to : SIZE_MAX;
  return true;
}

static uint64_t memory_length(StreamBytes *bytes) {
  Memory *memory = (Memory *)bytes;
  return memory->measured ? memory->all.length : 0;
}

static void memory_close(StreamBytes *bytes) {
  free(bytes);
}

static StreamBytes *in_memory(AzaStr all, size_t most, bool measured) {
  Memory *memory = AZA_NEW(Memory);
  *memory = (Memory){.bytes = {memory_read, memory_seek, memory_length, memory_close, NULL}, .all = all, .most = most, .measured = measured};
  return &memory->bytes;
}

// ---- decoding -------------------------------------------------------------------------------------

typedef struct {
  float *samples;
  size_t frames;
  uint32_t rate;
  uint32_t channels;
  AzaError error;
} Heard;

enum { FROM_THE_START = -1 };

static Heard hear_bytes(StreamBytes *bytes, int ms, size_t most) {
  Heard heard = {0};
  StreamDecoder *decoder = stream_decoder_open(bytes, "", &heard.error);
  if (!decoder) return heard;
  AzaBuf all = {0};
  bool good = ms == FROM_THE_START || stream_decoder_seek(decoder, (uint32_t)ms, &heard.error);
  size_t frames = 0;
  const float *samples = NULL;
  while (good && heard.frames < most && (samples = stream_decoder_next(decoder, &frames, &heard.error))) {
    // A chained file may go on with other channels; so may a damaged one.
    aza_add(&all, aza_bytes(samples, frames * stream_decoder_channels(decoder) * sizeof(float)));
    heard.frames += frames;
  }
  heard.rate = stream_decoder_rate(decoder);
  heard.channels = stream_decoder_channels(decoder);
  heard.samples = (float *)(void *)all.at;
  stream_decoder_ms(decoder);
  stream_decoder_close(decoder);
  return heard;
}

static Heard hear_file(const char *path, int ms) {
  AzaError error = {0};
  StreamBytes *bytes = stream_open_file(path, &error);
  CHECK(bytes);
  return bytes ? hear_bytes(bytes, ms, SIZE_MAX) : (Heard){0};
}

static uint64_t hash_of(const Heard *heard) {
  const uint8_t *b = (const uint8_t *)heard->samples;
  uint64_t hash = 0xcbf29ce484222325;
  for (size_t i = 0; i < heard->frames * heard->channels * sizeof(float); i++) hash = (hash ^ b[i]) * 0x100000001b3;
  return hash;
}

static AzaBuf list;  // heard.txt

static bool next_line(AzaStr *rest, AzaStr *line) {
  *line = aza_split(rest, AZA_STR("\n"));
  return line->length > 0;
}

static double next_number(AzaStr *line) {
  double value = NAN;
  aza_double(aza_split(line, AZA_STR(" ")), &value);
  return value;
}

static void path_of(char path[256], AzaStr name) {
  snprintf(path, 256, "tests/sound/heard/%.*s", AZA_ARG(name));
}

static void check_heard(AzaStr line) {
  char path[256];
  AzaStr name = aza_split(&line, AZA_STR(" "));
  path_of(path, name);
  Heard heard = hear_file(path, FROM_THE_START);
  uint32_t rate = (uint32_t)next_number(&line);
  uint32_t channels = (uint32_t)next_number(&line);
  size_t frames = (size_t)next_number(&line);
  uint64_t hash = 0;
  aza_from_hex(aza_split(&line, AZA_STR(" ")), &hash, sizeof hash);
  hash = __builtin_bswap64(hash);
  CHECK_INT(heard.error.problem, AZA_OK);
  CHECK_INT(heard.rate, rate);
  CHECK_INT(heard.channels, channels);
  CHECK_INT(heard.frames, frames);
  if (heard.frames != frames || heard.channels != channels) {
    fprintf(stderr, "  in %s\n", path);
    free(heard.samples);
    return;
  }
  if (hash) CHECK(hash_of(&heard) == hash);
  size_t each = frames * channels / 16;
  float off = 0;
  for (size_t i = 0; i < 16; i++) off = fmaxf(off, fabsf(heard.samples[each * i + each / 2] - (float)next_number(&line)));
  CHECK(off < 1e-5f);
  if (off >= 1e-5f) fprintf(stderr, "  %g off in %s\n", (double)off, path);
  free(heard.samples);
}

static void every_kind_of_file_is_what_it_was(void) {
  AzaStr rest = aza_all(&list);
  AzaStr line;
  while (next_line(&rest, &line)) check_heard(line);
}

// The frames are the same as without a seek, from exactly that one on.
static void a_seek_lands_on_the_frame_and_changes_nothing(void) {
  AzaStr rest = aza_all(&list);
  AzaStr line;
  while (next_line(&rest, &line)) {
    char path[256];
    path_of(path, aza_split(&line, AZA_STR(" ")));
    Heard whole = hear_file(path, FROM_THE_START);
    size_t length = whole.frames * 1000 / whole.rate;
    for (size_t part = 0; part < 4; part++) {
      int ms = (int)(length * (part * 2 + 1) / 8);
      Heard heard = hear_file(path, ms);
      size_t from = (size_t)ms * whole.rate / 1000;
      CHECK_INT(heard.frames, whole.frames - from);
      float off = 0;
      for (size_t i = 0; heard.frames == whole.frames - from && i < heard.frames * whole.channels; i++) {
        off = fmaxf(off, fabsf(heard.samples[i] - whole.samples[from * whole.channels + i]));
      }
      CHECK(off == 0);
      if (off != 0) fprintf(stderr, "  %g off in %s from %d ms\n", (double)off, path, ms);
      free(heard.samples);
    }
    free(whole.samples);
  }
}

// A few bytes at a time, and nobody knows how many there'll be.
static void a_file_still_arriving_sounds_the_same(void) {
  AzaStr rest = aza_all(&list);
  AzaStr line;
  while (next_line(&rest, &line)) {
    char path[256];
    path_of(path, aza_split(&line, AZA_STR(" ")));
    AzaBuf file = {0};
    CHECK(aza_read_file(&file, path, NULL));
    Heard whole = hear_bytes(in_memory(aza_all(&file), SIZE_MAX, true), FROM_THE_START, SIZE_MAX);
    Heard slow = hear_bytes(in_memory(aza_all(&file), 61, false), FROM_THE_START, SIZE_MAX);
    Heard jumped = hear_bytes(in_memory(aza_all(&file), 4096, false), 10, SIZE_MAX);
    CHECK_INT(slow.frames, whole.frames);
    if (slow.frames == whole.frames) CHECK(hash_of(&slow) == hash_of(&whole));
    CHECK_INT(jumped.frames, whole.frames - whole.rate / 100);
    free(whole.samples);
    free(slow.samples);
    free(jumped.samples);
    aza_free(&file);
  }
}

// Of 32 bits the difference of two channels has 33.
static void flac_of_32_bits_is_whole(void) {
  Heard heard = hear_file("tests/sound/32.flac", FROM_THE_START);
  AzaBuf raw = {0};
  CHECK(aza_read_file(&raw, "tests/sound/32.raw", NULL));
  CHECK_INT(heard.frames * heard.channels * sizeof(float), raw.length);
  if (heard.frames * heard.channels * sizeof(float) == raw.length) CHECK(memcmp(heard.samples, raw.at, raw.length) == 0);
  aza_free(&raw);
  free(heard.samples);
}

static void streams_one_behind_the_other_all_play(void) {
  Heard heard = hear_file("tests/sound/chained.ogg", FROM_THE_START);
  CHECK_INT(heard.frames, 17640 + 3200);
  CHECK_INT(heard.rate, 8000);
  free(heard.samples);
  // Half a second in is a tenth into the second one.
  heard = hear_file("tests/sound/chained.ogg", 500);
  CHECK_INT(heard.rate, 8000);
  CHECK_INT(heard.frames, 3200 - 800);
  free(heard.samples);
}

// The recording of tests/library/Gapless, cut at odd places: played one after another it's whole again.
static float wave(size_t i, uint32_t rate) {
  double t = (double)i / rate * 2 * M_PI;
  return (float)(0.3 * sin(443 * t) + 0.2 * sin(997 * t + 0.5));
}

static void three_songs_of_one_recording_are_the_recording_again(void) {
  static const char *const FORMATS[8][2] = {{"flac", "flac"}, {"alac", "m4a"}, {"wav", "wav"}, {"aiff", "aiff"}, {"mp3", "mp3"}, {"aac", "m4a"}, {"ogg", "ogg"}, {"opus", "opus"}};
  for (int f = 0; f < 8; f++) {
    uint32_t rate = f == 7 ? 48000 : 44100;
    size_t cuts[4] = {0, 32003, 60001, 2 * rate};
    for (int n = 0; n < 3; n++) {
      char path[256];
      snprintf(path, sizeof path, "../tests/library/Gapless/%s%d.%s", FORMATS[f][0], n + 1, FORMATS[f][1]);
      Heard heard = hear_file(path, FROM_THE_START);
      // This file's last page says one frame less than there were.
      size_t whole = cuts[n + 1] - cuts[n] - (f == 6 && n == 1);
      CHECK_INT(heard.frames, whole);
      float most = 0;
      for (size_t i = 0; heard.frames == whole && i < 256; i++) {
        most = fmaxf(most, fabsf(heard.samples[i * 2] - wave(cuts[n] + i, rate)));
        most = fmaxf(most, fabsf(heard.samples[(whole - 1 - i) * 2] - wave(cuts[n] + whole - 1 - i, rate)));
      }
      CHECK(most <= (f < 4 ? 1.0f / 32000 : 0.06f));
      free(heard.samples);
    }
  }
}

static void add_atom(AzaBuf *buf, const char *name, AzaStr a, AzaStr b, AzaStr c) {
  uint8_t head[8];
  aza_put_be32(head, (uint32_t)(8 + a.length + b.length + c.length));
  memcpy(head + 4, name, 4);
  aza_add(buf, aza_bytes(head, 8));
  aza_add(buf, a);
  aza_add(buf, b);
  aza_add(buf, c);
}

static void itunes_note_is_exact(void) {
  static const AzaStr ZERO = {"\0\0\0\0", 4};
  static const AzaStr KIND = {"\0\0\0\1\0\0\0\0", 8};
  AzaBuf b[6] = {0};
  add_atom(&b[0], "mean", ZERO, AZA_STR("com.apple.iTunes"), AZA_NONE);
  add_atom(&b[0], "name", ZERO, AZA_STR("iTunSMPB"), AZA_NONE);
  add_atom(&b[0], "data", KIND, AZA_STR(" 00000000 00000840 000001CA 00000000003F31F6 00000000"), AZA_NONE);
  add_atom(&b[1], "----", aza_all(&b[0]), AZA_NONE, AZA_NONE);
  add_atom(&b[2], "ilst", aza_all(&b[1]), AZA_NONE, AZA_NONE);
  add_atom(&b[3], "meta", ZERO, aza_all(&b[2]), AZA_NONE);
  add_atom(&b[4], "udta", aza_all(&b[3]), AZA_NONE, AZA_NONE);
  uint64_t lead = 0;
  uint64_t count = 0;
  CHECK(mp4_edges(aza_all(&b[4]), &lead, &count));
  CHECK_INT(lead, 0x840);
  CHECK_INT(count, 0x3f31f6);
  static const char JUNK[64] = {[0] = 1};
  for (size_t i = 0; i <= 64; i++) CHECK(!mp4_edges(aza_bytes(JUNK, i), &lead, &count));
  for (int i = 0; i < 6; i++) aza_free(&b[i]);
}

// ---- whatever the bytes ---------------------------------------------------------------------------

static uint64_t seed = 0x9e3779b97f4a7c15;

static uint64_t some(uint64_t end) {
  seed ^= seed << 13;
  seed ^= seed >> 7;
  seed ^= seed << 17;
  return seed % end;
}

static void damage(AzaBuf *file) {
  for (uint64_t n = some(16) + 1; n-- > 0 && file->length > 16;) {
    // The start is where most of what can go wrong is.
    size_t at = some(2) ? some(file->length) : some(file->length < 512 ? file->length : 512);
    switch (some(6)) {
      case 0: file->length = at + 1; break;
      case 1: memset(file->at + at, some(2) ? 0xff : 0, some(file->length - at < 16 ? file->length - at : 16)); break;
      case 2: {
        size_t from = some(file->length);
        size_t most = file->length - (from > at ? from : at);
        memmove(file->at + at, file->at + from, some(most + 1));
        break;
      }
      default: file->at[at] = (char)some(256); break;
    }
  }
}

// Pages whose checksum is wrong are left out: with it right, what's damaged gets as far as the decoder.
static void mend_pages(AzaBuf *file) {
  for (size_t at = 0; at + 27 <= file->length;) {
    char *page = memmem(file->at + at, file->length - at, "OggS", 4);
    if (!page || page + 27 > file->at + file->length) return;
    at = (size_t)(page - file->at);
    size_t size = 27 + (uint8_t)page[26];
    for (size_t i = 27; i < 27u + (uint8_t)page[26] && at + i < file->length; i++) size += (uint8_t)page[i];
    if (at + size > file->length) return;
    aza_put_le32(page + 22, 0);
    aza_put_le32(page + 22, ogg_crc(0, page, size));
    at += size;
  }
}

static void no_bytes_make_it_crash(void) {
  AzaStr rest = aza_all(&list);
  AzaStr line;
  while (next_line(&rest, &line)) {
    char path[256];
    path_of(path, aza_split(&line, AZA_STR(" ")));
    AzaBuf file = {0};
    AzaBuf bad = {0};
    CHECK(aza_read_file(&file, path, NULL));
    for (int i = 0; i < 24; i++) {
      aza_clear(&bad);
      aza_add(&bad, aza_all(&file));
      damage(&bad);
      if (some(8)) mend_pages(&bad);
      Heard heard = hear_bytes(in_memory(aza_all(&bad), some(2) ? SIZE_MAX : 777, some(4)), some(2) ? FROM_THE_START : (int)some(500), 1 << 16);
      free(heard.samples);
    }
    aza_free(&file);
    aza_free(&bad);
  }
  for (int i = 0; i < 512; i++) {
    AzaBuf noise = {0};
    static const char *const STARTS[] = {"", "OggS", "fLaC", "RIFF\1\1\1\1WAVE", "\0\0\0\30ftyp", "FORM\1\1\1\1AIFF", "\xff\xfb\x90\x64", "ID3\4", "\xff\xf1\x50\x80"};
    aza_add_text(&noise, STARTS[some(9)]);
    for (uint64_t n = some(4096); n-- > 0;) aza_add_byte(&noise, (uint8_t)some(256));
    free(hear_bytes(in_memory(aza_all(&noise), SIZE_MAX, true), FROM_THE_START, 1 << 16).samples);
    aza_free(&noise);
  }
}

// ---- tone -----------------------------------------------------------------------------------------

typedef AZA_LIST(float) Samples;

static void add_samples(Samples *all, const float *samples, size_t frames) {
  for (size_t i = 0; i < frames * 2; i++) AZA_PUSH(all, samples[i]);
}

static void add_wave(Samples *all, size_t from, size_t frames, double hz, double rate) {
  for (size_t i = from; i < from + frames; i++) {
    float s = (float)(0.5 * sin((double)i * hz * 2 * M_PI / rate));
    AZA_PUSH(all, s);
    AZA_PUSH(all, s);
  }
}

static void push_all(Tone *tone, const float *samples, size_t frames, size_t each, Samples *out) {
  size_t count = 0;
  for (size_t at = 0; at < frames; at += each) {
    const float *some_out = tone_push(tone, samples + at * 2, frames - at < each ? frames - at : each, 2, &count);
    add_samples(out, some_out, count);
  }
}

static void at_the_devices_rate_nothing_is_touched(void) {
  Samples in = {0};
  Samples out = {0};
  add_wave(&in, 0, 5000, 440, 48000);
  Tone *tone = tone_new(48000);
  size_t count = 0;
  tone_song(tone, 48000, stream_gain_none, &count);
  push_all(tone, in.items, 5000, 5000, &out);
  CHECK_INT(out.count, in.count);
  CHECK(memcmp(in.items, out.items, in.count * sizeof(float)) == 0);
  tone_finish(tone, &count);
  CHECK_INT(count, 0);
  tone_free(tone);
  free(in.items);
  free(out.items);
}

static void two_songs_of_one_recording_join_without_a_seam_at_another_rate(void) {
  Samples in = {0};
  Samples out = {0};
  Samples whole = {0};
  add_wave(&in, 0, 88200, 997, 44100);
  Tone *tone = tone_new(48000);
  size_t count = 0;
  tone_song(tone, 44100, stream_gain_none, &count);
  push_all(tone, in.items, 35001, 1152, &out);
  tone_song(tone, 44100, stream_gain_none, &count);
  CHECK_INT(count, 0);
  CHECK_INT(out.count / 2 + tone_behind(tone), llround(35001 * 48.0 / 44.1));
  push_all(tone, in.items + 35001 * 2, 88200 - 35001, 1152, &out);
  const float *rest = tone_finish(tone, &count);
  add_samples(&out, rest, count);
  CHECK_INT(out.count / 2, 96000);
  // Cut or not, it's the same to the bit.
  tone_song(tone, 44100, stream_gain_none, &count);
  push_all(tone, in.items, 88200, 88200, &whole);
  rest = tone_finish(tone, &count);
  add_samples(&whole, rest, count);
  CHECK_INT(whole.count, out.count);
  CHECK(memcmp(whole.items, out.items, out.count * sizeof(float)) == 0);
  // And the tone it should be, each frame at its place: better than 130 dB.
  double noise = 0;
  for (size_t i = 2048; i < 94000; i++) noise += pow(out.items[i * 2] - 0.5 * sin((double)i * 997 * 2 * M_PI / 48000), 2);
  CHECK(10 * log10(0.125 / (noise / 91952)) > 130);
  tone_free(tone);
  free(in.items);
  free(out.items);
  free(whole.items);
}

// How loud a tone comes out of 96 kHz at 44.1, in decibels.
static double loud_at(double hz) {
  Samples in = {0};
  Samples out = {0};
  add_wave(&in, 0, 48000, hz, 96000);
  Tone *tone = tone_new(44100);
  size_t count = 0;
  tone_song(tone, 96000, stream_gain_none, &count);
  push_all(tone, in.items, 48000, 4096, &out);
  double sum = 1e-30;
  for (size_t i = 4410; i < 13230; i++) sum += (double)out.items[i * 2] * out.items[i * 2];
  tone_free(tone);
  free(in.items);
  free(out.items);
  return 10 * log10(sum / 8820 / 0.125);
}

static void what_can_be_heard_passes_and_what_would_fold_back_doesnt(void) {
  CHECK(fabs(loud_at(1000)) < 0.001);
  CHECK(fabs(loud_at(20000)) < 0.001);
  CHECK(fabs(loud_at(21500)) < 0.01);
  CHECK(loud_at(22100) < -130);
  CHECK(loud_at(26000) < -130);
  CHECK(loud_at(43000) < -130);
}

static void a_change_of_rate_ends_the_old_song_whole(void) {
  static const uint32_t RATES[] = {8000, 11025, 22050, 32000, 44100, 88200, 96000, 192000, 44099, 1};
  for (size_t i = 0; i < sizeof RATES / sizeof RATES[0]; i++) {
    Samples in = {0};
    Samples out = {0};
    size_t frames = RATES[i] / 4 + 1;
    add_wave(&in, 0, frames, 300, RATES[i]);
    Tone *tone = tone_new(48000);
    size_t count = 0;
    tone_song(tone, RATES[i], stream_gain_none, &count);
    push_all(tone, in.items, frames, 1000, &out);
    const float *rest = tone_song(tone, 96001, stream_gain_none, &count);
    add_samples(&out, rest, count);
    CHECK_INT(out.count / 2, llround((double)frames * 48000 / RATES[i]));
    tone_free(tone);
    free(in.items);
    free(out.items);
  }
}

static void gain_never_clips_and_spotifys_limiter_only_works_when_it_must(void) {
  CHECK(stream_gain_replay(NAN, 1).factor == 1);
  CHECK(fabsf(stream_gain_replay(-6, NAN).factor - 0.501f) < 1e-3f);
  CHECK(stream_gain_replay(12, 0.8f).factor == 1.25f);
  CHECK(!stream_gain_spotify(-8, 1).limited);
  StreamGain loud = stream_gain_spotify(6, 0.9f);
  CHECK(loud.limited);
  Tone *tone = tone_new(44100);
  size_t count = 0;
  tone_song(tone, 44100, loud, &count);
  float in[44100 * 2];
  for (size_t i = 0; i < 88200; i++) in[i] = 0.9f;
  const float *out = tone_push(tone, in, 44100, 2, &count);
  bool held = count == 44100;
  for (size_t i = 8820; i < 88200; i++) held = held && fabsf(out[i]) <= 0.81f;
  CHECK(held);  // under -2 dB
  // To the sample what it was: `tone` of the oracle with this wave.
  tone_song(tone, 44100, stream_gain_spotify(14, 0.7f), &count);
  for (size_t i = 0; i < 88200; i++) in[i] = (float)((int)(i * 7919 % 65536) - 32768) / 65536.0f;
  out = tone_push(tone, in, 44100, 2, &count);
  CHECK_INT(hash_of(&(Heard){.samples = (float *)out, .frames = count, .channels = 2}), 0x686cd2b8114f6633);
  tone_free(tone);
}

static void mono_and_surround_become_stereo(void) {
  Tone *tone = tone_new(48000);
  size_t count = 0;
  tone_song(tone, 48000, stream_gain_none, &count);
  const float *out = tone_push(tone, (float[]){0.5f, -0.5f}, 2, 1, &count);
  CHECK_INT(count, 2);
  CHECK(out[0] == 0.5f && out[1] == 0.5f && out[2] == -0.5f && out[3] == -0.5f);
  out = tone_push(tone, (float[]){1, 1, 1, 1, 1, 1}, 1, 6, &count);
  CHECK(fabsf(out[0] - 1) < 1e-6f && out[0] == out[1]);
  out = tone_push(tone, (float[]){0, 0, 1, 0, 0, 0}, 1, 6, &count);
  CHECK(out[0] > 0.28f && out[0] == out[1]);  // a voice in the centre isn't lost
  for (uint32_t channels = 3; channels <= 8; channels++) {
    float f[8] = {1, 0, 0, 0, 0, 0, 0, 0};
    out = tone_push(tone, f, 1, channels, &count);
    CHECK(out[0] > 0.4f && out[1] == 0);
  }
  tone_free(tone);
}

// ---- output ---------------------------------------------------------------------------------------

static void full(Output *output, float value, size_t frames) {
  float *samples = AZA_ARRAY(float, frames * 2);
  for (size_t i = 0; i < frames * 2; i++) samples[i] = value;
  CHECK(output_write(output, samples, frames, output_generation(output), NULL, NULL));
  free(samples);
}

static void take(Output *output, Samples *all, uint32_t frames) {
  float left[16384];
  float right[16384];
  output_render(output, left, right, frames);
  CHECK(memcmp(left, right, frames * sizeof(float)) == 0);
  for (uint32_t i = 0; i < frames; i++) AZA_PUSH(all, left[i]);
}

static bool all_are(const Samples *all, size_t from, size_t to, float value) {
  for (size_t i = from; i < to; i++) {
    if (all->items[i] != value) return false;
  }
  return true;
}

static void samples_come_out_as_they_went_in(void) {
  Output output;
  output_open(&output);
  float stereo[8192];
  for (int i = 0; i < 4096; i++) stereo[2 * i] = stereo[2 * i + 1] = sinf((float)i * 0.37f);
  full(&output, 0, 512);
  output_write(&output, stereo, 4096, 0, NULL, NULL);
  output_set_playing(&output, true);
  output_watch(&output, true);
  Samples all = {0};
  take(&output, &all, 512);  // the fade in
  take(&output, &all, 4096);
  bool same = true;
  for (int i = 0; i < 4096; i++) same = same && all.items[512 + i] == stereo[2 * i];
  CHECK(same);
  // And whoever looks sees it, once it had the time to be heard.
  aza_sleep(NULL, 128);
  float heard[1024];
  output_heard(&output, heard, 1024);
  same = true;
  for (int i = 0; i < 1024; i++) same = same && heard[i] == stereo[2 * (4096 - 1024 + i)];
  CHECK(same);
  free(all.items);
  output_close(&output);
}

static void nothing_clicks_when_pausing_jumping_or_turning_it_down(void) {
  Output output;
  output_open(&output);
  full(&output, 1, 65536);
  output_set_playing(&output, true);
  Samples all = {0};
  take(&output, &all, 1000);
  output_set_playing(&output, false);
  take(&output, &all, 1000);
  uint64_t paused_at = output_played(&output);
  Samples silence = {0};
  take(&output, &silence, 1000);
  CHECK(all_are(&silence, 0, 1000, 0));
  CHECK_INT(output_played(&output), paused_at);
  output_set_playing(&output, true);
  take(&output, &all, 2000);
  output_set_volume(&output, 0.25f);
  take(&output, &all, 2000);
  CHECK(all.items[all.count - 1] == 0.25f);
  output_flush(&output);
  full(&output, 1, 4096);
  take(&output, &all, 2000);
  float steepest = 0;
  for (size_t i = 1; i < all.count; i++) steepest = fmaxf(steepest, fabsf(all.items[i] - all.items[i - 1]));
  CHECK(steepest < 1.0f / 500);
  free(all.items);
  free(silence.items);
  output_close(&output);
}

static void a_jump_throws_away_what_was_buffered_and_who_was_writing(void) {
  Output output;
  output_open(&output);
  Samples all = {0};
  full(&output, 0.5f, 10000);
  output_set_playing(&output, true);
  take(&output, &all, 2000);
  uint64_t generation = output_flush(&output);
  float some_samples[64] = {0};
  CHECK(!output_write(&output, some_samples, 32, generation - 1, NULL, NULL));
  CHECK_INT(output_written(&output), 10000);
  CHECK_INT(output_pending(&output), 0);
  full(&output, -0.5f, 4000);
  CHECK_INT(output_pending(&output), 4000);
  all.count = 0;
  take(&output, &all, 3000);
  bool good = true;
  for (int i = 0; i < 500; i++) good = good && all.items[i] >= 0;
  for (int i = 600; i < 3000; i++) good = good && all.items[i] <= 0;
  CHECK(good && all.items[2999] == -0.5f);
  free(all.items);
  output_close(&output);
}

static void a_song_that_is_no_longer_next_is_left_out_on_the_frame(void) {
  Output output;
  output_open(&output);
  Samples all = {0};
  full(&output, 0.25f, 5000);
  full(&output, 0.5f, 5000);  // was next
  output_set_playing(&output, true);
  take(&output, &all, 1000);
  output_cut_from(&output, 5000);
  full(&output, 0.75f, 5000);  // is now
  CHECK_INT(output_pending(&output), 9000);
  all.count = 0;
  take(&output, &all, 9000);
  CHECK(all_are(&all, 0, 4000, 0.25f));
  CHECK(all_are(&all, 4000, 9000, 0.75f));
  // Twice before it got there.
  full(&output, 0.1f, 100);
  uint64_t at = output_written(&output);
  full(&output, 0.2f, 100);
  output_cut_from(&output, at);
  full(&output, 0.3f, 100);
  output_cut_from(&output, at);
  full(&output, 0.4f, 100);
  all.count = 0;
  take(&output, &all, 200);
  CHECK(all_are(&all, 0, 100, 0.1f));
  CHECK(all_are(&all, 100, 200, 0.4f));
  CHECK_INT(output_pending(&output), 0);
  free(all.items);
  output_close(&output);
}

static void silence_is_counted_only_while_more_should_come(void) {
  Output output;
  output_open(&output);
  Samples all = {0};
  output_set_playing(&output, true);
  output_set_complete(&output, false);
  take(&output, &all, 100);
  CHECK_INT(output.missed, 100);
  output_set_complete(&output, true);
  take(&output, &all, 100);
  output_set_playing(&output, false);
  take(&output, &all, 100);
  CHECK_INT(output.missed, 100);
  free(all.items);
  output_close(&output);
}

typedef struct {
  Output *output;
  _Atomic int rests;
  bool wrote;
} Writing;

static void rested(void *context) {
  atomic_fetch_add(&((Writing *)context)->rests, 1);
}

static void write_more(void *context) {
  Writing *writing = context;
  float samples[2048] = {0};
  writing->wrote = output_write(writing->output, samples, 1024, 0, rested, writing);
}

static void a_full_ring_sleeps_until_half_and_a_paused_one_until_told(void) {
  Output output;
  output_open(&output);
  enum { FULL = 48 * AHEAD_MS * 2 };
  full(&output, 0.1f, FULL);
  Writing writing = {.output = &output};
  AzaThread *thread = aza_thread_new("writer", AZA_QUICK, write_more, &writing);
  aza_sleep(NULL, 64);
  CHECK_INT(atomic_load(&writing.rests), 0);  // paused: asleep for good
  output_set_playing(&output, true);
  Samples all = {0};
  for (int i = 0; i < FULL / 2 / 4096 + 1; i++) take(&output, &all, 4096);
  output_wake(&output);
  aza_thread_join(thread);
  CHECK(writing.wrote);
  CHECK_INT(atomic_load(&writing.rests), 1);
  free(all.items);
  output_close(&output);
}

// ---- the queue ------------------------------------------------------------------------------------

static const StreamTrack *letter(char c) {
  char id[2] = {c, 0};
  return stream_track_copy(&(StreamTrack){.id = stream_id(id), .title = id, .artist = "", .album = "", .quality = "", .duration_ms = 1000});
}

static Made letters(const char *text, size_t start, bool shuffle) {
  const StreamTrack *tracks[32];
  size_t count = strlen(text);
  for (size_t i = 0; i < count; i++) tracks[i] = letter(text[i]);
  Made made = made_of(tracks, count, start, "From", 0, shuffle);
  for (size_t i = 0; i < count; i++) aza_snap_drop(tracks[i]);
  return made;
}

static Queue queue_of(const char *text) {
  Queue queue;
  queue_open(&queue);
  Made made = letters(text, 0, false);
  queue_set(&queue, &made);
  return queue;
}

static const char *order_of(const Queue *queue) {
  static char text[64];
  size_t i = 0;
  for (; i < queue->songs->count; i++) text[i] = queue->songs->items[i].track->title[0];
  text[i] = 0;
  return text;
}
#define CHECK_ORDER(queue, want) CHECK_STR(aza_str(order_of(queue)), want)

static uint64_t key_of(const Queue *queue, char c) {
  for (size_t i = 0; i < queue->songs->count; i++) {
    if (queue->songs->items[i].track->title[0] == c) return queue->songs->items[i].key;
  }
  return 0;
}

static void check_shown(Queue *queue, uint32_t added, uint32_t rest) {
  Reading reading = queue_read(queue);
  const StreamQueue *shown = make_shown(&reading, queue->title);
  queue_read_done(queue, &reading);
  CHECK_INT(shown->up_next_count, added);
  CHECK_INT(shown->context_count, rest);
  CHECK_STR(aza_str(shown->context_title), "From");
  aza_snap_drop(shown);
}

static void added_songs_sit_between_this_song_and_the_rest(void) {
  Queue queue = queue_of("abc");
  Made made = letters("x", 0, false);
  queue_play_later(&queue, &made);
  made = letters("nm", 0, false);
  queue_play_next(&queue, &made);
  made = letters("y", 0, false);
  queue_play_later(&queue, &made);
  CHECK_ORDER(&queue, "anmxybc");
  check_shown(&queue, 4, 2);
  queue_clear_added(&queue);
  CHECK_ORDER(&queue, "abc");
  queue_close(&queue);
}

static void moving_a_song_keeps_the_groups_whole(void) {
  Queue queue = queue_of("abcd");
  Made made = letters("nm", 0, false);
  queue_play_next(&queue, &made);
  // From the album in among the added.
  queue_move(&queue, key_of(&queue, 'c'), key_of(&queue, 'm'));
  CHECK_ORDER(&queue, "ancmbd");
  check_shown(&queue, 3, 2);
  // And an added one out to the end.
  queue_move(&queue, key_of(&queue, 'n'), 0);
  CHECK_ORDER(&queue, "acmbdn");
  check_shown(&queue, 2, 3);
  // What played already stays.
  queue_move(&queue, key_of(&queue, 'a'), 0);
  CHECK_ORDER(&queue, "acmbdn");
  queue_close(&queue);
}

static void shuffle_starts_with_the_song_picked_and_goes_back_in_order(void) {
  Queue queue;
  queue_open(&queue);
  Made made = letters("abcdef", 2, true);
  queue_set(&queue, &made);
  CHECK_INT(queue.current, 0);
  CHECK_INT(queue.songs->count, 6);
  CHECK(order_of(&queue)[0] == 'c');
  queue_set_shuffle(&queue, false);
  CHECK_ORDER(&queue, "cdef");
  queue_close(&queue);
}

static void repeat_is_this_song_and_next_still_goes_on(void) {
  Queue queue = queue_of("ab");
  queue.repeat = true;
  CHECK_INT(queue_after(&queue, 0), 0);
  CHECK_INT(queue_skip(&queue), 1);
  queue.current = 1;
  CHECK_INT(queue_after(&queue, 1), 1);
  CHECK_INT(queue_skip(&queue), 0);
  queue.repeat = false;
  CHECK_INT(queue_after(&queue, 1), QUEUE_NONE);
  CHECK_INT(queue_skip(&queue), QUEUE_NONE);
  queue_close(&queue);
}

static const StreamTrack *all_but_b(void *context, StreamId id) {
  (void)context;
  return id == stream_id("b") || id == 0 ? NULL : letter(stream_text(id)[0]);
}

static void it_comes_back_as_it_was_without_songs_that_are_gone(void) {
  Queue queue = queue_of("abcd");
  Made made = letters("n", 0, false);
  queue_play_next(&queue, &made);
  queue.current = 3;
  made = letters("z", 0, false);
  queue_add_autoplay(&queue, &made);
  AzaBuf saved = {0};
  Reading reading = queue_read(&queue);
  write_saved(&saved, &reading, true, NULL, 0);
  queue_read_done(&queue, &reading);
  CHECK_STR(aza_all(&saved), "{\"ids\":[\"a\",\"n\",\"b\",\"c\",\"d\",\"z\"],\"order\":[0,4294967295,1,2,3,4],\"user\":[1],\"autoplay\":[5],"
                             "\"shuffle\":false,\"repeat\":true,\"context_title\":null,\"context_id\":null}");
  Queue back;
  queue_open(&back);
  CHECK(made_from(aza_all(&saved), 3, all_but_b, NULL, &made));
  CHECK(made.repeat);
  queue_set(&back, &made);
  CHECK_ORDER(&back, "ancdz");
  CHECK_INT(back.current, 2);
  CHECK(back.songs->items[1].user && back.songs->items[4].autoplay);
  CHECK_INT(back.songs->items[4].order, 4);
  // Whatever was kept, it's a queue or none.
  AzaBuf bad = {0};
  for (int i = 0; i < 4096; i++) {
    aza_clear(&bad);
    aza_add(&bad, aza_all(&saved));
    damage(&bad);
    if (!made_from(aza_all(&bad), some(8), all_but_b, NULL, &made)) continue;
    queue_set(&back, &made);
    CHECK(back.songs->count == 0 || back.current < back.songs->count);
    queue_free_gone(queue_take_gone(&back));
  }
  aza_free(&bad);
  aza_free(&saved);
  queue_close(&queue);
  queue_close(&back);
}

static void taking_songs_out_leaves_the_current_one(void) {
  Queue queue = queue_of("abcd");
  queue.current = 2;
  uint64_t keys[3] = {key_of(&queue, 'a'), key_of(&queue, 'b'), key_of(&queue, 'c')};
  queue_remove(&queue, keys, 3);
  CHECK_ORDER(&queue, "cd");
  CHECK_INT(queue.current, 0);
  queue_close(&queue);
  // Many at once are found another way.
  queue = queue_of("abcdefgh");
  queue.current = 6;
  uint64_t many[7];
  for (int i = 0; i < 7; i++) many[i] = key_of(&queue, (char)('a' + i));
  queue_remove(&queue, many, 7);
  CHECK_ORDER(&queue, "gh");
  CHECK_INT(queue.current, 0);
  queue_close(&queue);
}

// The quick ways against a plain list, whatever is asked of them.
static void a_queue_is_what_a_plain_list_would_be(void) {
  Queue queue = queue_of("abcdefghijklmnop");
  char plain[64] = "abcdefghijklmnop";
  size_t current = 3;
  queue.current = current;
  for (int round = 0; round < 2048; round++) {
    size_t count = strlen(plain);
    if (count < 6) {
      Made made = letters("abcdefghijklmnop", 0, false);
      queue_set(&queue, &made);
      strcpy(plain, "abcdefghijklmnop");
      count = 16;
      current = some(16);
      queue.current = current;
    }
    // Somebody reading changes nothing for whoever writes.
    Reading reading = queue_read(&queue);
    char before[64];
    strcpy(before, order_of(&queue));
    if (some(2)) {
      size_t at = some(count);
      uint64_t key = queue.songs->items[at].key;
      queue_remove(&queue, &key, 1);
      if (at != current) memmove(plain + at, plain + at + 1, count - at);
      if (at < current) current--;
    } else {
      size_t from = some(count);
      size_t to = some(count);
      queue_move(&queue, queue.songs->items[from].key, queue.songs->items[to].key);
      if (from > current) {
        char moved = plain[from];
        char anchor = plain[to];
        memmove(plain + from, plain + from + 1, count - from);
        size_t place = to == from ? count - 1 : (size_t)(strchr(plain, anchor) - plain);
        if (place <= current) place = current + 1;
        memmove(plain + place + 1, plain + place, strlen(plain + place) + 1);
        plain[place] = moved;
      }
    }
    CHECK_ORDER(&queue, plain);
    CHECK_INT(queue.current, current);
    bool still = true;
    for (size_t i = 0; before[i]; i++) still = still && reading.songs->items[i].track->title[0] == before[i];
    CHECK(still);
    queue_read_done(&queue, &reading);
    queue_free_gone(queue_take_gone(&queue));
  }
  queue_close(&queue);
}

#include "tests/aside.h"

int main(int count, char **words) {
  CHECK(aza_read_file(&list, "tests/sound/heard.txt", NULL));
  static const Aside ALL[] = {
      ASIDE(every_kind_of_file_is_what_it_was),
      ASIDE(a_seek_lands_on_the_frame_and_changes_nothing),
      ASIDE(a_file_still_arriving_sounds_the_same),
      ASIDE(flac_of_32_bits_is_whole),
      ASIDE(streams_one_behind_the_other_all_play),
      ASIDE(three_songs_of_one_recording_are_the_recording_again),
      ASIDE(itunes_note_is_exact),
      ASIDE(no_bytes_make_it_crash),
      ASIDE(at_the_devices_rate_nothing_is_touched),
      ASIDE(two_songs_of_one_recording_join_without_a_seam_at_another_rate),
      ASIDE(what_can_be_heard_passes_and_what_would_fold_back_doesnt),
      ASIDE(a_change_of_rate_ends_the_old_song_whole),
      ASIDE(gain_never_clips_and_spotifys_limiter_only_works_when_it_must),
      ASIDE(mono_and_surround_become_stereo),
      ASIDE(samples_come_out_as_they_went_in),
      ASIDE(nothing_clicks_when_pausing_jumping_or_turning_it_down),
      ASIDE(a_jump_throws_away_what_was_buffered_and_who_was_writing),
      ASIDE(a_song_that_is_no_longer_next_is_left_out_on_the_frame),
      ASIDE(silence_is_counted_only_while_more_should_come),
      ASIDE(a_full_ring_sleeps_until_half_and_a_paused_one_until_told),
      ASIDE(added_songs_sit_between_this_song_and_the_rest),
      ASIDE(moving_a_song_keeps_the_groups_whole),
      ASIDE(shuffle_starts_with_the_song_picked_and_goes_back_in_order),
      ASIDE(repeat_is_this_song_and_next_still_goes_on),
      ASIDE(it_comes_back_as_it_was_without_songs_that_are_gone),
      ASIDE(taking_songs_out_leaves_the_current_one),
      ASIDE(a_queue_is_what_a_plain_list_would_be),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
