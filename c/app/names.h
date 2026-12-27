// How texts are told alike: folding, sorting, artists' names, and whether two songs are the same one. As
// matching.rs, scan.rs and library.rs have it, letter for letter: the library's keys and ids are made of it.
#pragma once

#include "../model.h"

typedef AZA_LIST(AzaStr) StreamTexts;

// ---- folding --------------------------------------------------------------------------------------

void stream_add_folded(AzaBuf *buf, AzaStr word);             // "beyoncé" is "beyonce"
const char *stream_sorting(AzaArena *arena, AzaStr s);        // case, accents and width aside
AzaStr stream_lowered(AzaArena *arena, AzaStr s);
bool stream_same_ascii(AzaStr a, AzaStr b);                   // but for the case of A–Z
AzaStr stream_replace(AzaArena *arena, AzaStr s, AzaStr what, AzaStr with);

// ---- artists --------------------------------------------------------------------------------------

// The main credited artist: "Kanye West feat. Desiigner" is "Kanye West"'s. "Simon & Garfunkel" stays one.
const char *stream_primary_artist(AzaArena *arena, AzaStr artist);
// Whose song this is, for grouping: when the album's own artist is one of the names, it's theirs. `owner` may be
// none.
const char *stream_credited_artist(AzaArena *arena, AzaStr artist, AzaStr owner);
// What makes two spellings the same artist.
AzaStr stream_artist_key(AzaArena *arena, AzaStr name);

// The ids your files' albums and artists go by.
StreamId stream_local_album(AzaStr artist, AzaStr album);
StreamId stream_local_artist(AzaStr name);
StreamId stream_remote_id(AzaStr hash);  // what a file on another device goes by

void stream_blake3(AzaStr bytes, uint8_t out[32]);

// ---- is this the same song? -----------------------------------------------------------------------

typedef struct {
  const char *title;
  const char *artist;
  uint32_t duration_ms;
  const char *isrc;  // or NULL
} StreamSong;

#define STREAM_SAME 0.75f  // at least this, and it's the same song

typedef struct StreamPrepared StreamPrepared;  // read once, to compare with many
const StreamPrepared *stream_prepare(AzaArena *arena, const StreamSong *song);
float stream_score(const StreamPrepared *a, const StreamPrepared *b);
// The place of the best of these, or below 0 if none is the same song.
ptrdiff_t stream_best_match(const StreamSong *want, const StreamSong *songs, size_t count);

uint32_t stream_quality(AzaStr label);  // how good a copy sounds, from "FLAC 24/96"
bool stream_better_copy(const StreamTrack *a, const StreamTrack *b);  // rather `a` than `b`

// ---- one ranked list ------------------------------------------------------------------------------

typedef struct {
  const StreamItem **copies;  // of one song, in the order they were found
  size_t count;
} StreamRanked;
typedef AZA_LIST(StreamRanked) StreamRankedList;
// `lists` in order of trust: every result once, each as its copies. A list keeps its own order; a result goes
// before a more trusted list's only when it matches what was typed better than every one of them after it.
void stream_rank(AzaArena *arena, const char *query, const StreamItemList *lists, size_t count, bool (*same)(void *context, StreamId a, StreamId b), void *context,
                 StreamRankedList *out);
