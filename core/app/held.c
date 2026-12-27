#include "held.h"

#include <string.h>
#include <strings.h>

#include <arm_neon.h>
#include <pthread.h>
#include <stdlib.h>

enum {
  NONE = 0,             // a doc's number is its place and 1 more
  MOST_TERMS = 16,
  MOST_WORDS = 1024,    // bytes of one thing's words
  MOST_HITS = 64,
  LOOSE = 1 << 20,      // so many bytes of words nobody has any more, and half of all: they're thrown out
  PADDING = 32,         // past the end of the words: they're read by 16
};

// ---- numbers by numbers ---------------------------------------------------------------------------

typedef struct {
  uint64_t *keys;  // 0: free
  uint32_t *values;
  size_t room;     // a power of two
  size_t count;
} Map;

static size_t place_of(const Map *map, uint64_t key) {
  size_t at = (size_t)(key * 0x9e3779b97f4a7c15u >> 24) & (map->room - 1);
  while (map->keys[at] && map->keys[at] != key) at = (at + 1) & (map->room - 1);
  return at;
}

static uint32_t map_get(const Map *map, uint64_t key) {
  if (!map->room) return NONE;
  size_t at = place_of(map, key);
  return map->keys[at] ? map->values[at] : NONE;
}

static void map_put(Map *map, uint64_t key, uint32_t value) {
  if ((map->count + 1) * 4 > map->room * 3) {
    Map wider = {.room = map->room ? map->room * 2 : 64, .count = map->count};
    wider.keys = AZA_ARRAY(uint64_t, wider.room);
    wider.values = AZA_ARRAY(uint32_t, wider.room);
    for (size_t i = 0; i < map->room; i++) {
      if (!map->keys[i]) continue;
      size_t to = place_of(&wider, map->keys[i]);
      wider.keys[to] = map->keys[i];
      wider.values[to] = map->values[i];
    }
    free(map->keys);
    free(map->values);
    *map = wider;
  }
  size_t at = place_of(map, key);
  map->count += !map->keys[at];
  map->keys[at] = key;
  map->values[at] = value;
}

// Those after it move up, so that nothing is ever looked for past a gap.
static void map_remove(Map *map, uint64_t key) {
  if (!map->room) return;
  size_t gap = place_of(map, key);
  if (!map->keys[gap]) return;
  map->count--;
  for (size_t at = (gap + 1) & (map->room - 1); map->keys[at]; at = (at + 1) & (map->room - 1)) {
    size_t home = (size_t)(map->keys[at] * 0x9e3779b97f4a7c15u >> 24) & (map->room - 1);
    if (((at - home) & (map->room - 1)) < ((at - gap) & (map->room - 1))) continue;
    map->keys[gap] = map->keys[at];
    map->values[gap] = map->values[at];
    gap = at;
  }
  map->keys[gap] = 0;
}

static void map_free(Map *map) {
  free(map->keys);
  free(map->values);
}

static size_t map_bytes(const Map *map) {
  return map->room * (sizeof *map->keys + sizeof *map->values);
}

// ---- what there is --------------------------------------------------------------------------------

// A song, album or artist.
typedef struct {
  uint64_t key;        // of an album or artist: its id's
  uint32_t at;         // its words: " neon lights\n neon coast night drive\n", what it's called and then who it's by
  uint16_t title;      // the length of the first part
  uint16_t length;     // 0: nothing is here
  uint32_t refs;       // lists it's in; for an album or artist, songs that name it
  uint32_t song;       // its row in `tracks`; or that of a song that names it, 0 when that one went
  uint8_t kind;        // a StreamKind
  uint8_t named_count;
  uint8_t words;       // in what it's called
  uint32_t named;      // of a song: the album and artists it names, in `named`
} Doc;

typedef struct {
  uint32_t *songs;     // rows of `tracks`, sorted
  size_t count;
} Set;

typedef struct {
  AzaBuf words;
  size_t loose;
  AZA_LIST(Doc) docs;
  AZA_LIST(uint32_t) free_docs;
  AZA_LIST(uint32_t) named;  // docs; those of songs that went stay until there are too many
  size_t loose_named;
  Map songs;           // by a song's row
  Map others;          // by the hash of an album's or artist's id
  Map sets;            // a list's or album's songs, by its row and what it is
  AZA_LIST(Set) all_sets;
  AZA_LIST(uint32_t) free_sets;
  Map entries;         // an entry's song, by the entry's row
  bool orphans;        // there are albums or artists whose song went
} Index;

struct StreamHeld {
  pthread_mutex_t lock;  // for `index`: held by a search while it looks, and by whoever changes it while it does
  Index *index;          // NULL until it was built
};

