// `bench <scene> <data folder> [music folder]`: a line of JSON. The same scenes were run by the
// Rust core. `open`, `lists`, `search`, `play`, `shape`.

#include <dispatch/dispatch.h>
#include <libproc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <unistd.h>

#include "model.h"

static StreamCore *core;
static dispatch_semaphore_t woken;
static bool opened;

static double now_ms(void) {
  return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6;
}

static void wake(void *context) {
  (void)context;
  dispatch_semaphore_signal(woken);
}

static void did_open(void *context, const StreamAnswer *answer) {
  (void)context;
  if (answer->error != STREAM_OK) {
    fprintf(stderr, "it doesn't open: %s\n", answer->message);
    exit(1);
  }
  opened = true;
}

// Lets the core say what it has to until something is so, without a busy wait in between.
#define UNTIL(so)                                                                      \
  do {                                                                                 \
    stream_deliver(core);                                                              \
    if (so) break;                                                                     \
    dispatch_semaphore_wait(woken, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_MSEC));   \
  } while (true)

static double cpu_seconds(void) {
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  return (double)(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) + (double)(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}

// What Activity Monitor calls memory.
static double footprint_mb(void) {
  struct rusage_info_v4 info;
  proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&info);
  return (double)info.ri_phys_footprint / 1048576;
}

static int by_size(const void *a, const void *b) {
  double x = *(const double *)a;
  double y = *(const double *)b;
  return (x > y) - (x < y);
}

static uint32_t count_of(const StreamRows *rows) {
  uint32_t count = rows ? rows->count : 0;
  stream_release(rows);
  return count;
}

static void bench_open(double began, double open_ms) {
  const StreamHome *home = stream_home(core);
  StreamShelf *shelf = stream_shelf_open(core, STREAM_PLAYLISTS, NULL);
  const StreamItems *items;
  UNTIL((items = stream_shelf(shelf)));
  double first = now_ms() - began;
  printf("{\"open_ms\":%.2f,\"first_screen_ms\":%.2f,\"home\":%u,\"rows\":%u}\n", open_ms, first, home ? home->recents.count + home->pins.count : 0,
         items->count);
}

static void bench_lists(void) {
  double all[32];
  uint32_t songs = 0;
  for (int i = 0; i < 32; i++) {
    double began = now_ms();
    // Other words each time, which find the same, so that none is there already.
    char find[33] = {0};
    memset(find, ' ', (size_t)i + 1);
    StreamOrder order = {.find = find};
    StreamSongs *list = stream_songs_open(core, (StreamList){.kind = STREAM_UPLOADS}, order);
    UNTIL(stream_songs_generation(list) > 0);
    all[i] = now_ms() - began;
    songs = count_of(stream_songs(list));
    stream_songs_close(list);
  }
  qsort(all, 32, sizeof *all, by_size);
  printf("{\"list_ms\":%.3f,\"songs\":%u}\n", all[16], songs);
}

static void bench_search(void) {
  static const char *const words[] = {"kanye west", "midnight", "radiohead creep", "the sound of"};
  static double all[1024];
  size_t count = 0;
  uint64_t found = 0;
  // As in the app, which goes on once it has shown itself: every song in a list can be found from then on.
  stream_start(core);
  for (int i = 0; i < 64; i++) {
    stream_deliver(core);
    usleep(16000);
  }
  StreamSearch *search = stream_search_open(core);
  for (int round = 0; round < 4; round++) {
    for (size_t w = 0; w < 4; w++) {
      for (size_t n = 1; n <= strlen(words[w]); n++) {
        char typed[32] = {0};
        memcpy(typed, words[w], n);
        double began = now_ms();
        uint64_t asked = stream_search_for(search, typed, STREAM_FIND_ALL);
        const StreamResults *results = NULL;
        UNTIL((stream_release(results), results = stream_search(search)) && results->asked == asked);
        all[count++] = now_ms() - began;
        found += results->items.count;
        stream_release(results);
      }
    }
  }
  stream_search_close(search);
  qsort(all, count, sizeof *all, by_size);
  printf("{\"key_ms\":%.3f,\"worst_ms\":%.3f,\"found\":%llu}\n", all[count / 2], all[count - 1], found);
}

