// From what a decoder gives to what the device takes.
#include <Accelerate/Accelerate.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

#include "inside.h"

// ---- how loud -------------------------------------------------------------------------------------

#define THRESHOLD -2.0f
#define KNEE 5.0f

const StreamGain stream_gain_none = {.factor = 1.0f};

// In decibels, and never above what the song's peak leaves room for.
StreamGain stream_gain_replay(float db, float peak) {
  if (!isfinite(db)) return stream_gain_none;
  float room = peak > 0 ? 1.0f / peak : FLT_MAX;
  return (StreamGain){.factor = fminf(powf(10.0f, db / 20.0f), room)};
}

// The same decibels, with a limiter where the peaks would come near full scale.
StreamGain stream_gain_spotify(float db, float peak) {
  if (!isfinite(db)) return stream_gain_none;
  float factor = powf(10.0f, db / 20.0f);
  // Under this the limiter does nothing at all.
  return (StreamGain){.factor = factor, .limited = factor * peak > powf(10.0f, (THRESHOLD - KNEE / 2.0f) / 20.0f)};
}

// A feed-forward limiter in decibels, after Giannoulis, Massberg and Reiss (JAES 60, 2012), as Spotify's
// players have it: 5 ms to act, 100 ms to let go, both channels alike.
typedef struct {
  float attack;
  float release;
  float held[2];
  float peak[2];
} Limiter;

static float per(float ms, uint32_t rate) {
  return expf(-1.0f / (ms / 1000.0f * (float)rate));
}

static Limiter limiter_for(uint32_t rate) {
  return (Limiter){.attack = per(5, rate), .release = per(100, rate)};
}

static float too_loud(float sample) {
#pragma STDC FP_CONTRACT OFF
  float over = 20.0f * log10f(fmaxf(fabsf(sample), FLT_MIN)) - THRESHOLD;
  if (2.0f * over < -KNEE) return 0;
  if (fabsf(2.0f * over) > KNEE) return over;
  float into = 2.0f * over + KNEE;
  return into * into / (8.0f * KNEE);
}

static void limit(Limiter *limiter, float *stereo, size_t frames) {
#pragma STDC FP_CONTRACT OFF
  for (size_t i = 0; i < frames * 2; i++) {
    int c = i & 1;
    // Quiet, and nothing held down: most of a song.
    bool calm = fabsf(stereo[i]) < 0.5f && limiter->held[c] == 0 && limiter->peak[0] == 0 && limiter->peak[1] == 0;
    if (calm) continue;
    float down = too_loud(stereo[i]);
    limiter->held[c] = fmaxf(down, limiter->release * limiter->held[c] + (1.0f - limiter->release) * down);
    limiter->peak[c] = limiter->attack * limiter->peak[c] + (1.0f - limiter->attack) * limiter->held[c];
    stereo[i] *= powf(10.0f, -fmaxf(limiter->peak[0], limiter->peak[1]) / 20.0f);
  }
}

// ---- the filters ----------------------------------------------------------------------------------
//
// Two, one behind the other. The first is as steep as it has to be: everything up to 0.49 of the lower rate
// passes as it is, everything from half of it on is gone. It works on whole blocks by their frequencies, both
// channels as the two parts of one complex number, and gives twice the frames that would be needed at the
// least. With so much room around the song the second is short: it finds the exact places between those frames
// that the device's fall on.

enum { STEEP = 1024, SHORT = 24, PHASES = 1 << 10, COARSE = 1 << 8 };
#define QUIET 150.0

typedef struct {
  _Atomic uint32_t holds;
  uint32_t from;
  uint32_t to;

  FFTSetupD transform;
  uint32_t log_in;   // of a block's frames
  uint32_t log_out;  // and of what it gives
  uint32_t taps;     // a block and the next have so many frames in common
  double *response;  // for each frequency, the negative ones behind

  uint32_t up;       // frames of the device in
  uint32_t down;     // so many of the first filter's
  uint32_t phases;
  bool between;      // rates with nothing in common: a coarser table, and what's between its places
  float *rows;       // `SHORT` for each phase, and one more at the end
} Filter;