const char *const stream_held_tables[4] = {"lists", "albums", "entries", "tracks"};

static void index_free(Index *ix) {
  if (!ix) return;
  for (size_t i = 0; i < ix->all_sets.count; i++) free(ix->all_sets.items[i].songs);
  aza_free(&ix->words);
  free(ix->docs.items);
  free(ix->free_docs.items);
  free(ix->named.items);
  free(ix->all_sets.items);
  free(ix->free_sets.items);
  map_free(&ix->songs);
  map_free(&ix->others);
  map_free(&ix->sets);
  map_free(&ix->entries);
  free(ix);
}

StreamHeld *stream_held_new(void) {
  StreamHeld *held = AZA_NEW(StreamHeld);
  pthread_mutex_init(&held->lock, NULL);
  return held;
}

void stream_held_free(StreamHeld *held) {
  index_free(held->index);
  pthread_mutex_destroy(&held->lock);
  free(held);
}

StreamHeldSize stream_held_size(StreamHeld *held) {
  StreamHeldSize size = {0};
  pthread_mutex_lock(&held->lock);
  const Index *ix = held->index;
  if (ix) {
    size.songs = ix->songs.count;
    size.others = ix->others.count;
    size.bytes = ix->words.room + ix->docs.room * sizeof(Doc) + (ix->named.room + ix->free_docs.room + ix->free_sets.room) * 4 + ix->all_sets.room * sizeof(Set) +
                 map_bytes(&ix->songs) + map_bytes(&ix->others) + map_bytes(&ix->sets) + map_bytes(&ix->entries);
    for (size_t i = 0; i < ix->all_sets.count; i++) size.bytes += ix->all_sets.items[i].count * 4;
  }
  pthread_mutex_unlock(&held->lock);
  return size;
}

// ---- words ----------------------------------------------------------------------------------------

typedef struct {
  AzaBuf *buf;
  size_t most;
  uint32_t count;
} Putting;

static bool put_word(void *context, AzaStr folded, size_t from, size_t to) {
  (void)from;
  (void)to;
  Putting *its = context;
  if (its->buf->length + folded.length + 2 > its->most) return false;
  aza_add_byte(its->buf, ' ');
  aza_add(its->buf, folded);
  its->count++;
  return true;
}

// ---- a song as it's read --------------------------------------------------------------------------

typedef struct {
  uint64_t key;        // of its id
  StreamKind kind;
  const char *name;
  const char *by;
} Named;

typedef struct {
  uint32_t row;
  bool there;          // and from a service: your files are in the library's own index
  const char *title;
  const char *artist;
  const char *album;
  Named *named;
  uint32_t named_count;
} Song;

static uint64_t key_of(AzaStr id) {
  uint64_t key = aza_hash(id);
  return key ? key : 1;
}

static const char *text_or(AzaArena *arena, AzaStr text) {
  return text.at ? aza_put_text(arena, text) : "";
}

static void read_song(AzaDb *db, AzaArena *arena, uint32_t row, Song *song) {
  *song = (Song){.row = row};
  AzaQuery *query = SQL_ASK(db, "SELECT title, artist, artist_id, artists, album, album_id FROM tracks WHERE n = ?1 AND source > 0", v_int(row));
  if (!aza_next(query)) return;
  const AzaJson *artists = aza_json_read(arena, aza_col_str(query, 3), NULL);
  if (!aza_json_is(artists, AZA_LISTED)) artists = NULL;
  AzaStr artist_id = aza_col_str(query, 2);
  AzaStr album_id = aza_col_str(query, 5);
  song->there = true;
  song->title = text_or(arena, aza_col_str(query, 0));
  song->artist = text_or(arena, aza_col_str(query, 1));
  song->album = text_or(arena, aza_col_str(query, 4));
  song->named = AZA_PUTS(arena, Named, (artists ? artists->count : 0) + 2);
  if (album_id.length && song->album[0]) {
    song->named[song->named_count++] = (Named){.key = key_of(album_id), .kind = STREAM_ALBUM, .name = song->album, .by = song->artist};
  }
  AZA_EACH(one, artists) {
    AzaStr id = aza_json_str_at(one, "id");
    AzaStr name = aza_json_str_at(one, "name");
    if (id.length && name.length && song->named_count < 32) song->named[song->named_count++] = (Named){.key = key_of(id), .kind = STREAM_ARTIST, .name = name.at, .by = ""};
  }
  if (!artists && artist_id.length) song->named[song->named_count++] = (Named){.key = key_of(artist_id), .kind = STREAM_ARTIST, .name = song->artist, .by = ""};
  aza_done(query);
}

