#include "mix.h"

#include <Accelerate/Accelerate.h>
#include <math.h>
#include <stdlib.h>

static constexpr int LOG_SIZE = 11, SIZE = 1 << LOG_SIZE, HOP = SIZE / 4, BANDS = 32, BAR = 4;
static constexpr float ENOUGH = 0.45f;  // of a beat to go by

// ---- hearing the beat -----------------------------------------------------------------------------

typedef struct {
  size_t count;     // of hops
  double rate;      // hops a second
  float *onset;     // how much begins in each
  float *low;       // of it, below 160 Hz
  float *level;     // dB
  float *chroma;    // 12 for each
} Heard;

static float *floats(size_t count) {
  return calloc(count + 1, sizeof(float));
}

static Heard hear(const float *stereo, size_t frames, uint32_t rate) {
  Heard heard = {.count = frames > SIZE ? (frames - SIZE) / HOP + 1 : 0, .rate = (double)rate / HOP};
  heard.onset = floats(heard.count);
  heard.low = floats(heard.count);
  heard.level = floats(heard.count);
  heard.chroma = floats(heard.count * 12);
  FFTSetup setup = vDSP_create_fftsetup(LOG_SIZE, kFFTRadix2);
  float window[SIZE];
  vDSP_hann_window(window, SIZE, vDSP_HANN_NORM);
  int band_of[SIZE / 2];
  int note_of[SIZE / 2];
  for (int i = 0; i < SIZE / 2; i++) {
    double hz = (double)i * rate / SIZE;
    band_of[i] = hz < 30 || hz > 12000 ? -1 : (int)(log2(hz / 30) / log2(400.0) * BANDS);
    note_of[i] = hz < 120 || hz > 2400 ? -1 : ((int)lround(12 * log2(hz / 440)) + 120) % 12;
  }
  int low_bands = (int)(log2(160.0 / 30) / log2(400.0) * BANDS);
  float before[2][BANDS] = {0};
  for (size_t h = 0; h < heard.count; h++) {
    float mono[SIZE];
    float real[SIZE / 2];
    float imaginary[SIZE / 2];
    float power[SIZE / 2];
    const float *from = stereo + h * HOP * 2;
    float energy = 0;
    for (int i = 0; i < SIZE; i++) {
      mono[i] = (from[2 * i] + from[2 * i + 1]) * 0.5f;
      energy += from[2 * i] * from[2 * i] + from[2 * i + 1] * from[2 * i + 1];
      mono[i] *= window[i];
    }
    heard.level[h] = 10 * log10f(energy / (2 * SIZE) + 1e-10f);
    DSPSplitComplex split = {real, imaginary};
    vDSP_ctoz((const DSPComplex *)mono, 2, &split, 1, SIZE / 2);
    vDSP_fft_zrip(setup, &split, 1, LOG_SIZE, FFT_FORWARD);
    imaginary[0] = 0;
    vDSP_zvmags(&split, 1, power, 1, SIZE / 2);
    float bands[BANDS] = {0};
    for (int i = 1; i < SIZE / 2; i++) {
      if (band_of[i] >= 0 && band_of[i] < BANDS) bands[band_of[i]] += power[i];
      if (note_of[i] >= 0) heard.chroma[h * 12 + (size_t)note_of[i]] += sqrtf(power[i]);
    }
    for (int b = 0; b < BANDS; b++) {
      float now = log1pf(0.05f * sqrtf(bands[b]));
      // Against the louder of the two before, so that a wobble isn't a beginning.
      float rise = now - fmaxf(before[0][b], before[1][b]);
      if (rise > 0 && h > 1) {
        heard.onset[h] += rise;
        if (b <= low_bands) heard.low[h] += rise;
      }
      before[1][b] = before[0][b];
      before[0][b] = now;
    }
  }
  vDSP_destroy_fftsetup(setup);
  return heard;
}

static void heard_free(Heard *heard) {
  free(heard->onset);
  free(heard->low);
  free(heard->level);
  free(heard->chroma);
}

// Only what stands out of the half second round it.
static void stand_out(float *onset, size_t count, double rate) {
  size_t reach = (size_t)(rate / 4);
  float *mean = floats(count);
  double sum = 0;
  size_t from = 0;
  size_t to = 0;
  for (size_t i = 0; i < count; i++) {
    while (to < count && to <= i + reach) sum += onset[to++];
    while (from + reach < i) sum -= onset[from++];
    mean[i] = (float)(sum / (double)(to - from));
  }
  for (size_t i = 0; i < count; i++) onset[i] = fmaxf(0, onset[i] - mean[i]);
  free(mean);
}

