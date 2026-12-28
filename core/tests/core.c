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

#include "tests/aside.h"

#define TEST(name) ASIDE(name)

int main(int count, char **words) {
  static const Aside ALL[] = {
      WAITING_TESTS, IMPORTING_TESTS, LIBRARY_TESTS, PLAYING_TESTS, PLAYLISTS_TESTS, SERVICES_TESTS, SHARING_TESTS, HELD_TESTS,
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