static uint32_t common(uint32_t a, uint32_t b) {
  while (b) {
    uint32_t rest = a % b;
    a = b;
    b = rest;
  }
  return a;
}

// The Bessel function I0.
static double bessel(double x) {
  double sum = 1;
  double term = 1;
  double quarter = x * x / 4;
  for (int k = 1; term > sum * 1e-12; k++) {
    term *= quarter / ((double)k * k);
    sum += term;
  }
  return sum;
}

// A low-pass filter under a Kaiser window. `cutoff`: in half cycles a frame.
typedef struct {
  double cutoff;
  double half;
  double shape;
} Design;

static double design_at(const Design *design, double at) {
  double x = at / design->half;
  if (x <= -1 || x >= 1) return 0;
  double turn = M_PI * design->cutoff * at;
  return bessel(design->shape * sqrt(1 - x * x)) * (fabs(turn) < 1e-9 ? 1 : sin(turn) / turn);
}

static double shape_for(double quiet) {
  return 0.1102 * (quiet - 8.7);
}

// How far it is from what passes to what doesn't, in half cycles.
static double width_of(double quiet, uint32_t taps) {
  return (quiet - 7.95) / (2.285 * taps) / M_PI;
}

static void make_response(Filter *filter, double lower) {
  uint32_t size = 1u << filter->log_in;
  Design design = {.cutoff = lower - width_of(QUIET, filter->taps) / 2, .half = filter->taps / 2, .shape = shape_for(QUIET)};
  double *real = AZA_ARRAY(double, size);
  double *zero = AZA_ARRAY(double, size);
  double sum = design_at(&design, 0);
  for (uint32_t i = 1; i < filter->taps / 2; i++) sum += 2 * design_at(&design, i);
  // Its middle is the block's first frame, so that it has no phase of its own; and both transforms' scale.
  double scale = 1 / (sum * size);
  real[0] = design_at(&design, 0) * scale;
  for (uint32_t i = 1; i < filter->taps / 2; i++) real[i] = real[size - i] = design_at(&design, i) * scale;
  vDSP_fft_zipD(filter->transform, &(DSPDoubleSplitComplex){real, zero}, 1, filter->log_in, FFT_FORWARD);
  free(zero);
  filter->response = real;
}

static void make_rows(Filter *filter, double lower) {
  // What passes ends at a quarter of its rate at the most, and what mustn't begins as far from the other end.
  double pass = lower * (1u << filter->log_in) / (1u << filter->log_out);
  double most = 2.285 * (double)SHORT * M_PI * 2 * (1 - pass) + 7.95;
  Design design = {.cutoff = 1, .half = (double)SHORT / 2, .shape = shape_for(most < QUIET ? most : QUIET)};
  filter->rows = AZA_ARRAY(float, (size_t)(filter->phases + 1) * SHORT);
  for (uint32_t p = 0; p <= filter->phases; p++) {
    double values[SHORT];
    double sum = 0;
    for (uint32_t k = 0; k < SHORT; k++) {
      values[k] = design_at(&design, (double)p / filter->phases + design.half - 1 - k);
      sum += values[k];
    }
    // Each place lets a steady tone through alike.
    for (uint32_t k = 0; k < SHORT; k++) filter->rows[p * SHORT + k] = (float)(values[k] / sum);
  }
}

static uint32_t log_of(uint64_t n) {  // rounded up
  return n <= 1 ? 0 : 64 - (uint32_t)__builtin_clzll(n - 1);
}

