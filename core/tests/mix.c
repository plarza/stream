// One song into the next: that the beat is found, that both meet on it, and that nothing is heard of the seam.
#include "tests/test.h"

#include <math.h>

#include "sound/mix.h"

static constexpr int RATE = 48000;

// A drum on every beat, deeper on the first of a bar, and something quick between; `pitch` tells the songs apart.
static float *drums(double seconds, double bpm, double offset, float pitch, float fade_from, size_t *frames) {
  *frames = (size_t)(seconds * RATE);
  float *out = AZA_ARRAY(float, *frames * 2);
  double period = 60 / bpm;
  for (size_t i = 0; i < *frames; i++) {
    double t = (double)i / RATE - offset;
    if (t < 0) continue;
    double n = floor(t / period);
    double in = t - n * period;
    double quick = fmod(t, period / 2);
    bool down = fmod(n, 4) == 0;
    double x = (down ? 0.6 : 0.3) * sin(2 * M_PI * 60 * in) * exp(-in * 14);
    if (in < .25) x += 0.25 * sin(2 * M_PI * pitch * in) * exp(-in * 60);  // later it is too quiet to count
    if (quick < .0625) x += 0.05 * sin(2 * M_PI * 7000 * quick) * exp(-quick * 200);
    double left = seconds - (double)i / RATE;
    if (fade_from > 0 && left < fade_from) x *= left / fade_from;
    out[2 * i] = out[2 * i + 1] = (float)x;
  }
  return out;
}

static void the_beat_is_found_to_a_thousandth(void) {
  static const double tempos[] = {72, 90.5, 100, 118.3, 124, 140, 174};
  for (size_t i = 0; i < 7; i++) {
    size_t frames;
    float *song = drums(32, tempos[i], 0.37, 900, 0, &frames);
    Pulse pulse = stream_pulse(song, frames, RATE, 0);
    double bpm = 60.0 * RATE / pulse.period;
    while (bpm < tempos[i] / 1.4) bpm *= 2;
    while (bpm > tempos[i] * 1.4) bpm /= 2;
    CHECK(fabs(bpm / tempos[i] - 1) < 0.001);
    CHECK(pulse.sure > 0.6f);
    // On a beat, to a hundredth of a second.
    double off = fmod((pulse.beat / RATE - 0.37) / (60 / tempos[i]) + 8, 1);
    CHECK(fmin(off, 1 - off) * 60 / tempos[i] < 0.012);
    free(song);
  }
}

// Where a drum of this pitch strikes near `about`: where the most of it begins.
static double strikes(const float *stereo, size_t frames, double about, double pitch) {
  double best = 0;
  double place = 0;
  double before = 0;
  for (double at = about - 0.08; at < about + 0.08; at += 0.001) {
    double real = 0;
    double imaginary = 0;
    size_t from = (size_t)(at * RATE);
    for (size_t i = from; i < from + 480 && i < frames; i++) {
      real += stereo[2 * i] * cos(2 * M_PI * pitch * (double)i / RATE);
      imaginary += stereo[2 * i] * sin(2 * M_PI * pitch * (double)i / RATE);
    }
    double now = hypot(real, imaginary);
    if (now - before > best) best = now - before, place = at + 0.01;
    before = now;
  }
  return place;
}

static void both_play_on_the_same_beat(size_t i) {
  static const double tempos[][2] = {{120, 126}, {126, 120}, {100, 100}, {140, 148}, {87, 174}};
  {
    size_t a_frames;
    size_t b_frames;
    float *a = drums(40, tempos[i][0], 0.21, 900, 3, &a_frames);
    float *b = drums(40, tempos[i][1], 0.43, 2300, 0, &b_frames);
    Mix mix;
    CHECK(stream_mix(a, a_frames, b, b_frames, RATE, 0, &mix));
    CHECK(mix.beats >= 7);
    CHECK(mix.frames && mix.from < a_frames && mix.next < b_frames);
    // After the bass changed hands, while the first is still heard: each strike of the one is one of the other's.
    double period = 60 / tempos[i][1];
    double turn = (double)mix.turn / RATE;
    double b_at = (double)mix.turn_at / RATE;
    double first = ceil((b_at - 0.43) / period) * period + 0.43 - b_at + turn;
    // At half the tempo only every other one is a strike of the first song's.
    for (int k = -2; k < 2; k += i == 4 ? 2 : 1) {
      double own = strikes(mix.sound, mix.frames, first + k * period, 900);
      double next = strikes(mix.sound, mix.frames, first + k * period, 2300);
      CHECK(fabs(own - next) < 0.012);
    }
    float peak = 0;
    float worst = 0;
    for (size_t f = 0; f < mix.frames * 2; f++) peak = fmaxf(peak, fabsf(mix.sound[f]));
    CHECK(peak <= 1);
    // At both ends it is the song itself, to the frame.
    for (size_t f = 0; f < 400; f++) worst = fmaxf(worst, fabsf(mix.sound[f] - a[mix.from * 2 + f]));
    CHECK(worst < 0.02f);
    CHECK(fabsf(mix.sound[mix.frames * 2 - 2] - b[mix.next * 2 - 2]) < 0.01f);
    free(mix.sound);
    free(a);
    free(b);
  }
}

static void a_faster_song_comes_in_on_the_beat(void) { both_play_on_the_same_beat(0); }
static void a_slower_song_comes_in_on_the_beat(void) { both_play_on_the_same_beat(1); }
static void a_song_as_fast_comes_in_on_the_beat(void) { both_play_on_the_same_beat(2); }
static void quick_songs_meet_on_the_beat(void) { both_play_on_the_same_beat(3); }
static void a_song_twice_as_fast_comes_in_on_the_beat(void) { both_play_on_the_same_beat(4); }

static void songs_that_dont_go_together_arent_forced(void) {
  size_t a_frames;
  size_t b_frames;
  float *a = drums(40, 100, 0.2, 900, 6, &a_frames);
  float *b = drums(40, 118, 0.8, 2300, 0, &b_frames);
  Mix mix;
  CHECK(stream_mix(a, a_frames, b, b_frames, RATE, 0, &mix));
  CHECK(mix.beats == 0);
  CHECK(mix.frames < RATE * 8);
  CHECK(mix.next > RATE / 2);  // not through the silence it begins with
  free(mix.sound);
  // One that ends at once goes straight into one that begins at once.
  float *cold = drums(40, 100, 0, 900, 0, &a_frames);
  float *now = drums(40, 118, 0, 2300, 0, &b_frames);
  if (stream_mix(cold, a_frames, now, b_frames, RATE, 0, &mix)) CHECK(mix.frames < RATE);
  free(mix.sound);
  float *nothing = AZA_ARRAY(float, RATE * 20);
  CHECK(!stream_mix(nothing, RATE * 10, now, b_frames, RATE, 0, &mix));
  CHECK(!stream_mix(cold, RATE, now, b_frames, RATE, 0, &mix));
  free(nothing);
  free(cold);
  free(now);
  free(a);
  free(b);
}

#include "tests/aside.h"

int main(int count, char **words) {
  static const Aside ALL[] = {
      ASIDE(the_beat_is_found_to_a_thousandth),
      ASIDE(a_faster_song_comes_in_on_the_beat),
      ASIDE(a_slower_song_comes_in_on_the_beat),
      ASIDE(a_song_as_fast_comes_in_on_the_beat),
      ASIDE(quick_songs_meet_on_the_beat),
      ASIDE(a_song_twice_as_fast_comes_in_on_the_beat),
      ASIDE(songs_that_dont_go_together_arent_forced),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
