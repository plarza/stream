// The words of very many songs in very little room, searched as they lie there.
//
// A text is a row of words, and each word a code of one to four bytes: the commonest words the shortest. The last byte of a code is below `ends`,
// those before it are not, so that a word is found by looking for its bytes, anywhere, without unpacking anything. A line that was sung before is
// only its number, a text that another song has too is only once there. Times are differences, as few bits as they take.
//
// One file, read where it lies (mmap), and beside it one of what came since, which goes into the first when there is a quarter as much of it.
// Safe from any thread.
#pragma once
#include "stream_core.h"
#include "base/base.h"

typedef struct Verses Verses;
Verses *verses_open(const char *path);          // never NULL; a broken file is an empty one
void verses_close(Verses *verses);

// What is known of a song. `lyrics` NULL: that there are none, as of `at` (Unix seconds).
void verses_put(Verses *verses, AzaStr song, const StreamLyrics *lyrics, int64_t at);
typedef enum { VERSES_UNKNOWN, VERSES_NONE, VERSES_FOUND } VersesState;
VersesState verses_get(Verses *verses, AzaStr song, AzaArena *arena, StreamLyrics *lyrics, int64_t *none_at);
bool verses_has(Verses *verses, AzaStr song);   // found, or none

typedef struct {
  const char *const *songs;                     // all that have this text
  uint32_t song_count;
  const char *line;                             // the one that fits best
  int64_t start_ms;                             // of the first of these songs; -1: not timed
  uint8_t marks[8][2];                          // what of it was looked for: from and to, in bytes
  uint32_t mark_count;
  float score;                                  // 1: every word, in order, side by side
} Verse;
// The best first. The last word may be only begun, a word may be a letter off, and some may be missing.
size_t verses_find(Verses *verses, AzaArena *arena, const char *query, Verse *found, size_t most);

typedef struct { uint32_t songs, none, texts, words; uint64_t raw, text, times, all; } VersesSize;   // bytes; `raw` as plain text
VersesSize verses_size(Verses *verses);
void verses_pack(Verses *verses);               // now, whether or not it is time