static Filter *make_filter(uint32_t from, uint32_t to) {
  Filter *filter = AZA_NEW(Filter);
  filter->holds = 1;
  filter->from = from;
  filter->to = to;
  uint32_t least = from < to ? from : to;
  double lower = (double)least / from;
  // Halves of the song's rate, as long as twice the lower one is left; or its double.
  uint32_t halves = 0;
  while (from >> (halves + 1) >= 2ull * least) halves++;
  bool twice = from < 2ull * least;
  uint32_t step = 1u << (halves + 4);
  filter->taps = ((uint32_t)ceil((double)STEEP / lower) + step - 1) / step * step;
  filter->log_in = log_of((uint64_t)filter->taps * 4);
  filter->log_out = filter->log_in + twice - halves;
  filter->transform = vDSP_create_fftsetupD(filter->log_in > filter->log_out ? filter->log_in : filter->log_out, kFFTRadix2);
  make_response(filter, lower);
  uint64_t per_second = twice ? 2ull * from : from;
  uint64_t wanted = (uint64_t)to << halves;
  while (per_second > UINT32_MAX || wanted > UINT32_MAX) per_second /= 2, wanted /= 2;
  uint32_t shared = common((uint32_t)per_second, (uint32_t)wanted);
  filter->up = (uint32_t)wanted / shared;
  filter->down = (uint32_t)per_second / shared;
  filter->between = filter->up > PHASES;
  filter->phases = filter->between ? COARSE : filter->up;
  make_rows(filter, lower);
  return filter;
}

static void drop_filter(Filter *filter) {
  if (!filter || atomic_fetch_sub(&filter->holds, 1) != 1) return;
  vDSP_destroy_fftsetupD(filter->transform);
  free(filter->response);
  free(filter->rows);
  free(filter);
}

// Every jump in a song needs the same one again: the last few are kept.
enum { KEPT = 4 };
static struct {
  pthread_mutex_t lock;
  Filter *filters[KEPT];
  uint32_t next;
} kept = {.lock = PTHREAD_MUTEX_INITIALIZER};

static Filter *filter_for(uint32_t from, uint32_t to) {
  pthread_mutex_lock(&kept.lock);
  Filter *found = NULL;
  for (int i = 0; i < KEPT && !found; i++) {
    Filter *one = kept.filters[i];
    if (one && one->from == from && one->to == to) found = one;
  }
  if (!found) {
    found = make_filter(from, to);
    drop_filter(kept.filters[kept.next]);
    kept.filters[kept.next] = found;
    kept.next = (kept.next + 1) % KEPT;
  }
  atomic_fetch_add(&found->holds, 1);
  pthread_mutex_unlock(&kept.lock);
  return found;
}

// ---- resampling -----------------------------------------------------------------------------------

// Two channels side by side, taken from at the front and added to at the end.
typedef struct {
  float *planes[2];
  size_t held;
  size_t room;
} Frames;

typedef struct {
  Filter *filter;
  Frames in;       // not yet a whole block
  Frames middle;   // between the filters, from `SHORT / 2 - 1` before the next frame's place
  double *block[2];
  double *work[2];  // for the transforms
  float *made[2];   // what a block gave
  uint32_t phase;  // the next frame's place behind that, in 1 / up
  uint64_t taken;
  uint64_t given;
} Resampler;

static void make_place(Frames *frames, size_t more) {
  size_t need = frames->held + more;
  if (need <= frames->room) return;
  frames->room = need * 2;
  for (int c = 0; c < 2; c++) frames->planes[c] = aza_grow(frames->planes[c], aza_times(frames->room, sizeof(float)));
}

static void add_silence(Frames *frames, size_t count) {
  make_place(frames, count);
  for (int c = 0; c < 2; c++) memset(frames->planes[c] + frames->held, 0, count * sizeof(float));
  frames->held += count;
}

static void add_frames(Frames *frames, float *const from[2], size_t at, size_t count) {
  make_place(frames, count);
  for (int c = 0; c < 2; c++) memcpy(frames->planes[c] + frames->held, from[c] + at, count * sizeof(float));
  frames->held += count;
}

static void drop_frames(Frames *frames, size_t count) {
  frames->held -= count;
  for (int c = 0; c < 2; c++) memmove(frames->planes[c], frames->planes[c] + count, frames->held * sizeof(float));
}