// ---- changing it ----------------------------------------------------------------------------------

static Doc *doc_at(Index *ix, uint32_t number) {
  return &ix->docs.items[number - 1];
}

static uint32_t new_doc(Index *ix, StreamKind kind) {
  uint32_t number;
  if (ix->free_docs.count) {
    number = ix->free_docs.items[--ix->free_docs.count];
  } else {
    AZA_PUSH(&ix->docs, ((Doc){0}));
    number = (uint32_t)ix->docs.count;
  }
  *doc_at(ix, number) = (Doc){.kind = (uint8_t)kind};
  return number;
}

static void drop_words(Index *ix, Doc *doc) {
  ix->loose += doc->length;
  doc->length = 0;
}

static void set_words(Index *ix, Doc *doc, const char *title, const char *by, const char *by_too) {
  size_t from = ix->words.length;
  Putting putting = {.buf = &ix->words, .most = from + MOST_WORDS};
  drop_words(ix, doc);
  aza_room(&ix->words, MOST_WORDS + PADDING);
  aza_words(aza_str(title), put_word, &putting);
  doc->words = putting.count > 255 ? 255 : (uint8_t)putting.count;
  aza_add_byte(&ix->words, '\n');
  doc->title = (uint16_t)(ix->words.length - from);
  aza_words(aza_str(by), put_word, &putting);
  aza_words(aza_str(by_too), put_word, &putting);
  aza_add_byte(&ix->words, '\n');
  doc->at = (uint32_t)from;
  doc->length = (uint16_t)(ix->words.length - from);
}

// It doesn't name them any more.
static void unname(Index *ix, uint32_t row, Doc song) {  // `row`: the song's
  for (uint32_t i = 0; i < song.named_count; i++) {
    uint32_t number = ix->named.items[song.named + i];
    Doc *other = doc_at(ix, number);
    if (--other->refs == 0) {
      drop_words(ix, other);
      map_remove(&ix->others, other->key);
      AZA_PUSH(&ix->free_docs, number);
    } else if (other->song == row) {
      other->song = 0;
      ix->orphans = true;
    }
  }
  ix->loose_named += song.named_count;
}

static void name_all(Index *ix, uint32_t number, const Song *from) {
  uint32_t first = (uint32_t)ix->named.count;
  for (uint32_t i = 0; i < from->named_count; i++) {
    const Named *one = &from->named[i];
    uint32_t other = map_get(&ix->others, one->key);
    if (!other) {
      other = new_doc(ix, one->kind);
      doc_at(ix, other)->key = one->key;
      map_put(&ix->others, one->key, other);
    }
    Doc *doc = doc_at(ix, other);
    if (!doc->song) doc->song = from->row;
    // It's called what one of its songs says, as long as that one is there.
    if (!doc->length || doc->song == from->row) set_words(ix, doc, one->name, one->by, "");
    doc->refs++;
    AZA_PUSH(&ix->named, other);
  }
  doc_at(ix, number)->named = first;
  doc_at(ix, number)->named_count = (uint8_t)from->named_count;
}

// The song as it is now: its words, and whom it names.
static void set_song(Index *ix, uint32_t number, const Song *from) {
  Doc before = *doc_at(ix, number);
  name_all(ix, number, from);
  unname(ix, before.song, before);
  const Doc *now = doc_at(ix, number);
  for (uint32_t i = 0; i < now->named_count; i++) {
    Doc *other = doc_at(ix, ix->named.items[now->named + i]);
    if (!other->song) other->song = now->song;
  }
  if (from->there) set_words(ix, doc_at(ix, number), from->title, from->artist, from->album);
  else drop_words(ix, doc_at(ix, number));
}

// In one list more. `from` is what it is, for one that isn't here yet.
static void hold_song(Index *ix, uint32_t row, const Song *from) {
  uint32_t number = map_get(&ix->songs, row);
  if (!number) {
    number = new_doc(ix, STREAM_TRACK);
    doc_at(ix, number)->song = row;
    map_put(&ix->songs, row, number);
    set_song(ix, number, from);
  }
  doc_at(ix, number)->refs++;
}

static void drop_song(Index *ix, uint32_t row) {
  uint32_t number = map_get(&ix->songs, row);
  if (!number || --doc_at(ix, number)->refs) return;
  Doc song = *doc_at(ix, number);
  drop_words(ix, doc_at(ix, number));
  doc_at(ix, number)->named_count = 0;
  map_remove(&ix->songs, row);
  unname(ix, row, song);
  AZA_PUSH(&ix->free_docs, number);
}

