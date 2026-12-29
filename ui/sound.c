// What is heard, for what moves with it: the player's colours, and the bars beside a song.
#include "app.h"

enum { N = 2048 };
Heard heard;
static uint32_t wanted;                                       // the frame that last looked
static uint32_t frame_no;
static bool watching;

// In place, real and imaginary by turns.
static void fft(float *re, float *im) {
  static float c[N / 2], s[N / 2];
  if (!c[0])
    for (int i = 0; i < N / 2; i++) c[i] = cosf(2 * PI * i / N), s[i] = -sinf(2 * PI * i / N);
  for (int i = 1, j = 0; i < N; i++) {
    int bit = N >> 1;
    for (; j & bit; bit >>= 1) j ^= bit;
    j ^= bit;
    if (i >= j) continue;
    float a = re[i], b = im[i];
    re[i] = re[j], im[i] = im[j];
    re[j] = a, im[j] = b;
  }
  for (int size = 2; size <= N; size *= 2)
    for (int from = 0, half = size / 2, step = N / size; from < N; from += size)
      for (int k = 0; k < half; k++) {
        int a = from + k, b = a + half;
        float x = re[b] * c[k * step] - im[b] * s[k * step], y = re[b] * s[k * step] + im[b] * c[k * step];
        re[b] = re[a] - x, im[b] = im[a] - y;
        re[a] += x, im[a] += y;
      }
}

static float follow(float at, float to, float up, float down, float dt) { return toward(at, to, dt, to > at ? up : down); }

const Heard *hear(void) {
  wanted = frame_no;
  return &heard;
}

void hear_step(float dt, bool playing) {
  frame_no++;
  bool on_ = playing && wanted + 8 > frame_no && frame_no > 8;
  if (on_ != watching) stream_watch(core, watching = on_);
  if (wanted + 8 < frame_no) memset(heard.voice, 0, sizeof heard.voice);   // nobody saw it go out
  if (dt <= 0 || wanted + 8 < frame_no) return;
  static float peak = -30, ceiling = .4f, slow, all[STREAM_HEARD], re[N], im[N];
  float bands[HEARD_BANDS] = {}, bass = 0, loud = 0;
  if (on_) {
    stream_heard(core, all);
    for (int i = 0; i < N; i++) re[i] = all[STREAM_HEARD - N + i] * (.5f - .5f * cosf(2 * PI * i / (N - 1))), im[i] = 0;
    fft(re, im);
    float most = -120, db[HEARD_BANDS];
    for (int b = 0; b < HEARD_BANDS; b++) {                   // 35 Hz to 16 kHz, evenly in pitch, 3 dB an octave up so that the highs aren't lost
      float low = 35 * powf(16000 / 35.f, (float)b / HEARD_BANDS), high = 35 * powf(16000 / 35.f, (b + 1.f) / HEARD_BANDS), sum = 0;
      int a = (int)fmaxf(1, low / 48000 * N), z = (int)fmaxf(a + 1, high / 48000 * N);
      for (int i = a; i < z && i < N / 2; i++) sum += re[i] * re[i] + im[i] * im[i];
      db[b] = 10 * log10f(sum / (z - a) + 1e-9f) + 3 * log2f(low / 35);
      most = fmaxf(most, db[b]);
    }
    peak = fmaxf(most, peak - 6 * dt);                        // so that a quiet song fills it too
    for (int b = 0; b < HEARD_BANDS; b++) {
      bands[b] = clampf((db[b] - peak + 42) / 42, 0, 1);
      loud += bands[b] / HEARD_BANDS;
      if (b < 12) bass += bands[b] / 12;
    }
  }
  for (int b = 0; b < HEARD_BANDS; b++) heard.band[b] = follow(heard.band[b], bands[b], 28, 7, dt);
  // Four voices, and how loud each was at every hundred-and-twenty-eighth of a second: that is what goes out from the record.
  static float at[AZ_VOICES], now[AZ_VOICES];
  float then = floorf(heard.since);
  heard.since += dt * 128;
  int steps = (int)(floorf(heard.since) - then);
  if (heard.since >= 4096) heard.since -= 4096;
  if (steps > 16) steps = 16;
  float was[AZ_VOICES];
  memcpy(was, now, sizeof now);
  for (int k = 0; k < AZ_VOICES; k++) {
    enum { EACH = HEARD_BANDS / AZ_VOICES };
    float sum = 0, most = 0;
    for (int b = k * EACH; b < (k + 1) * EACH; b++) sum += bands[b] / EACH, most = fmaxf(most, bands[b]);
    at[k] = follow(at[k], powf(sum * .6f + most * .4f, 2), 40, 6, dt);   // what is loud stands out, and what is quiet lies flat
    now[k] = toward(now[k], at[k], dt, 24);                   // and it swells, it doesn't jump
    if (steps) memmove(heard.voice[k] + steps, heard.voice[k], (AZ_AGO - steps) * sizeof(float));
    for (int i = 0; i < steps; i++) heard.voice[k][i] = mixf(now[k], was[k], (float)i / steps);
  }
  ceiling = fmaxf(loud, fmaxf(ceiling - .06f * dt, .25f));
  heard.energy = follow(heard.energy, on_ ? fminf(loud / ceiling, 1) : 0, 8, 2.5f, dt);
  slow = toward(slow, bass, dt, 4);
  heard.kick = fmaxf(heard.kick * expf(-6 * dt), clampf((bass - slow) * 5, 0, 1));
  heard.flow = fmodf(heard.flow + dt * (.35f + 1.4f * heard.energy), 256 * PI);
}
