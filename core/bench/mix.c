// `mix <song> <song> ... [-o folder]`: the beat it hears at the end and the start of each, and how each goes into the next.
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include "sound/inside.h"
#include "sound/mix.h"
typedef struct { float *a, *b; size_t na, nb; const char *name; uint32_t rate; } Song;
enum { S = 40 };
static bool load(const char *path, Song *s) {
  AzaError e = {0};
  StreamBytes *bytes = stream_open_file(path, &e);
  const char *dot = strrchr(path, '.');
  StreamDecoder *d = bytes ? stream_decoder_open(bytes, dot ? dot + 1 : "", &e) : NULL;
  if (!d) { fprintf(stderr, "%s: %s\n", path, e.message); return false; }
  uint32_t rate = s->rate = stream_decoder_rate(d), ch = stream_decoder_channels(d);
  size_t room = 1 << 20, n = 0, got; float *all = malloc(room * 8); const float *f;
  while ((f = stream_decoder_next(d, &got, &e))) {
    while (n + got > room) all = realloc(all, (room *= 2) * 8);
    for (size_t i = 0; i < got; i++, n++) all[2*n] = f[i*ch], all[2*n+1] = f[i*ch + (ch > 1)];
  }
  stream_decoder_close(d);
  s->na = s->nb = n < rate * S ? n : rate * S;
  s->b = malloc(s->nb * 8); memcpy(s->b, all, s->nb * 8);
  s->a = malloc(s->na * 8); memcpy(s->a, all + (n - s->na) * 2, s->na * 8);
  free(all); s->name = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
  return n > rate * 8;
}
static void wav(const char *path, const float *x, size_t n, uint32_t rate) {
  FILE *f = fopen(path, "wb"); uint32_t bytes = (uint32_t)(n * 8), v[] = {36 + bytes, 16, 2 << 16 | 3, rate, rate * 8, 32 << 16 | 8, bytes};
  fwrite("RIFF", 4, 1, f); fwrite(v, 4, 1, f); fwrite("WAVEfmt ", 8, 1, f); fwrite(v + 1, 20, 1, f); fwrite("data", 4, 1, f); fwrite(v + 6, 4, 1, f); fwrite(x, 8, n, f); fclose(f);
}
int main(int c, char **v) {
  const char *out = NULL; Song songs[64]; int n = 0;
  for (int i = 1; i < c && n < 64; i++) { if (!strcmp(v[i], "-o")) out = v[++i]; else if (load(v[i], &songs[n])) n++; }
  for (int i = 0; i < n; i++) {
    Song *s = songs + i; Pulse a = stream_pulse(s->b, s->nb, s->rate, 0), b = stream_pulse(s->a, s->na, s->rate, a.sure > .45 ? a.period : 0);
    printf("%-44.44s starts %6.2f bpm %.2f from %.2f | ends %6.2f bpm %.2f loud to -%.1f last -%.1f\n", s->name, 60.0 * s->rate / a.period, a.sure, (double)a.first / s->rate, 60.0 * s->rate / b.period, b.sure, (double)(s->na - b.loud) / s->rate, (double)(s->na - b.last) / s->rate);
  }
  for (int i = 0; i < n; i++) for (int j = 0; j < n; j++) {
    if (i == j || songs[i].rate != songs[j].rate) continue;
    Song *s = songs + i, *t = songs + j; Mix m;
    uint64_t began = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    Pulse own = stream_pulse(s->b, s->nb, s->rate, 0); bool good = stream_mix(s->a, s->na, t->b, t->nb, s->rate, own.sure > .45 ? own.period : 0, &m);
    double ms = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - began) / 1e6;
    if (!good) { printf("  %.20s > %.20s: one after the other\n", s->name, t->name); continue; }
    if (m.beats > 0) {                                        // what both make together keeps the second's time, on the second's beat
      size_t both = (size_t)(m.beats * m.period), at = both > m.frames ? 0 : m.frames - both;
      Pulse p = stream_pulse(m.sound + at * 2, m.frames - at, s->rate, m.period), b = stream_pulse(t->b, t->nb, s->rate, 0);
      double in_b = (double)m.turn_at + ((double)at + p.beat - (double)m.turn), off = fmod(in_b - b.beat, b.period);
      if (off > b.period / 2) off -= b.period;
      if (off < -b.period / 2) off += b.period;
      printf("  [%4.0f ms off, %.2f sure]", off * 1000 / s->rate, p.sure);
    }
    printf("  %.20s > %.20s: %.0f beats, %.1f%% bent, %.1f s, from -%.1f s, next at %.1f (%.0f ms)\n", s->name, t->name, m.beats, (m.bent - 1) * 100, (double)m.frames / s->rate, (double)(s->na - m.from) / s->rate, (double)m.next / s->rate, ms);
    if (out) {
      size_t lead = m.from < s->rate * 6 ? m.from : s->rate * 6, tail = s->rate * 8; if (m.next + tail > t->nb) tail = t->nb - m.next;
      float *x = malloc((lead + m.frames + tail) * 8); memcpy(x, s->a + (m.from - lead) * 2, lead * 8); memcpy(x + lead * 2, m.sound, m.frames * 8); memcpy(x + (lead + m.frames) * 2, t->b + m.next * 2, tail * 8);
      char p[512]; snprintf(p, 512, "%s/%02d-%02d.wav", out, i, j); wav(p, x, lead + m.frames + tail, s->rate); free(x);
    }
    free(m.sound);
  }
}