// Albums and artists whose song went get another of theirs.
static void adopt(Index *ix) {
  for (size_t i = 0; ix->orphans && i < ix->docs.count; i++) {
    const Doc *song = &ix->docs.items[i];
    for (uint32_t k = 0; song->kind == STREAM_TRACK && k < song->named_count; k++) {
      Doc *other = doc_at(ix, ix->named.items[song->named + k]);
      if (!other->song) other->song = song->song;
    }
  }
  ix->orphans = false;
}

// Throws out what nobody has any more, once that's half of it.
static void tidy(Index *ix) {
  if (ix->loose > LOOSE && ix->loose * 2 > ix->words.length) {
    AzaBuf words = {0};
    aza_room(&words, ix->words.length - ix->loose + PADDING);
    for (size_t i = 0; i < ix->docs.count; i++) {
      Doc *doc = &ix->docs.items[i];
      if (!doc->length) continue;
      uint32_t at = (uint32_t)words.length;
      aza_add(&words, aza_bytes(ix->words.at + doc->at, doc->length));
      doc->at = at;
    }
    aza_room(&words, PADDING);
    aza_free(&ix->words);
    ix->words = words;
    ix->loose = 0;
  }
  if (ix->loose_named * sizeof(uint32_t) > LOOSE && ix->loose_named * 2 > ix->named.count) {
    typeof(ix->named) named = {0};
    for (size_t i = 0; i < ix->docs.count; i++) {
      Doc *doc = &ix->docs.items[i];
      uint32_t first = (uint32_t)named.count;
      for (uint32_t k = 0; doc->kind == STREAM_TRACK && k < doc->named_count; k++) AZA_PUSH(&named, ix->named.items[doc->named + k]);
      if (doc->kind == STREAM_TRACK) doc->named = first;
    }
    free(ix->named.items);
    ix->named = named;
    ix->loose_named = 0;
  }
}

// ---- reading what it's kept up from ---------------------------------------------------------------

// One at a time changes it: what it reads of the index is its own, and the lock is only for those who search.
typedef struct {
  StreamHeld *held;
  Index *index;
  bool shared;        // somebody may search it
  AzaDb *db;
  AzaCancel *cancel;
  const AzaRow *rows;
  size_t count;
} Taking;

typedef AZA_LIST(uint32_t) Rows;

static void lock(const Taking *t) {
  if (t->shared) pthread_mutex_lock(&t->held->lock);
}

static void unlock(const Taking *t) {
  if (t->shared) pthread_mutex_unlock(&t->held->lock);
}

static int by_number(const void *a, const void *b) {
  uint32_t x = *(const uint32_t *)a;
  uint32_t y = *(const uint32_t *)b;
  return x < y ? -1 : x > y;
}

static void sort_once(Rows *rows) {
  size_t kept = 0;
  if (rows->count) qsort(rows->items, rows->count, sizeof *rows->items, by_number);
  for (size_t i = 0; i < rows->count; i++) {
    if (!kept || rows->items[kept - 1] != rows->items[i]) rows->items[kept++] = rows->items[i];
  }
  rows->count = kept;
}

static void read_rows(AzaDb *db, Rows *rows, const char *sql, AzaValue value) {
  AzaQuery *query = value.kind ? SQL_ASK(db, sql, value) : aza_query(db, sql, "");
  while (aza_next(query)) {
    int64_t row = aza_col_int(query, 0);
    if (row > 0 && row < UINT32_MAX) AZA_PUSH(rows, (uint32_t)row);
  }
}

typedef enum { A_LIST = 1, AN_ALBUM = 2 } SetKind;

