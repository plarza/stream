// Every song in any of your playlists, albums and lists, and the albums and artists they name, to be found by their
// words. The library's own index (`names`) has what you saved or made: this has the rest. It's in memory, built
// once behind the first screen, and kept up from the rows that changed.
#pragma once

#include "library.h"

typedef struct StreamHeld StreamHeld;
StreamHeld *stream_held_new(void);
void stream_held_free(StreamHeld *held);

// Reads all of it, beside what's there until it's done. False when it was called off or couldn't be read.
bool stream_held_build(StreamHeld *held, StreamLibrary *lib, AzaCancel *cancel);
// Takes up what these rows are now: of `lists`, `albums`, `entries` and `tracks`. Not two at once, nor beside a build.
bool stream_held_take(StreamHeld *held, StreamLibrary *lib, const AzaRow *rows, size_t count, AzaCancel *cancel);
extern const char *const stream_held_tables[4];

// Adds what has these words, the best first, `limit` at most, that isn't in `out` already. From any thread.
void stream_held_search(StreamHeld *held, AzaDb *db, AzaArena *arena, const char *typed, StreamFilter filter, uint32_t off, uint32_t limit, StreamItemList *out);

typedef struct {
  size_t songs;
  size_t others;  // albums and artists
  size_t bytes;   // of memory, all of it
} StreamHeldSize;
StreamHeldSize stream_held_size(StreamHeld *held);