static float at(const float *all, size_t count, double place) {
  if (place < 0 || place >= (double)count - 1) return 0;
  size_t i = (size_t)place;
  float t = (float)(place - (double)i);
  return all[i] * (1 - t) + all[i + 1] * t;
}

// How much of the onsets, from hop `from` to `to`, comes once every `period`, and where in it.
static double turns(const float *onset, size_t from, size_t to, double period, double *phase) {
  double real = 0;
  double imaginary = 0;
  for (size_t i = from; i < to; i++) {
    double angle = 2 * M_PI * (double)i / period;
    real += onset[i] * cos(angle);
    imaginary += onset[i] * sin(angle);
  }
  if (phase) {
    double p = atan2(imaginary, real) / (2 * M_PI);
    *phase = (p < 0 ? p + 1 : p) * period;
  }
  return hypot(real, imaginary);
}

// The onsets on a beat, against those anywhere.
static double comb(const float *onset, size_t count, double period, double phase) {
  double sum = 0;
  int beats = 0;
  for (double place = phase; place < (double)count - 1; place += period, beats++) {
    sum += fmaxf(at(onset, count, place), fmaxf(at(onset, count, place - 1), at(onset, count, place + 1)));
  }
  return beats ? sum / beats : 0;
}

static double tempo(const Heard *heard) {
  size_t count = heard->count;
  size_t longest = (size_t)(heard->rate * 60 / 55);
  size_t shortest = (size_t)(heard->rate * 60 / 210);
  double best = 0;
  double period = 0;
  float *same = floats(longest * 4 + 2);
  for (size_t lag = shortest; lag <= longest * 4 && lag < count; lag++) {
    float sum = 0;
    vDSP_dotpr(heard->onset, 1, heard->onset + lag, 1, &sum, count - lag);
    same[lag] = sum / (float)(count - lag);
  }
  for (double lag = (double)shortest; lag <= (double)longest; lag += 0.25) {
    double score = 0;
    for (int k = 1; k <= 4; k++) score += at(same, longest * 4 + 1, lag * k);
    double octaves = log2(heard->rate * 60 / lag / 120);
    score *= exp(-0.5 * octaves * octaves / (0.8 * 0.8));
    if (score > best) best = score, period = lag;
  }
  free(same);
  if (period == 0) return 0;
  return period;
}

// Over the whole of it, a hair's breadth in tempo is heard as beats that no longer meet.
static double exactly(const Heard *heard, double middle) {
  size_t count = heard->count;
  double best = 0;
  double period = middle;
  for (double p = middle * 0.97; p <= middle * 1.03; p *= 1.0002) {
    double score = turns(heard->onset, 0, count, p, NULL) + 0.5 * turns(heard->onset, 0, count, p / 2, NULL);
    if (score > best) best = score, period = p;
  }
  return period;
}

static int by_level(const void *a, const void *b) {
  float x = *(const float *)a;
  float y = *(const float *)b;
  return (x > y) - (x < y);
}

typedef struct { double period, place; float sure; } Beat;

// Whether there are beats so far apart, and where: `sure` by how far they stand out, and whether they keep time.
static Beat beat_at(const Heard *heard, double period) {
  size_t count = heard->count;
  Beat beat = {.period = period};
  double phase = 0;
  turns(heard->onset, 0, count, period, &phase);
  double best = 0;
  double sum = 0;
  for (int i = -16; i < 16; i++) {                           // the nearest place where the beats themselves stand highest
    double there = phase + period * i / 32;
    double score = comb(heard->onset, count, period, there < 0 ? there + period : there);
    sum += score / 32;
    if (abs(i) <= 5 && score > best) best = score, beat.place = there;
  }
  if (beat.place < 0) beat.place += period;
  // Somebody who plays to no click drifts: the first half's beats aren't where the second's are.
  double early = 0;
  double late = 0;
  double strong = fmin(turns(heard->onset, 0, count / 2, period, &early), turns(heard->onset, count / 2, count, period, &late));
  double apart = fabs(early - late);
  if (apart > period / 2) apart = period - apart;
  double steady = 1 - apart / period * 8;
  if (strong > 0 && sum > 0) beat.sure = (float)(fmax(0, steady) * fmin(1, fmax(0, best / sum - 1.15) * 1.6));
  return beat;
}