static Resampler *resampler_new(uint32_t from, uint32_t to) {
  Resampler *resampler = AZA_NEW(Resampler);
  Filter *filter = filter_for(from, to);
  resampler->filter = filter;
  uint32_t most = filter->log_in > filter->log_out ? filter->log_in : filter->log_out;
  for (int c = 0; c < 2; c++) {
    resampler->block[c] = AZA_ARRAY(double, (size_t)1 << most);
    resampler->work[c] = AZA_ARRAY(double, (size_t)1 << most);
    resampler->made[c] = AZA_ARRAY(float, (size_t)1 << filter->log_out);
  }
  add_silence(&resampler->in, filter->taps / 2);
  add_silence(&resampler->middle, SHORT / 2 - 1);
  return resampler;
}

static void resampler_free(Resampler *resampler) {
  if (!resampler) return;
  drop_filter(resampler->filter);
  for (int c = 0; c < 2; c++) {
    free(resampler->in.planes[c]);
    free(resampler->middle.planes[c]);
    free(resampler->block[c]);
    free(resampler->work[c]);
    free(resampler->made[c]);
  }
  free(resampler);
}

static uint64_t scaled(const Resampler *resampler, uint64_t frames) {
  const Filter *filter = resampler->filter;
  return (uint64_t)round((double)frames * ((double)filter->to / (double)filter->from));
}

// One block through the first filter: to frequencies, those that are to stay, and back at the other rate.
static void filter_block(Resampler *resampler, size_t at) {
  const Filter *filter = resampler->filter;
  size_t in = (size_t)1 << filter->log_in;
  size_t out = (size_t)1 << filter->log_out;
  size_t half = (in < out ? in : out) / 2;
  DSPDoubleSplitComplex block = {resampler->block[0], resampler->block[1]};
  DSPDoubleSplitComplex work = {resampler->work[0], resampler->work[1]};
  for (int c = 0; c < 2; c++) vDSP_vspdp(resampler->in.planes[c] + at, 1, resampler->block[c], 1, in);
  vDSP_fft_ziptD(filter->transform, &block, 1, &work, filter->log_in, FFT_FORWARD);
  for (int c = 0; c < 2; c++) {
    double *part = resampler->block[c];
    const double *response = filter->response;
    // The negative frequencies are at the end, wherever that is.
    double *below = part + in - half;
    vDSP_vmulD(part, 1, response, 1, part, 1, half);
    vDSP_vmulD(below, 1, response + in - half, 1, below, 1, half);
    if (out > in) {
      memmove(part + out - half, below, half * sizeof(double));
      memset(part + half, 0, (out - 2 * half) * sizeof(double));
    } else if (out < in) {
      memmove(part + half, below, half * sizeof(double));
    }
    // Exactly between: silent already, and neither the one nor the other.
    part[out - half] = 0;
  }
  vDSP_fft_ziptD(filter->transform, &block, 1, &work, filter->log_out, FFT_INVERSE);
  for (int c = 0; c < 2; c++) vDSP_vdpsp(resampler->block[c], 1, resampler->made[c], 1, out);
}

static size_t to_middle(const Filter *filter, size_t frames) {
  return filter->log_out > filter->log_in ? frames << (filter->log_out - filter->log_in) : frames >> (filter->log_in - filter->log_out);
}

static void run_blocks(Resampler *resampler) {
  const Filter *filter = resampler->filter;
  size_t size = (size_t)1 << filter->log_in;
  size_t fresh = size - filter->taps;
  size_t at = 0;
  for (; resampler->in.held - at >= size; at += fresh) {
    filter_block(resampler, at);
    // At both ends the block runs into itself.
    add_frames(&resampler->middle, resampler->made, to_middle(filter, filter->taps / 2), to_middle(filter, fresh));
  }
  if (at) drop_frames(&resampler->in, at);
}

typedef float V4 __attribute__((ext_vector_type(4)));

static inline V4 load(const float *at) {
  V4 v;
  memcpy(&v, at, sizeof v);
  return v;
}

