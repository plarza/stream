// What the services share among themselves.
#pragma once

#include <stdlib.h>

#include "services.h"

// ---- threads --------------------------------------------------------------------------------------

// The threads of everything here, made when first needed. Whoever has something run waits for its end.
AzaPool *stream_services_pool(void);
// Calls `work` for 0 to `count`, so many at the same time, and waits for all.
void stream_each(size_t count, size_t width, void (*work)(void *context, size_t place), void *context);

// One at a time, and waiting for the turn can be cancelled.
typedef AzaSignal StreamTurn;
StreamTurn *stream_turn_new(void);
bool stream_turn_take(StreamTurn *turn, AzaCancel *cancel, AzaError *error);
void stream_turn_give(StreamTurn *turn);

// ---- JSON as serde_json has it ----------------------------------------------------------------------

uint64_t stream_json_uint(const AzaJson *value, uint64_t otherwise);  // a whole number, not below 0
const char *stream_json_text(AzaArena *arena, const AzaJson *value);  // "" unless it's a string
const char *stream_json_maybe(AzaArena *arena, const AzaJson *value);  // NULL unless it's a string
StreamId stream_json_id(const AzaJson *value);
const AzaJson *stream_json_nothing(AzaArena *arena);
// An answer's body: nothing at all is null.
const AzaJson *stream_json_answer(AzaArena *arena, AzaStr body, AzaError *error);
// The names in a list joined with commas. `path`: where in each.
const char *stream_joined(AzaArena *arena, const AzaJson *list, const char *path);
const char *stream_upper(AzaArena *arena, AzaStr text);  // of ASCII, as in an ISRC

// ---- lists ------------------------------------------------------------------------------------------

// A list that was pushed to is in the arena from now on.
#define STREAM_KEEP(arena, list)                                                            \
  do {                                                                                      \
    void *kept_ = aza_put(arena, aza_times((list)->count, sizeof *(list)->items));          \
    if ((list)->count) memcpy(kept_, (list)->items, (list)->count * sizeof *(list)->items); \
    free((list)->items);                                                                    \
    (list)->items = kept_;                                                                  \
    (list)->room = (list)->count;                                                           \
  } while (0)

// ---- addresses --------------------------------------------------------------------------------------

// As a browser would send it: what may not be in an address is percent-encoded.
const char *stream_clean_url(AzaArena *arena, AzaStr url);
// `path` at `base`, unless it is a whole address already.
const char *stream_url_at(AzaArena *arena, const char *base, const char *path);

// A calendar's day as days since 1970; false if there is none such.
bool stream_day(int64_t year, int64_t month, int64_t day, int64_t *days);

// ---- SoundCloud's ---------------------------------------------------------------------------------------

typedef AZA_LIST(AzaStr) StreamParts;
// A media playlist's first piece, which says how the others are to be read, or none, and those.
void stream_hls_parts(AzaArena *arena, AzaStr list, AzaStr base, StreamParts *parts);
AzaStr stream_cloud_client_in(AzaStr script);  // `client_id:"…"`, or none