// What repeats most may be three of the four parts of a beat: whichever of its relations the beats bear out is it.
static Beat beat_of(const Heard *heard, double known) {
  static const double kin[] = {1, 0.75, 4 / 3.0, 2 / 3.0, 1.5, 0.5, 2};
  if (known > 0) {
    Beat beat = beat_at(heard, exactly(heard, known));
    if (beat.sure > ENOUGH) return beat;
  }
  double first = tempo(heard);
  Beat best = {0};
  double most = -1;
  for (size_t k = 0; first > 0 && k < sizeof kin / sizeof *kin; k++) {
    double period = first * kin[k];
    double octaves = log2(heard->rate * 60 / period / 120);
    if (fabs(octaves) > 1) continue;
    Beat beat = beat_at(heard, exactly(heard, period));
    double score = beat.sure * exp(-0.5 * octaves * octaves) * (k ? 0.8 : 1);
    if (score > most) most = score, best = beat;
  }
  return best;
}

// The windows above tell a beat to a hundredth of a second. All beats laid over each other tell where it strikes to a thousandth.
static double strike(const float *stereo, size_t frames, uint32_t rate, double beat, double period) {
  constexpr int ROUND = 28;                                  // steps to each side
  size_t step = rate / 1000;
  double rises[2 * ROUND + 1] = {0};
  for (double p = beat; p + (ROUND + 6) * (double)step < (double)frames; p += period) {
    if (p < (ROUND + 6) * (double)step) continue;
    size_t from = (size_t)p - (size_t)(ROUND + 5) * step;
    float level[2 * ROUND + 12];
    for (size_t k = 0; k < sizeof level / sizeof *level; k++) {
      float sum = 1e-7f;
      for (size_t i = from + k * step; i < from + (k + 1) * step; i++) {
        float x = stereo[2 * i] - (i ? stereo[2 * i - 2] : 0);
        float y = stereo[2 * i] + stereo[2 * i + 1];
        sum += x * x * 8 + y * y * 0.25f;
      }
      level[k] = sum;
    }
    for (int k = 0; k <= 2 * ROUND; k++) {
      float before = 0;
      float after = 0;
      for (int i = 0; i < 5; i++) before += level[k + i], after += level[k + 5 + i];
      rises[k] += fmaxf(0, logf(after / before));
    }
  }
  int best = ROUND;
  for (int k = 0; k <= 2 * ROUND; k++) {
    if (rises[k] > rises[best]) best = k;
  }
  return beat + (best - ROUND) * (double)step;
}

Pulse stream_pulse(const float *stereo, size_t frames, uint32_t rate, double known) {
  Pulse pulse = {0};
  Heard heard = hear(stereo, frames, rate);
  size_t count = heard.count;
  if (count < 64) {
    heard_free(&heard);
    return pulse;
  }
  float *levels = floats(count);
  memcpy(levels, heard.level, count * sizeof(float));
  qsort(levels, count, sizeof(float), by_level);
  float usual = levels[count * 3 / 4];
  free(levels);
  size_t first = 0;
  while (first < count - 1 && heard.level[first] < fmaxf(usual - 40, -66)) first++;
  size_t last = count - 1;
  while (last > first && heard.level[last] < fmaxf(usual - 40, -66)) last--;
  size_t loud = last;
  while (loud > first && heard.level[loud] < usual - 9) loud--;
  // Sound that begins somewhere in a window is seen in it from the start: what is cut there is silence.
  pulse.first = first ? first * HOP + SIZE - HOP : 0;
  pulse.loud = loud * HOP + SIZE / 2;
  pulse.last = last == count - 1 ? frames : last * HOP + SIZE;
  float whole = 1e-9f;
  for (size_t h = 0; h < count; h++) {
    for (size_t n = 0; n < 12; n++) pulse.chroma[n] += heard.chroma[h * 12 + n];
  }
  for (size_t n = 0; n < 12; n++) whole += pulse.chroma[n] * pulse.chroma[n];
  for (size_t n = 0; n < 12; n++) pulse.chroma[n] /= sqrtf(whole);

  stand_out(heard.onset, count, heard.rate);
  stand_out(heard.low, count, heard.rate);
  Beat beat = beat_of(&heard, known / HOP);
  double period = beat.period;
  double place = beat.place;
  pulse.sure = beat.sure;
  if (period > 0) {
    // A bar begins where the bass does, and where the chord changes.
    double most = -1;
    int down = 0;
    for (int k = 0; k < BAR; k++) {
      double bass = 0;
      double change = 0;
      for (double p = place + k * period; p + period < (double)count; p += BAR * period) {
        bass += fmaxf(at(heard.low, count, p), fmaxf(at(heard.low, count, p - 1), at(heard.low, count, p + 1)));
        float was[12] = {0};
        float is[12] = {0};
        double one = 1e-9;
        double other = 1e-9;
        double both = 0;
        for (int i = 1; i < (int)period; i++) {
          for (int n = 0; n < 12; n++) {
            if (p - i >= 0) was[n] += heard.chroma[(size_t)(p - i) * 12 + (size_t)n];
            is[n] += heard.chroma[(size_t)(p + i) * 12 + (size_t)n];
          }
        }
        for (int n = 0; n < 12; n++) one += was[n] * was[n], other += is[n] * is[n], both += was[n] * is[n];
        change += 1 - both / sqrt(one * other);
      }
      double score = bass * (1 + 2 * change / ((double)count / period / BAR + 1));
      if (score > most) most = score, down = k;
    }
    pulse.period = period * HOP;
    // A beat is seen once it is in the middle of the window.
    pulse.beat = fmod((place + down * period) * HOP + SIZE / 2.0, pulse.period * BAR);
    pulse.beat = strike(stereo, frames, rate, pulse.beat, pulse.period);
    if (pulse.beat < 0) pulse.beat += pulse.period * BAR;
  }
  heard_free(&heard);
  return pulse;
}

