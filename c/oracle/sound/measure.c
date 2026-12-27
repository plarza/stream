// The C's side of the oracle's numbers: `measure speed <file>`, `measure play <file> <seconds> <rate>`.
// Built with: make -s build/release/libstream.a, then clang -std=gnu23 -O2 -I. -I<aza> oracle/sound/measure.c …
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>

#include "sound/sound.h"

static double processor(void) {
  struct rusage use;
  getrusage(RUSAGE_SELF, &use);
  return (double)(use.ru_utime.tv_sec + use.ru_stime.tv_sec) * 1e3 + (double)(use.ru_utime.tv_usec + use.ru_stime.tv_usec) / 1e3;
}

static void speed(const char *path) {
  double best = 1e9;
  double seconds = 0;
  for (int i = 0; i < 4; i++) {
    double since = processor();
    StreamDecoder *decoder = stream_decoder_open(stream_open_file(path, NULL), "", NULL);
    size_t frames = 0;
    size_t all = 0;
    while (stream_decoder_next(decoder, &frames, NULL)) all += frames;
    seconds = (double)all / stream_decoder_rate(decoder);
    stream_decoder_close(decoder);
    double took = processor() - since;
    if (took < best) best = took;
  }
  printf("%.0f\n", seconds / best * 1e3);
}

static bool open_song(void *path, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  (void)track;
  (void)cancel;
  *opened = (StreamOpened){.bytes = stream_open_file(path, error), .gain = stream_gain_none};
  return opened->bytes;
}

static void play(char *path, uint32_t seconds, uint32_t rate) {
  StreamSupply supply = {.context = path, .open = open_song};
  StreamPlaying *playing = stream_playing_new(&supply, NULL, NULL);
  const StreamTrack *tracks[64];
  for (int i = 0; i < 64; i++) tracks[i] = stream_track_copy(&(StreamTrack){.id = 1, .title = "", .artist = "", .album = "", .quality = "", .duration_ms = 20000});
  stream_playing_set_device(playing, rate, 0);
  stream_playing_play(playing, tracks, 64, 0, NULL, 0, false);
  float left[4096];
  float right[4096];
  aza_sleep(NULL, 512);
  uint64_t start = aza_ticks_ms();
  double since = processor();
  struct rusage before;
  getrusage(RUSAGE_SELF, &before);
  for (uint64_t i = 0; i * 4096 < (uint64_t)seconds * rate; i++) {
    stream_playing_render(playing, left, right, 4096);
    uint64_t next = start + (i + 1) * 4096 * 1000 / rate;
    uint64_t now = aza_ticks_ms();
    if (next > now) aza_sleep(NULL, (uint32_t)(next - now));
  }
  struct rusage use;
  getrusage(RUSAGE_SELF, &use);
  printf("%.1f ms of processor in %u s, %ld wakes, %.1f MiB at the most, %llu frames missed\n", processor() - since, seconds, use.ru_nvcsw - before.ru_nvcsw, (double)use.ru_maxrss / (1 << 20),
         stream_playing_missed(playing));
}

int main(int count, char **arguments) {
  if (count == 3) speed(arguments[2]);
  if (count == 5) play(arguments[2], (uint32_t)atoi(arguments[3]), (uint32_t)atoi(arguments[4]));
  return 0;
}