static inline float all_of(V4 v) {
  return (v.x + v.y) + (v.z + v.w);
}

static inline void both(const float *restrict row, const float *restrict left, const float *restrict right, float out[2]) {
  V4 a = 0;
  V4 b = 0;
  for (uint32_t k = 0; k < SHORT; k += 4) {
    V4 by = load(row + k);
    a += by * load(left + k);
    b += by * load(right + k);
  }
  out[0] = all_of(a);
  out[1] = all_of(b);
}

// Between two places there are: a curve through the four around it.
static void between(const Filter *filter, double place, const float *left, const float *right, float out[2]) {
  double at = place * filter->phases;
  int32_t first = (int32_t)at - 1;
  if (first < 0) first = 0;
  if (first > (int32_t)filter->phases - 3) first = (int32_t)filter->phases - 3;
  double x = at - first;
  float by[4] = {(float)(-(x - 1) * (x - 2) * (x - 3) / 6), (float)(x * (x - 2) * (x - 3) / 2), (float)(-x * (x - 1) * (x - 3) / 2), (float)(x * (x - 1) * (x - 2) / 6)};
  const float *rows = filter->rows + (size_t)first * SHORT;
  float row[SHORT];
  for (uint32_t k = 0; k < SHORT; k++) row[k] = by[0] * rows[k] + by[1] * rows[k + SHORT] + by[2] * rows[k + 2 * SHORT] + by[3] * rows[k + 3 * SHORT];
  both(row, left, right, out);
}

// The second filter, as far as there are frames; and no more than `most` in all.
static void resample(Resampler *resampler, AzaBuf *out, uint64_t most) {
  const Filter *filter = resampler->filter;
  Frames *middle = &resampler->middle;
  uint64_t left = most > resampler->given ? most - resampler->given : 0;
  uint64_t could = 0;
  if (middle->held >= SHORT) could = ((uint64_t)(middle->held - SHORT + 1) * filter->up - resampler->phase + filter->down - 1) / filter->down;
  uint64_t count = could < left ? could : left;
  aza_room(out, count * 2 * sizeof(float));
  float *to = (float *)(void *)(out->at + out->length);
  size_t at = 0;
  uint32_t phase = resampler->phase;
  uint32_t whole = filter->down / filter->up;
  uint32_t part = filter->down % filter->up;
  for (uint64_t i = 0; i < count; i++) {
    const float *a = middle->planes[0] + at;
    const float *b = middle->planes[1] + at;
    if (filter->between) between(filter, (double)phase / filter->up, a, b, to + i * 2);
    else both(filter->rows + (size_t)phase * SHORT, a, b, to + i * 2);
    at += whole;
    uint32_t rest = filter->up - phase;
    if (part >= rest) {
      phase = part - rest;
      at++;
    } else {
      phase += part;
    }
  }
  resampler->phase = phase;
  out->length += count * 2 * sizeof(float);
  resampler->given += count;
  // One that isn't there yet may be next.
  drop_frames(middle, at < middle->held ? at : middle->held);
}

static void resampler_push(Resampler *resampler, const float *stereo, size_t frames, AzaBuf *out) {
  Frames *in = &resampler->in;
  make_place(in, frames);
  DSPSplitComplex to = {in->planes[0] + in->held, in->planes[1] + in->held};
  vDSP_ctoz((const DSPComplex *)(const void *)stereo, 2, &to, 1, frames);
  in->held += frames;
  resampler->taken += frames;
  run_blocks(resampler);
  resample(resampler, out, UINT64_MAX);
}

// Silence behind the last frame, until all that went in has come out.
static void resampler_finish(Resampler *resampler, AzaBuf *out) {
  uint64_t end = scaled(resampler, resampler->taken);
  while (resampler->given < end) {
    add_silence(&resampler->in, (size_t)1 << resampler->filter->log_in);
    run_blocks(resampler);
    resample(resampler, out, end);
  }
}

// ---- songs ----------------------------------------------------------------------------------------

