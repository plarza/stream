// Stream's core through what the apps call. Each device is a real core with its own library, over the small library
// in tests/library. Devices of one person share a journal in memory that behaves as the aza node does. Spotify,
// SoundCloud, Last.fm and LRCLIB are invented (core/fake.c), as is Spotify's streaming (core/device.c). There's no
// audio device: a test pulls the sound itself.
//
// `core` runs all of them, several at a time, each in a process of its own; `core <name>` one, here.
#include "core/fake.c"
//
#include "core/device.c"
//
#include "core/library.c"
//
#include "core/playing.c"
//
#include "core/playlists.c"
//
#include "core/services.c"
//
#include "core/sharing.c"
//
#include "core/importing.c"
//
#include "core/held.c"
//
#include "core/waiting.c"

#include <spawn.h>
#include <sys/wait.h>

#define TEST(name) {#name, name}
static const struct {
  const char *name;
  void (*test)(void);
} TESTS[] = {
    WAITING_TESTS, IMPORTING_TESTS, LIBRARY_TESTS, PLAYING_TESTS, PLAYLISTS_TESTS, SERVICES_TESTS, SHARING_TESTS, HELD_TESTS,
};
enum { COUNT_OF_TESTS = sizeof TESTS / sizeof *TESTS, AT_ONCE = 6 };

extern char **environ;

static int run_one(const char *name) {
  for (int i = 0; i < COUNT_OF_TESTS; i++) {
    if (strcmp(TESTS[i].name, name) != 0) continue;
    uint64_t since = aza_ticks_ms();
    TESTS[i].test();
    printf("%s %s (%d checks, %llu ms)\n", aza_failures ? "FAIL" : "ok  ", name, aza_checks, aza_ticks_ms() - since);
    return aza_failures ? 1 : 0;
  }
  fprintf(stderr, "no test %s\n", name);
  return 1;
}

int main(int count, char **words) {
  if (count > 1) return run_one(words[1]);
  int failed = 0;
  int running = 0;
  uint64_t since = aza_ticks_ms();
  for (int next = 0; next < COUNT_OF_TESTS || running;) {
    if (next < COUNT_OF_TESTS && running < AT_ONCE) {
      pid_t child;
      char *const arguments[] = {words[0], (char *)TESTS[next++].name, NULL};
      if (posix_spawn(&child, words[0], NULL, NULL, arguments, environ) == 0) running++;
      else failed++;
      continue;
    }
    int status = 0;
    pid_t child = wait(&status);
    running--;
    if (status) failed++;
    if (WIFSIGNALED(status)) printf("FAIL: process %d ended by signal %d\n", child, WTERMSIG(status));
  }
  printf("%d tests, %d failed, %llu ms\n", COUNT_OF_TESTS, failed, aza_ticks_ms() - since);
  return failed != 0;
}