// What's in one of the lists, or a saved album, now: nothing where it's gone or isn't in the library.
static void take_set(Taking *t, SetKind kind, uint32_t row) {
  static const char *const sql[] = {
      [A_LIST] = "SELECT t.n FROM lists l JOIN list_songs s ON s.list = l.id JOIN tracks t ON t.id = s.track WHERE l.n = ?1 AND l.saved = 1 AND t.source > 0",
      [AN_ALBUM] = "SELECT t.n FROM albums a JOIN tracks t ON t.album_id = a.id WHERE a.n = ?1 AND a.saved = 1 AND a.source > 0",
  };
  Index *ix = t->index;
  AzaArena arena = {0};
  Rows now = {0};
  uint64_t key = (uint64_t)row << 2 | kind;
  uint32_t number = map_get(&ix->sets, key);
  Set before = number ? ix->all_sets.items[number - 1] : (Set){0};
  read_rows(t->db, &now, sql[kind], v_int(row));
  sort_once(&now);
  Song *songs = AZA_PUTS(&arena, Song, now.count + 1);
  for (size_t i = 0; i < now.count; i++) {
    if (!map_get(&ix->songs, now.items[i])) read_song(t->db, &arena, now.items[i], &songs[i]);
  }
  lock(t);
  // Those that are new first: a song that's in both isn't let go of between.
  for (size_t i = 0, k = 0; i < now.count; i++) {
    while (k < before.count && before.songs[k] < now.items[i]) k++;
    if (k == before.count || before.songs[k] != now.items[i]) hold_song(ix, now.items[i], &songs[i]);
  }
  for (size_t i = 0, k = 0; k < before.count; k++) {
    while (i < now.count && now.items[i] < before.songs[k]) i++;
    if (i == now.count || now.items[i] != before.songs[k]) drop_song(ix, before.songs[k]);
  }
  if (!number && now.count) {
    if (ix->free_sets.count) {
      number = ix->free_sets.items[--ix->free_sets.count];
    } else {
      AZA_PUSH(&ix->all_sets, ((Set){0}));
      number = (uint32_t)ix->all_sets.count;
    }
    map_put(&ix->sets, key, number);
  }
  if (number && now.count) {
    ix->all_sets.items[number - 1] = (Set){.songs = aza_grow(now.items, now.count * sizeof *now.items), .count = now.count};
    now.items = NULL;
  } else if (number) {
    ix->all_sets.items[number - 1] = (Set){0};
    map_remove(&ix->sets, key);
    AZA_PUSH(&ix->free_sets, number);
  }
  unlock(t);
  free(before.songs);
  free(now.items);
  aza_arena_free(&arena);
}

// The song an entry of one of your playlists plays from a service; none where it's one of your files, which the
// library's own index has.
static void take_entry(Taking *t, uint32_t row) {
  Index *ix = t->index;
  AzaArena arena = {0};
  int64_t found = aza_one_int(t->db, 0,
                              "SELECT CASE WHEN EXISTS (SELECT 1 FROM tracks WHERE hash = e.song ->> 'hash') THEN 0 ELSE coalesce((SELECT n FROM tracks WHERE id = e.song ->> 'spotify'),"
                              " (SELECT n FROM tracks WHERE id = e.song ->> 'soundcloud'), 0) END FROM entries e WHERE e.rowid = ?1",
                              "i", (int64_t)row);
  uint32_t now = found > 0 && found < UINT32_MAX ? (uint32_t)found : 0;
  uint32_t before = map_get(&ix->entries, row);
  if (now != before) {
    Song song = {0};
    if (now && !map_get(&ix->songs, now)) read_song(t->db, &arena, now, &song);
    lock(t);
    if (now) hold_song(ix, now, &song);
    if (before) drop_song(ix, before);
    if (now) map_put(&ix->entries, row, now);
    else map_remove(&ix->entries, row);
    unlock(t);
  }
  aza_arena_free(&arena);
}

// A song that changed, where it's among them.
static void take_song(Taking *t, uint32_t row) {
  AzaArena arena = {0};
  Song song;
  uint32_t number = map_get(&t->index->songs, row);
  if (number) {
    read_song(t->db, &arena, row, &song);
    lock(t);
    set_song(t->index, number, &song);
    unlock(t);
  }
  aza_arena_free(&arena);
}

static bool go_on(const Taking *t) {
  return !aza_cancelled(t->cancel) && aza_db_good(t->db);
}

static void take_all(Taking *t, const Rows *lists, const Rows *albums, const Rows *entries, const Rows *tracks) {
  for (size_t i = 0; i < tracks->count && go_on(t); i++) take_song(t, tracks->items[i]);
  for (size_t i = 0; i < lists->count && go_on(t); i++) take_set(t, A_LIST, lists->items[i]);
  for (size_t i = 0; i < albums->count && go_on(t); i++) take_set(t, AN_ALBUM, albums->items[i]);
  for (size_t i = 0; i < entries->count && go_on(t); i++) take_entry(t, entries->items[i]);
  lock(t);
  adopt(t->index);
  tidy(t->index);
  unlock(t);
}

static bool read_everything(AzaDb *db, void *context) {
  Taking *t = context;
  Rows lists = {0};
  Rows albums = {0};
  Rows entries = {0};
  t->db = db;
  read_rows(db, &lists, "SELECT n FROM lists WHERE saved = 1", v_null());
  read_rows(db, &albums, "SELECT n FROM albums WHERE saved = 1 AND source > 0", v_null());
  read_rows(db, &entries, "SELECT rowid FROM entries", v_null());
  take_all(t, &lists, &albums, &entries, &(Rows){0});
  free(lists.items);
  free(albums.items);
  free(entries.items);
  return go_on(t);
}

