// What goes with a song, out of what is known here: the songs that stand in lists together with it, the more so the shorter the list, and its artist's.
// For when Spotify can't be asked, and for songs it doesn't have.
#include "core.h"

#include <math.h>
#include <stdlib.h>

enum { MANY = 32, APART = 4, BESIDE = 32 };  // so many at a time; an artist's songs stand so far apart; and so many are beside a song

typedef struct { StreamId id, artist; bool here; float score; } One;
typedef struct { uint32_t list, song; } Member;
typedef struct {
  const StreamLast *last;
  bool all;                                   // those that aren't on this device too
  AZA_LIST(One) songs;
  AZA_LIST(Member) members;
  AZA_LIST(uint32_t) sizes;
  uint32_t *slots, room;
  StreamIds lately;
} Alike;

static uint32_t place_of(Alike *a, StreamId id, bool add) {
  if ((a->songs.count + 1) * 2 > a->room) {
    uint32_t room = a->room ? a->room * 2 : 4096;
    uint32_t *slots = AZA_ARRAY(uint32_t, room);
    for (size_t i = 0; i < a->songs.count; i++) {
      uint32_t k = (uint32_t)((uint64_t)a->songs.items[i].id * 0x9E3779B97F4A7C15 >> 32) & (room - 1);
      while (slots[k]) k = (k + 1) & (room - 1);
      slots[k] = (uint32_t)i + 1;
    }
    free(a->slots);
    a->slots = slots;
    a->room = room;
  }
  uint32_t k = (uint32_t)((uint64_t)id * 0x9E3779B97F4A7C15 >> 32) & (a->room - 1);
  for (; a->slots[k]; k = (k + 1) & (a->room - 1)) {
    if (a->songs.items[a->slots[k] - 1].id == id) return a->slots[k] - 1;
  }
  if (!add) return UINT32_MAX;
  AZA_PUSH(&a->songs, ((One){.id = id}));
  a->slots[k] = (uint32_t)a->songs.count;
  return (uint32_t)a->songs.count - 1;
}

static bool read_alike(AzaDb *db, void *context) {
  Alike *a = context;
  AzaQuery *query = aza_query(db,
                              "SELECT id, artist_id, source = 0 AND path IS NOT NULL OR ifnull(kept, '') > '' FROM tracks "
                              "WHERE id NOT LIKE '%:episode:%' AND (source = 0 OR id IN (SELECT track FROM list_songs) OR id IN (SELECT song ->> 'spotify' FROM entries) "
                              "OR album_id IN (SELECT id FROM albums WHERE saved = 1))",
                              "");
  while (aza_next(query)) {
    uint32_t at = place_of(a, stream_id_str(aza_col_str(query, 0)), true);
    One *one = &a->songs.items[at];
    AzaStr artist = aza_col_str(query, 1);
    one->artist = artist.length ? stream_id_str(artist) : 0;
    one->here = aza_col_int(query, 2);
  }
  query = aza_query(db,
                    "SELECT s.list, s.track, s.position AS place FROM list_songs s JOIN lists l ON l.id = s.list WHERE l.saved = 1 "
                    "UNION ALL SELECT 'a:' || substr(id, 1, instr(id, '/') - 1), coalesce((SELECT t.id FROM tracks t WHERE t.hash = song ->> 'hash' LIMIT 1), song ->> 'spotify'), position FROM entries "
                    "UNION ALL SELECT album_id, id, track_no FROM tracks WHERE source = 0 AND album_id IS NOT NULL ORDER BY 1, 3",
                    "");
  StreamId list = 0;
  while (aza_next(query)) {
    AzaStr song = aza_col_str(query, 1);
    StreamId its = stream_id_str(aza_col_str(query, 0));
    if (!song.length) continue;
    uint32_t at = place_of(a, stream_id_str(song), false);
    if (at == UINT32_MAX) continue;
    if (its != list || !a->sizes.count) AZA_PUSH(&a->sizes, 0);
    list = its;
    a->sizes.items[a->sizes.count - 1]++;
    AZA_PUSH(&a->members, ((Member){(uint32_t)a->sizes.count - 1, at}));
  }
  query = aza_query(db, "SELECT track ->> 'id' FROM plays ORDER BY at DESC LIMIT 64", "");
  while (aza_next(query)) AZA_PUSH(&a->lately, stream_id_str(aza_col_str(query, 0)));
  return aza_db_good(db);
}

static int best_first(const void *a, const void *b) {
  const One *x = a, *y = b;
  return (x->score < y->score) - (x->score > y->score);
}

void stream_alike(StreamCore *core, const StreamLast *last, bool all, StreamIds *out) {
  Alike a = {.last = last, .all = all};
  stream_library_read(core->lib, read_alike, &a);
  float *near = AZA_ARRAY(float, a.sizes.count + 1);   // how much each list has to do with what was heard
  float weight = 1;
  for (size_t i = 0; i < last->heard_count && a.room; i++, weight *= .8f) {
    uint32_t seed = place_of(&a, last->heard[i], false);
    if (seed == UINT32_MAX) continue;
    StreamId artist = a.songs.items[seed].artist;
    for (size_t k = 0; k < a.members.count; k++) {
      if (a.members.items[k].song != seed) continue;
      uint32_t list = a.members.items[k].list;
      near[list] += weight / sqrtf((float)a.sizes.items[list]);
      // What was put beside it was mostly put there in the same mood.
      for (size_t n = k > BESIDE ? k - BESIDE : 0; n < a.members.count && n <= k + BESIDE; n++) {
        if (n == k || a.members.items[n].list != list) continue;
        a.songs.items[a.members.items[n].song].score += .32f * weight * (1 - fabsf((float)n - (float)k) / (BESIDE + 1));
      }
    }
    for (size_t k = 0; artist && k < a.songs.count; k++) {
      if (a.songs.items[k].artist == artist) a.songs.items[k].score += .16f * weight;
    }
  }
  for (size_t k = 0; k < a.members.count; k++) a.songs.items[a.members.items[k].song].score += near[a.members.items[k].list];
  // Not always the same after the same: a little chance. And what was heard just now has had its turn.
  for (size_t k = 0; k < a.songs.count; k++) {
    One *one = &a.songs.items[k];
    one->score *= .75f + .5f * (float)aza_random_below(1024) / 1024;
    if (!one->here && !all) one->score = -1;
  }
  for (size_t i = 0; i < a.lately.count && a.room; i++) {
    uint32_t at = place_of(&a, a.lately.items[i], false);
    if (at != UINT32_MAX && a.songs.items[at].score > 0) a.songs.items[at].score *= .25f;
  }
  for (size_t i = 0; i < last->heard_count && a.room; i++) {
    uint32_t at = place_of(&a, last->heard[i], false);
    if (at != UINT32_MAX) a.songs.items[at].score = -1;
  }
  qsort(a.songs.items, a.songs.count, sizeof *a.songs.items, best_first);
  StreamId artists[MANY] = {0};
  for (int strict = 1; strict >= 0 && out->count < MANY; strict--) {
    for (size_t k = 0; k < a.songs.count && k < 1024 && out->count < MANY; k++) {
      One *one = &a.songs.items[k];
      if (one->score <= 0) continue;
      bool close = false;
      for (size_t i = out->count > APART ? out->count - APART : 0; strict && i < out->count; i++) close |= one->artist && artists[i] == one->artist;
      if (close) continue;
      artists[out->count] = one->artist;
      AZA_PUSH(out, one->id);
      one->score = 0;
    }
  }
  free(near);
  free(a.songs.items);
  free(a.members.items);
  free(a.sizes.items);
  free(a.slots);
  free(a.lately.items);
}
