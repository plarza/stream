// What a list shows, as one statement: the same for the screen that watches it and for the player that plays it;
// and the snapshots made of them. As lists.rs.
#pragma once

#include "library.h"

// A SELECT with its values, and the columns it's in order by. The last of them is `key`, which tells every row
// apart.
typedef struct {
  AzaBuf sql;
  AzaArena arena;  // the values' texts
  AZA_LIST(AzaValue) values;
  const char *order;
  bool newest;
} StreamListing;

// `off`: the services turned off, bits: 1 << StreamSource.
void stream_list_songs(StreamListing *listing, const StreamList *list, const StreamOrder *order, uint32_t off);
void stream_list_shelf(StreamListing *listing, StreamShelfKind shelf, const char *find, uint32_t off);
void stream_list_history(StreamListing *listing, const char *device);
void stream_listing_free(StreamListing *listing);
void stream_listing_in_order(const StreamListing *listing, AzaBuf *sql);  // all of it, in order

// ---- snapshots ----------------------------------------------------------------------------------------
//
// Each is the caller's to publish or drop. `watch` hears of what they were read from; it may be NULL.

const StreamRows *stream_read_rows(AzaDb *db, StreamLibrary *lib, const StreamListing *listing, AzaWatch *watch);
const StreamItems *stream_read_items(AzaDb *db, const StreamListing *listing, AzaWatch *watch);
const StreamHistory *stream_read_history(AzaDb *db, StreamLibrary *lib, const char *device, AzaWatch *watch);
// Home, and all that's pinned, whether its service is on or not. A `StreamHome` to the app.
typedef struct {
  StreamHome shown;
  const StreamId *pinned;
  uint32_t pinned_count;
} StreamHomeHeld;
const StreamHomeHeld *stream_read_home(AzaDb *db, const char *device, uint32_t off, AzaWatch *watch);
const StreamItems *stream_read_picked(AzaDb *db, AzaWatch *watch);
// NULL where nothing is known, or only some of an album. `current` and `copies` are left for the caller, who may
// write to it until it's published; its texts are in `arena`.
StreamPage *stream_read_page(AzaDb *db, StreamLibrary *lib, StreamId id, uint32_t off, AzaArena **arena, AzaWatch *watch);

bool stream_same_rows(const StreamRows *a, const StreamRows *b);
bool stream_same_items(const StreamItems *a, const StreamItems *b);
bool stream_same_history(const StreamHistory *a, const StreamHistory *b);
bool stream_same_home(const StreamHomeHeld *a, const StreamHomeHeld *b);
bool stream_same_page(const StreamPage *a, const StreamPage *b);

// What an artist's or a podcast's page said last, kept to open with.
typedef struct {
  StreamIds songs;  // an artist's popular songs or a podcast's episodes
  const char *detail;
  StreamReleaseList releases;
  const StreamArtist *artist;  // or NULL
  struct {
    const char *released;
    const char *description;
  } *episodes;  // for each of `songs`
  size_t episode_count;
} StreamKeptPage;
bool stream_read_kept(AzaArena *arena, AzaStr json, StreamKeptPage *kept);  // lists from malloc: `stream_free_kept`
void stream_write_kept(AzaBuf *out, const StreamKeptPage *kept);
void stream_free_kept(StreamKeptPage *kept);

const char *stream_songs_detail(AzaArena *arena, uint32_t year, uint32_t songs, uint64_t ms);  // "2018 · 12 songs · 44 min", "802 songs · 47 hr 45 min"

// Frees on a thread of its own: a list of a hundred thousand songs isn't let go of in a frame.
void stream_free_behind(void (*work)(void *context), void *context);