// ---- bending time ---------------------------------------------------------------------------------

// Pieces of 43 ms laid over each other, each from where the time asked for says, moved a little to where it goes on from the one before.
static constexpr int PIECE = 2048, STEP = PIECE / 2, REACH = 448;

static float alike(const float *a, const float *b, size_t every) {
  float both = 0;
  float one = 1e-9f;
  for (size_t i = 0; i < STEP * 2; i += every) {
    both += a[i] * b[i];
    one += b[i] * b[i];
  }
  return both / sqrtf(one);
}

static float strength(const float *a) {
  float sum = 0;
  for (size_t i = 0; i < STEP * 2; i += 14) sum += a[i] * a[i];
  return sum;
}

static size_t piece_near(const float *from, size_t frames, size_t natural, double wanted) {
  size_t most = frames > PIECE ? frames - PIECE : 0;
  if (natural > most) natural = most;
  if (fabs(wanted - (double)natural) < 2) return natural;
  double low = wanted - REACH < 0 ? 0 : wanted - REACH;
  size_t best = (size_t)low > most ? most : (size_t)low;
  float whole = sqrtf(strength(from + natural * 2));
  float score = -INFINITY;
  size_t start = best;
  for (size_t at_ = start; at_ <= (size_t)(wanted + REACH) && at_ <= most; at_ += 8) {
    // Close to where it should be: a drum that is late is heard as well as one that is torn.
    float off = (float)((double)at_ - wanted) / REACH;
    float s = alike(from + natural * 2, from + at_ * 2, 14) - 0.35f * whole * off * off;
    if (s > score) score = s, best = at_;
  }
  size_t rough = best;
  score = -INFINITY;
  for (size_t at_ = rough > 8 ? rough - 8 : 0; at_ <= rough + 8 && at_ <= most; at_++) {
    float s = alike(from + natural * 2, from + at_ * 2, 4);
    if (s > score) score = s, best = at_;
  }
  return best;
}

typedef struct {
  double from;      // the frame it begins at, in the song,
  double own;       // whose beats are so far apart,
  double wanted;    // and should be so far apart
  double glide;     // after so many of them
} Bend;

// Around each beat the song is as it was played, so that no drum is torn or moved; what is won or lost lies between them.
static constexpr double AHEAD = 2.2 * STEP, AFTER = 0.09;   // frames, and seconds

typedef struct {
  const Bend *bend;
  double after;
  int beat;         // the one before
  double out;       // is heard here
  double long_;     // so long until the next
} Walk;

static double beat_long(const Bend *bend, int beat) {
  double t = bend->glide > 0 ? fmin(1, (beat + 0.5) / bend->glide) : 1;
  return bend->own + (bend->wanted - bend->own) * t;
}