// It isn't added to for a while: no more room than it takes.
static void settle(Index *ix) {
  if (!ix->words.length) return;
  ix->words.room = ix->words.length + PADDING;
  ix->words.at = aza_grow(ix->words.at, ix->words.room);
  ix->docs.room = ix->docs.count;
  if (ix->docs.count) ix->docs.items = aza_grow(ix->docs.items, ix->docs.count * sizeof *ix->docs.items);
  ix->named.room = ix->named.count;
  if (ix->named.count) ix->named.items = aza_grow(ix->named.items, ix->named.count * sizeof *ix->named.items);
}

bool stream_held_build(StreamHeld *held, StreamLibrary *lib, AzaCancel *cancel) {
  Taking t = {.held = held, .index = AZA_NEW(Index), .cancel = cancel};
  if (!aza_read(lib->store, cancel, read_everything, &t, NULL)) {
    index_free(t.index);
    return false;
  }
  settle(t.index);
  pthread_mutex_lock(&held->lock);
  Index *before = held->index;
  held->index = t.index;
  pthread_mutex_unlock(&held->lock);
  index_free(before);
  return true;
}

static bool set_has(const Set *set, uint32_t row) {
  return set->count && bsearch(&row, set->songs, set->count, sizeof row, by_number);
}

// The saved albums a song was in, as far as this knows: it may be in another now.
static void add_albums_of(const Index *ix, uint32_t row, Rows *albums) {
  for (size_t i = 0; i < ix->sets.room; i++) {
    uint64_t key = ix->sets.keys[i];
    if ((key & 3) == AN_ALBUM && set_has(&ix->all_sets.items[ix->sets.values[i] - 1], row)) AZA_PUSH(albums, (uint32_t)(key >> 2));
  }
}

static bool read_changed(AzaDb *db, void *context) {
  Taking *t = context;
  Rows of[4] = {0};  // as `stream_held_tables`
  t->db = db;
  for (size_t i = 0; i < t->count; i++) {
    for (int k = 0; k < 4; k++) {
      if (strcmp(t->rows[i].table, stream_held_tables[k]) == 0 && t->rows[i].row > 0 && t->rows[i].row < UINT32_MAX) AZA_PUSH(&of[k], (uint32_t)t->rows[i].row);
    }
  }
  sort_once(&of[3]);
  // It may be new to a saved album, or gone from one.
  for (size_t i = 0; i < of[3].count; i++) {
    if (map_get(&t->index->songs, of[3].items[i])) add_albums_of(t->index, of[3].items[i], &of[1]);
    read_rows(db, &of[1], "SELECT a.n FROM tracks t JOIN albums a ON a.id = t.album_id WHERE t.n = ?1 AND a.saved = 1 AND a.source > 0", v_int(of[3].items[i]));
  }
  for (int k = 0; k < 3; k++) sort_once(&of[k]);
  take_all(t, &of[0], &of[1], &of[2], &of[3]);
  for (int k = 0; k < 4; k++) free(of[k].items);
  return go_on(t);
}

bool stream_held_take(StreamHeld *held, StreamLibrary *lib, const AzaRow *rows, size_t count, AzaCancel *cancel) {
  Taking t = {.held = held, .index = held->index, .shared = true, .cancel = cancel, .rows = rows, .count = count};
  return aza_read(lib->store, cancel, read_changed, &t, NULL);
}

// ---- looking --------------------------------------------------------------------------------------

typedef struct {
  char text[128];  // " neon coa": its words, each after a space
  size_t length;
  bool open;       // the last one may be unfinished
  bool minus;
} Term;

typedef struct {
  Term items[MOST_TERMS];
  size_t count;
  size_t wanted;   // those that aren't `minus`
} Terms;

static bool term_word(void *context, AzaStr folded, size_t from, size_t to) {
  (void)from;
  (void)to;
  Term *term = context;
  if (term->length + folded.length + 1 > sizeof term->text) return false;
  term->text[term->length++] = ' ';
  memcpy(term->text + term->length, folded.at, folded.length);
  term->length += folded.length;
  return true;
}

static void add_term(Terms *terms, AzaStr text, bool open, bool minus) {
  Term term = {.open = open, .minus = minus};
  if (terms->count == MOST_TERMS) return;
  aza_words(text, term_word, &term);
  if (term.length < 2) return;
  terms->items[terms->count++] = term;
  terms->wanted += !minus;
}