static bool scanned(void) {
  const StreamFiles *files = stream_files(core);
  bool done = files && !files->scanning;
  stream_release(files);
  return done;
}

// How long until a song nobody listened to yet is seen whole.
static void bench_shape(const char *music) {
  stream_start(core);
  stream_set_music_folders(core, &music, 1);
  StreamSongs *list = stream_songs_open(core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0});
  UNTIL(count_of(stream_songs(list)) > 0 && scanned());
  const StreamRows *rows = stream_songs(list);
  printf("{\"shapes\":[");
  for (uint32_t i = 0; i < rows->count && i < 16; i++) {
    const StreamTrack *track = rows->rows[i].track;
    double began = now_ms(), cpu = cpu_seconds();
    const StreamShape *shape = NULL;
    UNTIL((shape = stream_shape(core, track)));
    printf("%s{\"quality\":\"%s\",\"seconds\":%u,\"ms\":%.1f,\"cpu_ms\":%.1f}", i ? "," : "", track->quality, track->duration_ms / 1000, now_ms() - began, (cpu_seconds() - cpu) * 1e3);
    stream_release(shape);
  }
  printf("]}\n");
  stream_release(rows);
  stream_songs_close(list);
}

static void bench_play(const char *music) {
  enum { FRAMES = 4096, RATE = 48000 };
  stream_start(core);
  stream_set_music_folders(core, &music, 1);
  StreamSongs *list = stream_songs_open(core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0});
  UNTIL(count_of(stream_songs(list)) > 0 && scanned());
  stream_songs_close(list);
  stream_set_device(core, RATE, 0);
  stream_play(core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0}, 0, NULL, false, NULL, NULL);
  static float left[FRAMES];
  static float right[FRAMES];
  uint64_t real = 0;
  double began = now_ms();
  double before = cpu_seconds();
  // The first second is starting up.
  for (int i = 0; i < 17 * RATE / FRAMES; i++) {
    if (i == RATE / FRAMES) {
      began = now_ms();
      before = cpu_seconds();
    }
    stream_deliver(core);
    real += stream_render(core, left, right, FRAMES);
    usleep((useconds_t)((uint64_t)FRAMES * 1000000 / RATE));
  }
  double took = (now_ms() - began) / 1000;
  printf("{\"cpu_percent\":%.3f,\"memory_mb\":%.1f,\"frames\":%llu,\"missed\":%llu}\n", (cpu_seconds() - before) / took * 100, footprint_mb(), real, stream_missed(core));
}

int main(int count, char **args) {
  if (count < 3) return 1;
  static const char *const names[] = {"spotify-accounts", "spotify", "spotify-ap", "soundcloud", "soundcloud-api", "lyrics", "lastfm", "old-node"};
  StreamInstead instead[8];
  for (int i = 0; i < 8; i++) instead[i] = (StreamInstead){names[i], "http://127.0.0.1:9"};
  char data[1024];
  char cache[1024];
  snprintf(data, sizeof data, "%s/data", args[2]);
  snprintf(cache, sizeof cache, "%s/cache", args[2]);
  woken = dispatch_semaphore_create(0);
  StreamConfig config = {.data = data, .cache = cache, .instead = instead, .instead_count = 8};
  StreamListener listener = {.wake = wake};
  double began = now_ms();
  core = stream_open(&config, &listener, did_open, NULL);
  UNTIL(opened);
  double open_ms = now_ms() - began;
  if (strcmp(args[1], "open") == 0) bench_open(began, open_ms);
  if (strcmp(args[1], "lists") == 0) bench_lists();
  if (strcmp(args[1], "search") == 0) bench_search();
  if (strcmp(args[1], "shape") == 0 && count > 3) bench_shape(args[3]);
  if (strcmp(args[1], "play") == 0 && count > 3) bench_play(args[3]);
  fflush(stdout);
  _exit(0);
}