// Where in the song `out` is. Only ever asked further on.
static double walk_to(Walk *walk, double out, bool *strikes) {
  const Bend *bend = walk->bend;
  while (out >= walk->out + walk->long_) {
    walk->out += walk->long_;
    walk->long_ = beat_long(bend, ++walk->beat);
  }
  double in = out - walk->out;
  double left = walk->long_ - in;
  double here = bend->from + walk->beat * bend->own;
  *strikes = left > STEP && left <= 2.0 * STEP;            // the next beat is in the half of this piece that has no other under it
  if (in <= walk->after) return here + in;
  if (left <= AHEAD) return here + bend->own - left;
  double t = (in - walk->after) / (walk->long_ - walk->after - AHEAD);
  return here + walk->after + t * (bend->own - walk->after - AHEAD);
}

static void bend_time(const float *song, size_t song_frames, const Bend *bend, uint32_t rate, float *out, size_t frames) {
  Walk walk = {.bend = bend, .after = fmin(AFTER * rate, bend->own * 0.25), .long_ = beat_long(bend, 0)};
  size_t natural = (size_t)bend->from;
  for (size_t n = 0; n * STEP < frames; n++) {
    bool strikes = false;
    double wanted = walk_to(&walk, (double)(n * STEP), &strikes);
    size_t from = !n ? natural : strikes && wanted + PIECE < (double)song_frames ? (size_t)wanted : piece_near(song, song_frames, natural, wanted);
    for (size_t i = 0; i < PIECE && n * STEP + i < frames; i++) {
      if (from + i >= song_frames) break;
      float weight = n == 0 && i < STEP ? 1 : 0.5f - 0.5f * cosf((float)M_PI * (float)i / STEP);
      out[(n * STEP + i) * 2] += song[(from + i) * 2] * weight;
      out[(n * STEP + i) * 2 + 1] += song[(from + i) * 2 + 1] * weight;
    }
    natural = from + STEP;
  }
}

// ---- putting them together ------------------------------------------------------------------------

typedef struct { float b0, b1, b2, a1, a2; float z[2][2]; } Pole;

static Pole low_pass(double hz, uint32_t rate) {
  double w = 2 * M_PI * hz / rate;
  double alpha = sin(w) / (2 * M_SQRT1_2);
  double a0 = 1 + alpha;
  double b = (1 - cos(w)) / 2 / a0;
  return (Pole){(float)b, (float)(2 * b), (float)b, (float)(-2 * cos(w) / a0), (float)((1 - alpha) / a0), {{0}}};
}

static float through(Pole *p, int side, float x) {
  float y = p->b0 * x + p->z[side][0];
  p->z[side][0] = p->b1 * x - p->a1 * y + p->z[side][1];
  p->z[side][1] = p->b2 * x - p->a2 * y;
  return y;
}

static float ramp(double at_, double from, double to) {
  double t = to > from ? (at_ - from) / (to - from) : at_ >= to;
  t = t < 0 ? 0 : t > 1 ? 1 : t;
  return (float)(t * t * (3 - 2 * t));
}

// Two songs at once may be louder than there's room for: that is turned down before it comes, not cut off.
static void hold_down(float *stereo, size_t frames) {
  constexpr size_t BLOCK = 256;
  size_t blocks = frames / BLOCK + 2;
  float *gain = floats(blocks);
  for (size_t b = 0; b < blocks; b++) gain[b] = 1;
  for (size_t i = 0; i < frames; i++) {
    float peak = fmaxf(fabsf(stereo[2 * i]), fabsf(stereo[2 * i + 1]));
    if (peak * gain[i / BLOCK] > 0.98f) gain[i / BLOCK] = 0.98f / peak;
  }
  float *smooth = floats(blocks);
  for (size_t b = 0; b < blocks; b++) {
    float least = 1;
    for (size_t k = b > 4 ? b - 4 : 0; k <= b + 4 && k < blocks; k++) least = fminf(least, gain[k]);
    smooth[b] = least;
  }
  for (size_t b = 0; b < blocks; b++) {
    float sum = 0;
    float count = 0;
    for (size_t k = b > 3 ? b - 3 : 0; k <= b + 3 && k < blocks; k++) sum += smooth[k], count++;
    gain[b] = sum / count;
  }
  for (size_t i = 0; i < frames; i++) {
    float t = (float)(i % BLOCK) / (float)BLOCK;
    float g = gain[i / BLOCK] * (1 - t) + gain[i / BLOCK + 1] * t;
    stereo[2 * i] *= g;
    stereo[2 * i + 1] *= g;
  }
  free(gain);
  free(smooth);
}