// As the library's index reads what was typed: words in any order, each from its start; "a phrase"; -without.
static void read_terms(AzaStr rest, Terms *terms) {
  for (;;) {
    while (rest.length) {
      AzaStr after = rest;
      if (!aza_is_space(aza_take_char(&after))) break;
      rest = after;
    }
    if (!rest.length) return;
    bool minus = false;
    if (rest.at[0] == '-' && rest.length > 1) {
      AzaStr after = aza_from(rest, 1);
      minus = !aza_is_space(aza_take_char(&after));
      if (minus) rest = aza_from(rest, 1);
    }
    if (rest.at[0] == '"') {
      rest = aza_from(rest, 1);
      ptrdiff_t end = aza_find(rest, AZA_STR("\""));
      add_term(terms, end < 0 ? rest : aza_upto(rest, (size_t)end), end < 0, minus);
      rest = end < 0 ? AZA_STR("") : aza_from(rest, (size_t)end + 1);
      continue;
    }
    size_t length = 0;
    while (length < rest.length) {
      AzaStr after = aza_from(rest, length);
      if (after.at[0] == '"' || aza_is_space(aza_take_char(&after))) break;
      length = rest.length - after.length;
    }
    add_term(terms, aza_upto(rest, length), true, minus);
    rest = aza_from(rest, length);
  }
}

// Whether the text has it; `exact` where its last word is whole. It may read 16 bytes past the end.
static bool has_term(const char *text, size_t length, const Term *term, bool *exact) {
  uint8x16_t space = vdupq_n_u8(' ');
  uint8x16_t first = vdupq_n_u8((uint8_t)term->text[1]);
  bool found = false;
  for (size_t i = 0; i < length; i += 16) {
    uint8x16_t here = vandq_u8(vceqq_u8(vld1q_u8((const uint8_t *)text + i), space), vceqq_u8(vld1q_u8((const uint8_t *)text + i + 1), first));
    uint64_t bits = vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(here), 4)), 0);
    for (; bits; bits &= ~(0xfull << (__builtin_ctzll(bits) & ~3))) {
      size_t at = i + (size_t)(__builtin_ctzll(bits) >> 2);
      if (at + term->length > length || memcmp(text + at, term->text, term->length) != 0) continue;
      char next = at + term->length < length ? text[at + term->length] : '\n';
      bool whole = next == ' ' || next == '\n';
      if (whole) {
        *exact = true;
        return true;
      }
      found = found || term->open;
    }
  }
  return found;
}

typedef struct {
  uint64_t score;
  uint64_t key;
  uint32_t song;
  uint8_t kind;
} Hit;

typedef struct {
  Hit items[MOST_HITS * 2];
  size_t count;
} Hits;

// The words in what it's called before those in who it's by, then those typed in full; an artist before an album
// before a song; what's called little else first; and what's in more of the lists.
static uint64_t score_of(const Doc *doc, uint32_t titled, uint32_t exact) {
  uint64_t kind = doc->kind == STREAM_ARTIST ? 2 : doc->kind == STREAM_ALBUM ? 1 : 0;
  uint64_t refs = doc->refs > 0xffff ? 0xffff : doc->refs;
  return (uint64_t)titled << 40 | (uint64_t)exact << 32 | kind << 28 | (uint64_t)(255 - doc->words) << 16 | refs;
}

static bool matches(const Index *ix, const Doc *doc, const Terms *terms, uint64_t *score) {
  const char *text = ix->words.at + doc->at;
  uint32_t titled = 0;
  uint32_t exact = 0;
  for (size_t i = 0; i < terms->count; i++) {
    const Term *term = &terms->items[i];
    bool whole = false;
    bool in_title = has_term(text, doc->title, term, &whole);
    bool found = in_title || has_term(text + doc->title, (size_t)doc->length - doc->title, term, &whole);
    if (found == term->minus) return false;
    titled += in_title;
    exact += whole;
  }
  *score = score_of(doc, titled, exact);
  return true;
}

static void keep_hit(Hits *hits, Hit hit) {
  enum { MOST = sizeof hits->items / sizeof *hits->items };
  if (hits->count == MOST && hits->items[MOST - 1].score >= hit.score) return;
  size_t at = hits->count < MOST ? hits->count++ : MOST - 1;
  while (at > 0 && hits->items[at - 1].score < hit.score) {
    hits->items[at] = hits->items[at - 1];
    at--;
  }
  hits->items[at] = hit;
}