struct Tone {
  uint32_t to;
  uint32_t from;
  Resampler *resampler;
  StreamGain gain;
  bool limited;
  Limiter limiter;
  AzaBuf scratch;
  AzaBuf out;
};

Tone *tone_new(uint32_t to) {
  Tone *tone = AZA_NEW(Tone);
  tone->to = to;
  tone->gain = stream_gain_none;
  return tone;
}

void tone_free(Tone *tone) {
  if (!tone) return;
  resampler_free(tone->resampler);
  aza_free(&tone->scratch);
  aza_free(&tone->out);
  free(tone);
}

static const float *stereo_in(const AzaBuf *buf, size_t *frames) {
  *frames = buf->length / (2 * sizeof(float));
  return (const float *)(const void *)buf->at;
}

static void end_run(Tone *tone) {
  aza_clear(&tone->out);
  if (tone->resampler) resampler_finish(tone->resampler, &tone->out);
  resampler_free(tone->resampler);
  tone->resampler = NULL;
}

const float *tone_song(Tone *tone, uint32_t rate, StreamGain gain, size_t *frames) {
  aza_clear(&tone->out);
  if (rate != tone->from) {
    end_run(tone);
    tone->from = rate;
    if (rate != tone->to && rate) tone->resampler = resampler_new(rate, tone->to);
  }
  tone->limited = gain.limited;
  tone->limiter = limiter_for(rate);
  tone->gain = gain;
  return stereo_in(&tone->out, frames);
}

uint64_t tone_behind(const Tone *tone) {
  if (!tone->resampler) return 0;
  uint64_t all = scaled(tone->resampler, tone->resampler->taken);
  return all > tone->resampler->given ? all - tone->resampler->given : 0;
}

// Surround to stereo by ITU-R BS.775, in the order FLAC, WAV and ALAC keep channels (front left and right,
// centre, bass, then the back), turned down so it can't overflow. Bass is left out.
static void fold(const float *f, uint32_t channels, float out[2]) {
  const float half = (float)M_SQRT1_2;
  float centre = channels == 4 ? 0 : f[2];
  float back[2] = {0, 0};
  if (channels >= 4) {
    uint32_t at = channels == 4 ? 2 : channels == 5 ? 3 : 4;
    back[0] = f[at];
    back[1] = f[at + 1];
  }
  const float all = 1.0f / (1.0f + 2.0f * half);
  out[0] = (f[0] + half * (centre + back[0])) * all;
  out[1] = (f[1] + half * (centre + back[1])) * all;
}

const float *tone_push(Tone *tone, const float *samples, size_t count, uint32_t channels, size_t *frames) {
  AzaBuf *scratch = &tone->scratch;
  aza_clear(scratch);
  aza_room(scratch, aza_times(count, 2 * sizeof(float)));
  float *stereo = (float *)(void *)scratch->at;
  float gain = tone->gain.factor;
  if (channels == 1) {
    for (size_t i = 0; i < count; i++) stereo[2 * i] = stereo[2 * i + 1] = samples[i] * gain;
  } else if (channels == 2) {
    for (size_t i = 0; i < count * 2; i++) stereo[i] = samples[i] * gain;
  } else {
    for (size_t i = 0; channels && i < count; i++) {
      fold(samples + i * channels, channels, stereo + 2 * i);
      stereo[2 * i] *= gain;
      stereo[2 * i + 1] *= gain;
    }
  }
  scratch->length = channels ? count * 2 * sizeof(float) : 0;
  if (tone->limited) limit(&tone->limiter, stereo, channels ? count : 0);
  if (!tone->resampler) return stereo_in(scratch, frames);
  aza_clear(&tone->out);
  resampler_push(tone->resampler, stereo, channels ? count : 0, &tone->out);
  return stereo_in(&tone->out, frames);
}

const float *tone_finish(Tone *tone, size_t *frames) {
  end_run(tone);
  tone->from = 0;
  return stereo_in(&tone->out, frames);
}