static float loudness(const float *stereo, size_t from, size_t to, size_t frames) {
  if (to > frames) to = frames;
  double sum = 1e-9;
  for (size_t i = from; i < to; i += 2) sum += stereo[2 * i] * stereo[2 * i] + stereo[2 * i + 1] * stereo[2 * i + 1];
  return to > from ? (float)(10 * log10(sum / (double)(to - from))) : -90;
}

// How many bars the next song takes before it really starts: what it opens with belongs under the end of the other.
static int opening(const float *start, size_t frames, const Pulse *pulse, double downbeat) {
  double bar = pulse->period * BAR;
  double sum = 0;
  for (int n = 0; n < 9; n++) {
    size_t from = (size_t)(downbeat + bar * n);
    float level = loudness(start, from, (size_t)((double)from + bar), frames);
    if (n >= 1 && level > sum / n + 3.5) return n;
    sum += level;
  }
  return 0;
}

static bool on_the_beat(const float *end, size_t end_frames, const Pulse *a, const float *start, size_t start_frames, const Pulse *b, uint32_t rate, double shift, Mix *mix) {
  if (a->sure < ENOUGH || b->sure < ENOUGH) return false;
  // Half or twice as fast is the same beat.
  double own = a->period;
  double wanted = b->period;
  while (wanted / own > M_SQRT2) wanted /= 2;
  while (own / wanted > M_SQRT2) wanted *= 2;
  double bent = own / wanted;
  if (fabs(bent - 1) > 0.09) return false;
  double bar = wanted * BAR;
  double downbeat = b->beat;
  while (downbeat + 0.05 * rate < (double)b->first) downbeat += b->period * BAR;
  int bars = opening(start, start_frames, b, downbeat);
  // In bars of the first song.
  bars = bars ? (int)lround(bars * b->period / wanted) : 4;
  bars = bars < 2 ? 2 : bars > 8 ? 8 : bars;
  float same = 0;
  for (int n = 0; n < 12; n++) same += a->chroma[n] * b->chroma[n];
  if (same < 0.72f && bars > 2) bars = 2;                    // keys that don't go together, not for long
  // It is over with the last whole bar that is still as loud as the song.
  double own_bar = own * BAR;
  double over = a->beat + floor(((double)a->loud - a->beat) / own_bar + 0.25) * own_bar;
  double glide = 8;
  double from = 0;
  for (;; bars--) {
    from = over - bars * own_bar - glide * own;
    if (from >= rate || bars <= 2) break;
  }
  if (from < rate) return false;
  from += shift;
  if (from < 0) return false;
  Bend bend = {.from = floor(from), .own = own, .wanted = wanted, .glide = glide};
  double before = glide * (own + wanted) / 2;               // frames from there until the second's downbeat
  double together = bars * bar;
  double lead = downbeat - (double)b->first;                // what it has before its first bar
  double enters = before - lead;
  double skip = (double)b->first;
  if (enters < 0) skip -= enters, enters = 0;
  size_t frames = (size_t)(before + together);
  if (skip + (double)frames - enters + rate > (double)start_frames) return false;
  float *out = floats(frames * 2);
  bend_time(end, end_frames, &bend, rate, out, frames);
  double middle = before + together / 2;
  Pole low[4] = {low_pass(170, rate), low_pass(170, rate), low_pass(170, rate), low_pass(170, rate)};
  double beat = wanted;
  for (size_t i = 0; i < frames; i++) {
    double t = (double)i;
    float hands = ramp(t, middle - beat / 4, middle + beat / 4);             // the bass is one song's or the other's
    float leaves = 1 - ramp(t, middle, (double)frames);
    float comes = 0.55f * ramp(t, enters, enters + fmax(lead, beat)) + 0.45f * ramp(t, before, middle);
    double place = skip + t - enters;
    for (int side = 0; side < 2; side++) {
      float x = out[2 * i + side];
      float deep = through(&low[1], side, through(&low[0], side, x));
      float mixed = (x - deep) * leaves + deep * (1 - hands);
      if (t >= enters) {
        float y = start[2 * (size_t)place + (size_t)side];
        float under = through(&low[3], side, through(&low[2], side, y));
        mixed += (y - under) * comes + under * hands;
      }
      out[2 * i + side] = mixed;
    }
  }
  // The filters' own turn of phase is gone by the last beat: from there it is the second song as it is.
  size_t last = (size_t)(beat / 2);
  for (size_t i = frames - last; i < frames; i++) {
    float t = (float)(i - (frames - last)) / (float)last;
    size_t place = (size_t)(skip + (double)i - enters);
    for (int side = 0; side < 2; side++) out[2 * i + side] = out[2 * i + side] * (1 - t) + start[2 * place + (size_t)side] * t;
  }
  hold_down(out, frames);
  *mix = (Mix){
      .from = (size_t)bend.from,
      .sound = out,
      .frames = frames,
      .turn = (size_t)middle,
      .turn_at = (size_t)(skip + middle - enters),
      .next = (size_t)(skip + (double)frames - enters),
      .beats = (float)(together / wanted),
      .bent = (float)bent,
  };
  return true;
}