static void look(StreamHeld *held, const Terms *terms, StreamFilter filter, Hits *hits) {
  static const uint8_t kinds[] = {
      [STREAM_FIND_ALL] = 1 << STREAM_TRACK | 1 << STREAM_ALBUM | 1 << STREAM_ARTIST,
      [STREAM_FIND_SONGS] = 1 << STREAM_TRACK,
      [STREAM_FIND_ALBUMS] = 1 << STREAM_ALBUM,
      [STREAM_FIND_ARTISTS] = 1 << STREAM_ARTIST,
      [STREAM_FIND_PODCASTS] = 0,
  };
  pthread_mutex_lock(&held->lock);
  const Index *ix = held->index;
  for (size_t i = 0; ix && kinds[filter] && i < ix->docs.count; i++) {
    const Doc *doc = &ix->docs.items[i];
    uint64_t score;
    if (!doc->length || !(kinds[filter] >> doc->kind & 1) || !matches(ix, doc, terms, &score)) continue;
    keep_hit(hits, (Hit){.score = score, .key = doc->key, .song = doc->song, .kind = doc->kind});
  }
  pthread_mutex_unlock(&held->lock);
}

// ---- as results -----------------------------------------------------------------------------------

static bool named_by(AzaDb *db, AzaArena *arena, const Hit *hit, const StreamTrack *track, StreamItem *item) {
  if (hit->kind == STREAM_ALBUM) {
    if (key_of(stream_str(track->album_id)) != hit->key) return false;
    if (stream_db_item(db, arena, track->album_id, item)) return true;
    *item = (StreamItem){.id = track->album_id, .kind = STREAM_ALBUM, .source = track->source, .title = track->album, .art = track->art};
    // Whose it is, not who is on this song of it.
    item->subtitle = track->artist_count ? track->artists[0].name : track->artist;
    return true;
  }
  for (uint32_t i = 0; i < track->artist_count; i++) {
    if (key_of(stream_str(track->artists[i].id)) != hit->key) continue;
    if (stream_db_item(db, arena, track->artists[i].id, item)) return true;
    *item = (StreamItem){.id = track->artists[i].id, .kind = STREAM_ARTIST, .source = track->source, .title = track->artists[i].name, .subtitle = "Artist"};
    return true;
  }
  return false;
}

static bool as_item(AzaDb *db, AzaArena *arena, const Hit *hit, uint32_t off, StreamItem *item) {
  static const char *const labels[] = {[STREAM_TRACK] = "Song · ", [STREAM_ALBUM] = "Album · ", [STREAM_ARTIST] = ""};
  StreamTrack track;
  if (!stream_db_track(db, arena, &track, "SELECT " STREAM_SONG " FROM tracks t WHERE t.n = ?1", STREAM_VALUES(v_int(hit->song)))) return false;
  if (off >> track.source & 1) return false;
  if (hit->kind == STREAM_TRACK) *item = stream_item_of(&track);
  else if (!named_by(db, arena, hit, &track, item)) return false;
  item->subtitle = aza_put_format(arena, "%s%s", labels[hit->kind], item->subtitle).at;
  return true;
}

static bool has_id(const StreamItemList *items, StreamId id) {
  for (size_t i = 0; i < items->count; i++) {
    if (items->items[i].id == id) return true;
  }
  return false;
}

static size_t first_name(const char *names) {
  const char *comma = strstr(names, ", ");
  return comma ? (size_t)(comma - names) : strlen(names);
}

// Another edition of an album or a song that's there already: the same name, by the same artist.
static StreamItem *same_as(const StreamItemList *items, const StreamItem *item) {
  if (item->kind != STREAM_ALBUM && item->kind != STREAM_TRACK) return NULL;
  size_t length = first_name(item->subtitle);
  for (size_t i = 0; i < items->count; i++) {
    StreamItem *other = &items->items[i];
    if (other->kind == item->kind && !strcasecmp(other->title, item->title) && first_name(other->subtitle) == length && !strncasecmp(other->subtitle, item->subtitle, length)) return other;
  }
  return NULL;
}

void stream_held_search(StreamHeld *held, AzaDb *db, AzaArena *arena, const char *typed, StreamFilter filter, uint32_t off, uint32_t limit, StreamItemList *out) {
  Terms terms = {0};
  Hits hits;
  hits.count = 0;
  read_terms(aza_str(typed), &terms);
  if (!terms.wanted) return;
  look(held, &terms, filter, &hits);
  size_t before = out->count;
  for (size_t i = 0; i < hits.count && limit; i++) {
    StreamItem item;
    if (!as_item(db, arena, &hits.items[i], off, &item) || has_id(out, item.id)) continue;
    StreamItem *same = same_as(out, &item);
    if (same) {
      // Of two that are as good, always the same one; but what was there before this stays.
      if (same - out->items >= (ptrdiff_t)before && strcmp(stream_text(item.id), stream_text(same->id)) < 0) *same = item;
      continue;
    }
    AZA_PUSH(out, item);
    limit--;
  }
}