// Listens to what was made: how many frames the beats both make together are from the second's own. `sure` as a pulse's.
static double apart(const Mix *mix, const Pulse *b, uint32_t rate, float *sure) {
  size_t both = (size_t)((double)mix->beats * b->period);
  size_t at_ = both > mix->frames ? 0 : mix->frames - both;
  Pulse pulse = stream_pulse(mix->sound + at_ * 2, mix->frames - at_, rate, b->period);
  *sure = pulse.sure;
  double off = fmod((double)mix->turn_at - (double)mix->turn + (double)at_ + pulse.beat - b->beat, b->period);
  if (off > b->period / 2) off -= b->period;
  if (off < -b->period / 2) off += b->period;
  return off;
}

// Where the beats don't meet, it was the first song's that weren't where they seemed: once more, moved by so much.
static bool heard_to_meet(const float *end, size_t end_frames, const Pulse *a, const float *start, size_t start_frames, const Pulse *b, uint32_t rate, Mix *mix) {
  double shift = 0;
  for (int i = 0; i < 2; i++) {
    if (!on_the_beat(end, end_frames, a, start, start_frames, b, rate, shift, mix)) return false;
    float sure;
    double off = apart(mix, b, rate, &sure);
    if (fabs(off) < 0.015 * rate || (fabs(off) < 0.030 * rate && sure > 0)) return true;
    shift += off;
    free(mix->sound);
    *mix = (Mix){0};
  }
  return false;
}

// With no beat to go by the next begins while the last dies away, and nobody waits through silence.
static bool as_it_fades(const float *end, size_t end_frames, const Pulse *a, const float *start, size_t start_frames, const Pulse *b, uint32_t rate, Mix *mix) {
  double fade = (double)a->last - (double)a->loud;
  size_t silent = end_frames - a->last + b->first;
  double under = fade > rate ? fmin(fade * 0.6, 8.0 * rate) : fmin(fade * 0.5, rate / 4.0);
  if (under < rate / 50.0 && silent < rate / 4) return false;
  size_t from = a->last - (size_t)under;
  size_t frames = (size_t)under;
  if (b->first + frames >= start_frames || from == 0) return false;
  float *out = floats(frames * 2);
  size_t soft = rate / 100;
  for (size_t i = 0; i < frames; i++) {
    float leaves = 1 - ramp((double)i, (double)frames * 0.4, (double)frames);
    float comes = i < soft ? (float)i / (float)soft : 1;
    for (int side = 0; side < 2; side++) out[2 * i + side] = end[2 * (from + i) + side] * leaves + start[2 * (b->first + i) + side] * comes;
  }
  hold_down(out, frames);
  *mix = (Mix){.from = from, .sound = out, .frames = frames, .turn = frames / 2, .turn_at = b->first + frames / 2, .next = b->first + frames, .bent = 1};
  return true;
}

bool stream_mix(const float *end, size_t end_frames, const float *start, size_t start_frames, uint32_t rate, double known, Mix *mix) {
  *mix = (Mix){0};
  if (end_frames < rate * 4 || start_frames < rate * 4) return false;
  Pulse a = stream_pulse(end, end_frames, rate, known);
  Pulse b = stream_pulse(start, start_frames, rate, 0);
  if (a.last <= a.first || b.last <= b.first) return false;
  bool good = heard_to_meet(end, end_frames, &a, start, start_frames, &b, rate, mix) || as_it_fades(end, end_frames, &a, start, start_frames, &b, rate, mix);
  mix->period = b.sure > ENOUGH ? b.period : 0;
  return good;
}
