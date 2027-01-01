// Your own playlists. Each lives in your account, a record for each song, so two devices can edit one at once. It
// can be kept on Spotify and SoundCloud too: the same songs, found there by ISRC or by title, artist and length
// (match.c). A song remembers where it was found, so finding it is done once, on whichever device gets there first.
// What was added or taken out there comes back here first; then the whole list is written there again.
#include "core.h"

#include <stdlib.h>

enum {
  AGAIN_S = 7 * 86400,  // a song a service doesn't have is looked for again after a week
  PAUSE_MS = 1500,      // after an edit, a moment for the next one
  PLACES = 100,         // songs Spotify takes at once
};

static const char PREFIX[] = "stream:playlist:";
static const char CONNECT_SPOTIFY[] = "Connect Spotify in Settings";

// A song as a playlist holds it. Texts are NULL where there are none.
typedef struct {
  const char *key;
  const char *title;
  const char *artist;
  const char *album;
  uint32_t duration_ms;
  const char *isrc;
  const char *art;   // only from the web: a file's cover is found by its hash
  const char *there[STREAM_SOURCES];  // where it was found: a file's SHA-256, and the services' ids
} Song;
typedef AZA_LIST(Song) Songs;

// A playlist's copy on a service.
typedef struct {
  bool on;
  const char *id;     // or NULL
  StreamTexts songs;  // as last written or read here: what's different there since is theirs. From malloc
  const char *name;
} Copy;

// A copy being kept: syncing now or why it couldn't, edits so far, and one at a time.
typedef struct {
  StreamId playlist;
  bool syncing[STREAM_SOURCES];
  char *problem[STREAM_SOURCES];
  uint64_t edits;
  bool busy;
} Kept;

// An edit, as what takes it back. Texts are in its arena.
typedef enum { TOOK_OUT, DELETED, PUT_IN, MOVED, NAMED } Edited;
typedef struct {
  const char *id;
  AzaStr position;  // of one that went; else empty
  AzaStr song;
} Row;
typedef struct {
  AzaArena arena;
  Edited what;
  const char *playlist;
  AZA_LIST(Row) rows;  // of `entries`
  const char *before;           // the place it had, or the name
  bool pinned;
} Step;

struct StreamCopying {
  pthread_mutex_t lock;
  pthread_cond_t turn;
  AZA_LIST(Kept *) all;
  AZA_LIST(Step *) steps;  // the latest last
};

static const StreamSource SERVICES[] = {STREAM_SPOTIFY, STREAM_SOUNDCLOUD};
static const char *const COLUMNS[] = {[STREAM_SPOTIFY] = "spotify", [STREAM_SOUNDCLOUD] = "soundcloud"};
static const char *const NAMES[] = {[STREAM_LOCAL] = "your music", [STREAM_SPOTIFY] = "Spotify", [STREAM_SOUNDCLOUD] = "SoundCloud"};

static const char *bare(StreamId playlist) {
  const char *text = stream_text(playlist);
  return strncmp(text, PREFIX, sizeof PREFIX - 1) == 0 ? text + sizeof PREFIX - 1 : text;
}

StreamCopying *stream_copying_new(void) {
  StreamCopying *copying = AZA_NEW(StreamCopying);
  pthread_mutex_init(&copying->lock, NULL);
  pthread_cond_init(&copying->turn, NULL);
  return copying;
}

static Step *step_new(Edited what, const char *playlist) {
  Step *step = AZA_NEW(Step);
  step->what = what;
  step->playlist = aza_put_text(&step->arena, aza_str(playlist));
  return step;
}

static void step_free(Step *step) {
  if (!step) return;
  free(step->rows.items);
  aza_arena_free(&step->arena);
  free(step);
}

static void step_row(Step *step, AzaStr id) {
  AZA_PUSH(&step->rows, (Row){.id = aza_put_text(&step->arena, id)});
}

// A row that's about to go, with what it holds.
static void step_gone(Step *step, AzaDb *db, AzaStr id) {
  AzaQuery *query = SQL_ASK(db, "SELECT position, song FROM entries WHERE id = ?1", v_str(id));
  if (!aza_next(query)) return;
  step_row(step, id);
  step->rows.items[step->rows.count - 1].position = aza_put_str(&step->arena, aza_col_str(query, 0));
  step->rows.items[step->rows.count - 1].song = aza_put_str(&step->arena, aza_col_str(query, 1));
  aza_done(query);
}

// Done: it can be taken back from now on. As long as there are not many after it.
static void step_keep(StreamCopying *copying, Step *step) {
  enum { MOST = 64 };
  Step *first = NULL;
  pthread_mutex_lock(&copying->lock);
  if (copying->steps.count == MOST) {
    first = copying->steps.items[0];
    memmove(copying->steps.items, copying->steps.items + 1, --copying->steps.count * sizeof *copying->steps.items);
  }
  AZA_PUSH(&copying->steps, step);
  pthread_mutex_unlock(&copying->lock);
  step_free(first);
}

void stream_copying_free(StreamCopying *copying) {
  for (size_t i = 0; i < copying->steps.count; i++) step_free(copying->steps.items[i]);
  free(copying->steps.items);
  for (size_t i = 0; i < copying->all.count; i++) {
    for (int s = 0; s < STREAM_SOURCES; s++) free(copying->all.items[i]->problem[s]);
    free(copying->all.items[i]);
  }
  free(copying->all.items);
  pthread_mutex_destroy(&copying->lock);
  pthread_cond_destroy(&copying->turn);
  free(copying);
}

static Kept *kept_of(StreamCopying *copying, StreamId playlist) {  // with the lock held
  for (size_t i = 0; i < copying->all.count; i++) {
    if (copying->all.items[i]->playlist == playlist) return copying->all.items[i];
  }
  Kept *kept = AZA_NEW(Kept);
  kept->playlist = playlist;
  AZA_PUSH(&copying->all, kept);
  return kept;
}

// ---- as JSON --------------------------------------------------------------------------------------

static void put_some(AzaJsonOut *out, const char *key, const char *text) {
  if (!text) return;
  aza_json_key(out, key);
  aza_json_put_text(out, text);
}

static AzaStr song_json(AzaArena *arena, const Song *song) {
  AzaBuf buf = {0};
  AzaJsonOut out = {.buf = &buf};
  aza_json_open(&out);
  put_some(&out, "key", song->key);
  put_some(&out, "title", song->title);
  put_some(&out, "artist", song->artist);
  put_some(&out, "album", song->album);
  aza_json_key(&out, "duration_ms");
  aza_json_put_uint(&out, song->duration_ms);
  put_some(&out, "isrc", song->isrc);
  put_some(&out, "art", song->art);
  put_some(&out, "spotify", song->there[STREAM_SPOTIFY]);
  put_some(&out, "soundcloud", song->there[STREAM_SOUNDCLOUD]);
  put_some(&out, "hash", song->there[STREAM_LOCAL]);
  aza_json_close(&out);
  AzaStr json = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return json;
}

static const char *text_in(const AzaJson *json, const char *key) {
  return aza_json_str(aza_json_get(json, key)).at;
}

static const char *text_or(const AzaJson *json, const char *key) {
  const char *text = text_in(json, key);
  return text ? text : "";
}

static bool read_song(AzaArena *arena, AzaStr key, AzaStr text, Song *song) {
  const AzaJson *json = text.at ? aza_json_read(arena, text, NULL) : NULL;
  int64_t ms = aza_json_int(aza_json_get(json, "duration_ms"), 0);
  *song = (Song){
      .key = aza_put_text(arena, key),
      .title = text_in(json, "title"),
      .artist = text_in(json, "artist"),
      .album = text_or(json, "album"),
      .duration_ms = ms < 0 || ms > UINT32_MAX ? 0 : (uint32_t)ms,
      .isrc = text_in(json, "isrc"),
      .art = text_in(json, "art"),
      .there = {[STREAM_LOCAL] = text_in(json, "hash"), [STREAM_SPOTIFY] = text_in(json, "spotify"), [STREAM_SOUNDCLOUD] = text_in(json, "soundcloud")},
  };
  return song->title && song->artist;
}

static AzaStr copy_json(AzaArena *arena, const Copy *copy) {
  AzaBuf buf = {0};
  AzaJsonOut out = {.buf = &buf};
  aza_json_open(&out);
  aza_json_key(&out, "on");
  aza_json_put_bool(&out, copy->on);
  put_some(&out, "id", copy->id);
  aza_json_key(&out, "songs");
  aza_json_open_list(&out);
  for (size_t i = 0; i < copy->songs.count; i++) aza_json_put_str(&out, copy->songs.items[i]);
  aza_json_close_list(&out);
  aza_json_key(&out, "name");
  aza_json_put_text(&out, copy->name ? copy->name : "");
  aza_json_close(&out);
  AzaStr json = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return json;
}

static Copy read_copy(AzaArena *arena, AzaStr text) {
  const AzaJson *json = text.at ? aza_json_read(arena, text, NULL) : NULL;
  Copy copy = {.on = aza_json_true(aza_json_get(json, "on")), .id = text_in(json, "id"), .name = text_or(json, "name")};
  AZA_EACH(song, aza_json_get(json, "songs")) {
    if (aza_json_str(song).at) AZA_PUSH(&copy.songs, aza_json_str(song));
  }
  return copy;
}

// ---- reading --------------------------------------------------------------------------------------

typedef struct {
  AzaArena *arena;
  const char *id;
  Songs songs;
  StreamSource service;
  Copy copy;
  const char *name;  // NULL: the playlist is gone
} Reading;

#define ENTRIES_SQL "SELECT id, song FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0' ORDER BY position, id"

static bool read_entries(AzaDb *db, void *context) {
  Reading *its = context;
  AzaQuery *query = SQL_ASK(db, ENTRIES_SQL, v_text(its->id));
  while (aza_next(query)) {
    AzaStr key = aza_col_str(query, 0);
    Song song;
    aza_split(&key, AZA_STR("/"));
    if (key.at && read_song(its->arena, key, aza_col_str(query, 1), &song)) AZA_PUSH(&its->songs, song);
  }
  return aza_db_good(db);
}

// From malloc.
static Songs entries_of(StreamCore *core, AzaArena *arena, const char *id) {
  Reading its = {.arena = arena, .id = id};
  stream_library_read(core->lib, read_entries, &its);
  return its.songs;
}

static bool read_copy_row(AzaDb *db, void *context) {
  Reading *its = context;
  const char *sql = its->service == STREAM_SPOTIFY ? "SELECT ifnull(name, ''), spotify FROM playlists WHERE id = ?1" : "SELECT ifnull(name, ''), soundcloud FROM playlists WHERE id = ?1";
  AzaQuery *query = SQL_ASK(db, sql, v_text(its->id));
  if (!aza_next(query)) return aza_db_good(db);
  its->name = aza_put_text(its->arena, aza_col_str(query, 0));
  its->copy = read_copy(its->arena, aza_col_str(query, 1));
  aza_done(query);
  return aza_db_good(db);
}

// Its name, or NULL when the playlist is gone.
static const char *copy_of(StreamCore *core, AzaArena *arena, const char *id, StreamSource service, Copy *copy) {
  Reading its = {.arena = arena, .id = id, .service = service};
  stream_library_read(core->lib, read_copy_row, &its);
  *copy = its.copy;
  return its.name;
}

typedef struct {
  const char *collection;
  AzaStr id;
  const char *field;
  AzaValue value;
} Field;

static bool write_field(AzaTx *tx, void *context) {
  const Field *its = context;
  aza_set_field(tx, its->collection, its->id, its->field, its->value);
  return aza_db_good(aza_tx_db(tx));
}

static void set_copy(StreamCore *core, const char *id, StreamSource service, const Copy *copy) {
  AzaArena arena = {0};
  stream_library_share(core->lib, write_field, &(Field){"playlists", aza_str(id), COLUMNS[service], v_str(copy_json(&arena, copy))});
  aza_arena_free(&arena);
}

void stream_db_copy_ids(AzaDb *db, StreamIds *ids) {
  AzaQuery *query = aza_query(db, "SELECT spotify ->> 'id', soundcloud ->> 'id' FROM playlists", "");
  while (aza_next(query)) {
    for (int i = 0; i < 2; i++) {
      StreamId id = stream_id_str(aza_col_str(query, i));
      if (id) AZA_PUSH(ids, id);
    }
  }
}

void stream_db_copies(StreamCore *core, AzaDb *db, AzaArena *arena, StreamId playlist, StreamPage *page, AzaWatch *watch) {
  Reading its = {.arena = arena, .id = bare(playlist)};
  if (watch) {
    aza_watch_reads(watch, db, ENTRIES_SQL);
    aza_watch_reads(watch, db, "SELECT ifnull(name, ''), spotify, soundcloud FROM playlists WHERE id = ?1");
  }
  read_entries(db, &its);
  StreamCopy *copies = AZA_PUTS(arena, StreamCopy, 2);
  uint32_t count = 0;
  for (int i = 0; i < 2; i++) {
    its.service = SERVICES[i];
    its.name = NULL;
    its.copy = (Copy){0};
    read_copy_row(db, &its);
    if (!its.name) continue;
    StreamCopy *copy = &copies[count++];
    *copy = (StreamCopy){.service = its.service, .on = its.copy.on, .id = stream_id(its.copy.id), .total = (uint32_t)its.songs.count};
    for (size_t k = 0; k < its.songs.count; k++) copy->found += its.songs.items[k].there[its.service] != NULL;
    pthread_mutex_lock(&core->copying->lock);
    Kept *kept = kept_of(core->copying, playlist);
    copy->syncing = kept->syncing[its.service];
    copy->problem = aza_put_text(arena, aza_str(kept->problem[its.service]));
    pthread_mutex_unlock(&core->copying->lock);
    free(its.copy.songs.items);
  }
  page->copies = count ? copies : NULL;
  page->copy_count = count;
  free(its.songs.items);
}

// ---- editing --------------------------------------------------------------------------------------

static AzaStr first_artist(const char *artist) {
  AzaStr all = aza_str(artist);
  size_t end = 0;
  while (end < all.length && all.at[end] != ',' && all.at[end] != '&') end++;
  return aza_upto(all, end);
}

typedef struct {
  AzaArena arena;
  AzaBuf sql;
  AZA_LIST(AzaValue) values;
  AZA_LIST(StreamSong) songs;
  StreamTexts hashes;
  AZA_LIST(StreamId) ids;
} Candidates;

static bool read_candidates(AzaDb *db, void *context) {
  Candidates *its = context;
  AzaQuery *query = aza_query_values(db, its->sql.at, its->values.items, its->values.count);
  while (aza_next(query)) {
    AZA_PUSH(&its->hashes, aza_put_str(&its->arena, aza_col_str(query, 0)));
    AZA_PUSH(&its->ids, stream_id_str(aza_col_str(query, 4)));
    AZA_PUSH(&its->songs, ((StreamSong){.title = aza_put_text(&its->arena, aza_col_str(query, 1)), .artist = aza_put_text(&its->arena, aza_col_str(query, 2)), .duration_ms = (uint32_t)aza_col_int(query, 3)}));
  }
  return aza_db_good(db);
}

static StreamSong tags_of(const Song *song) {
  return (StreamSong){.title = song->title, .artist = song->artist, .duration_ms = song->duration_ms, .isrc = song->isrc};
}

// Your file that's this song, by its hash; or NULL. Looked for by its title, or by the words of both in any field.
// With `id` any file will do, one just found too, whose hash isn't known yet: "" then.
static const char *find_file(StreamCore *core, AzaArena *arena, const Song *song, StreamId *id) {
  Candidates c = {0};
  const char *title = stream_sorting(&c.arena, aza_str(song->title));
  AzaStr words = aza_put_format(&c.arena, "%s %s", stream_sorting(&c.arena, first_artist(song->artist)), title);
  AZA_PUSH(&c.values, v_text(title));
  aza_add_text(&c.sql, id ? "SELECT coalesce(hash, ''), title, artist, ms, id FROM tracks WHERE source = 0 AND (k_title = ?1 OR ("
                          : "SELECT hash, title, artist, ms, id FROM tracks WHERE source = 0 AND hash IS NOT NULL AND (k_title = ?1 OR (");
  while (words.at && c.values.count < 9) {
    AzaStr word = aza_split(&words, AZA_STR(" "));
    if (word.length < 2) continue;
    AZA_PUSH(&c.values, v_str(aza_put_str(&c.arena, word)));
    aza_add_format(&c.sql, "%sinstr(k_artist || ' ' || k_title, ?%zu) > 0", c.values.count > 2 ? " AND " : "", c.values.count);
  }
  aza_add_text(&c.sql, c.values.count > 1 ? ")) ORDER BY path IS NULL LIMIT 64" : "0)) ORDER BY path IS NULL LIMIT 64");
  stream_library_read(core->lib, read_candidates, &c);
  StreamSong want = tags_of(song);
  ptrdiff_t best = stream_best_match(&want, c.songs.items, c.songs.count);
  const char *hash = best < 0 ? NULL : aza_put_text(arena, c.hashes.items[best]);
  if (hash && id) *id = c.ids.items[best];
  aza_free(&c.sql);
  free(c.values.items);
  free(c.songs.items);
  free(c.hashes.items);
  free(c.ids.items);
  aza_arena_free(&c.arena);
  return hash;
}

// A song as a playlist holds it, from wherever it was added.
static Song song_of(StreamCore *core, AzaArena *arena, const StreamTrack *track) {
  Song song = {
      .key = aza_put_format(arena, "%012llx", aza_random_u64() & 0xffffffffffff).at,
      .title = track->title,
      .artist = track->artist,
      .album = track->album,
      .duration_ms = track->duration_ms,
      .art = track->art && strncmp(track->art, "http", 4) == 0 ? track->art : NULL,
  };
  if (track->source == STREAM_LOCAL) song.there[STREAM_LOCAL] = stream_hash_now(core, arena, track->id);
  else song.there[track->source] = stream_text(track->id);
  // The same song among your files plays from there when that's the better copy.
  if (!song.there[STREAM_LOCAL]) song.there[STREAM_LOCAL] = find_file(core, arena, &song, NULL);
  return song;
}

typedef struct {
  const char *id;
  const char *name;
  AzaStr copies[2];
  Songs songs;          // to add at the end
  const char **gone;    // rows to take out
  size_t gone_count;
  const char *key;
  const char *before;   // or NULL
  Step *step;           // told what was there before; or NULL
} Edit;

static void append(AzaTx *tx, const Edit *edit) {
  if (!edit->songs.count) return;
  AzaArena arena = {0};
  AzaStr last = aza_one_str(aza_tx_db(tx), &arena, "SELECT max(position) FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0'", "t", edit->id);
  AzaStr *places = AZA_PUTS(&arena, AzaStr, edit->songs.count);
  aza_order_evenly(&arena, last, AZA_NONE, places, edit->songs.count);
  for (size_t i = 0; i < edit->songs.count; i++) {
    const Song *song = &edit->songs.items[i];
    AzaSet fields[] = {{"position", v_str(places[i])}, {"song", v_str(song_json(&arena, song))}};
    AzaStr row = aza_put_format(&arena, "%s/%s", edit->id, song->key);
    aza_insert(tx, "entries", row, fields, 2);
    if (edit->step) step_row(edit->step, row);
  }
  aza_arena_free(&arena);
}

static bool write_new(AzaTx *tx, void *context) {
  const Edit *edit = context;
  AzaSet fields[] = {{"name", v_text(edit->name)}, {"spotify", v_str(edit->copies[0])}, {"soundcloud", v_str(edit->copies[1])}, {"made", v_int(aza_now_ms())}};
  aza_insert(tx, "playlists", aza_str(edit->id), fields, 4);
  append(tx, edit);
  return aza_db_good(aza_tx_db(tx));
}

static bool write_changes(AzaTx *tx, void *context) {
  const Edit *edit = context;
  if (edit->step) edit->step->rows.count = 0;  // tried again
  for (size_t i = 0; i < edit->gone_count; i++) {
    if (edit->step) step_gone(edit->step, aza_tx_db(tx), aza_str(edit->gone[i]));
    aza_erase(tx, "entries", aza_str(edit->gone[i]));
  }
  append(tx, edit);
  return aza_db_good(aza_tx_db(tx));
}

static void copy_soon(StreamCore *core, StreamId playlist);

static void add_tracks(StreamCore *core, AzaArena *arena, const StreamTrackList *tracks, Songs *songs) {
  for (size_t i = 0; i < tracks->count; i++) AZA_PUSH(songs, song_of(core, arena, tracks->items[i]));
}

static StreamItem new_playlist(StreamCore *core, AzaArena *arena, const char *name, uint32_t copies, const StreamTrackList *tracks) {
  AzaStr trimmed = aza_trim(aza_str(name));
  Edit edit = {
      .id = aza_put_format(arena, "%016llx", aza_random_u64()).at,
      .name = trimmed.length ? aza_put_text(arena, trimmed) : "New Playlist",
  };
  for (int i = 0; i < 2; i++) edit.copies[i] = copy_json(arena, &(Copy){.on = copies >> SERVICES[i] & 1});
  add_tracks(core, arena, tracks, &edit.songs);
  stream_library_share(core->lib, write_new, &edit);
  free(edit.songs.items);
  StreamId id = stream_id_format("%s%s", PREFIX, edit.id);
  copy_soon(core, id);
  StreamItem item;
  if (stream_library_item(core->lib, arena, id, &item)) return item;
  return (StreamItem){.id = id, .kind = STREAM_PLAYLIST, .source = STREAM_LOCAL, .title = edit.name, .subtitle = ""};
}

typedef struct {
  const char *name;
  uint32_t copies;
  bool has_songs;
  StreamList songs;
  StreamId playlist;
  const StreamId *keys;
  uint32_t count;
  StreamId key;
  StreamId before;
  StreamSource service;
  bool on;
  uint64_t showing;
} Wanted;

static void answer_item(StreamAsk *ask, StreamItem item) {
  StreamItem *kept = AZA_PUT(&ask->arena, StreamItem);
  *kept = stream_put_item(&ask->arena, &item);
  ask->answer.item = kept;
}

static bool create(StreamAsk *ask, AzaError *error) {
  const Wanted *its = STREAM_WITH(Wanted, ask);
  StreamTrackList tracks = {0};
  if (its->has_songs && !stream_songs_or_fetch(ask->core, &its->songs, &tracks, ask->cancel, error)) return false;
  answer_item(ask, new_playlist(ask->core, &ask->arena, its->name, its->copies, &tracks));
  stream_drop_tracks(&tracks);
  return true;
}

StreamTicket stream_create_playlist(StreamCore *core, const char *name, uint32_t copies, const StreamList *songs, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Wanted));
  *STREAM_WITH(Wanted, ask) = (Wanted){
      .name = aza_put_text(&ask->arena, aza_str(name)), .copies = copies, .has_songs = songs != NULL, .songs = songs ? stream_put_list(&ask->arena, *songs) : (StreamList){0}};
  return stream_ask_go(ask, create);
}

static bool add(StreamAsk *ask, AzaError *error) {
  const Wanted *its = STREAM_WITH(Wanted, ask);
  StreamTrackList tracks = {0};
  if (!stream_songs_or_fetch(ask->core, &its->songs, &tracks, ask->cancel, error)) return false;
  Edit edit = {.id = bare(its->playlist), .step = step_new(PUT_IN, bare(its->playlist))};
  add_tracks(ask->core, &ask->arena, &tracks, &edit.songs);
  stream_library_share(ask->core->lib, write_changes, &edit);
  step_keep(ask->core->copying, edit.step);
  free(edit.songs.items);
  stream_drop_tracks(&tracks);
  copy_soon(ask->core, its->playlist);
  return true;
}

StreamTicket stream_add_songs(StreamCore *core, StreamId playlist, StreamList songs, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Wanted));
  *STREAM_WITH(Wanted, ask) = (Wanted){.playlist = playlist, .songs = stream_put_list(&ask->arena, songs)};
  // What may have to be fetched first doesn't hold up the other edits.
  bool here = songs.kind != STREAM_SONGS_OF || stream_source_of(songs.of) == STREAM_LOCAL;
  return here ? stream_ask_in_order(ask, add) : stream_ask_go(ask, add);
}

static StreamAsk *quiet_edit(StreamCore *core, Wanted wanted) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Wanted));
  *STREAM_WITH(Wanted, ask) = wanted;
  ask->quiet = true;
  return ask;
}

static bool write_name(AzaTx *tx, void *context) {
  const Edit *edit = context;
  AzaStr before = aza_one_str(aza_tx_db(tx), &edit->step->arena, "SELECT name FROM playlists WHERE id = ?1", "t", edit->id);
  edit->step->before = before.at;
  aza_set_field(tx, "playlists", aza_str(edit->id), "name", v_text(edit->name));
  return aza_db_good(aza_tx_db(tx));
}

static bool rename_it(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Wanted *its = STREAM_WITH(Wanted, ask);
  Edit edit = {.id = bare(its->playlist), .name = its->name, .step = step_new(NAMED, bare(its->playlist))};
  stream_library_share(ask->core->lib, write_name, &edit);
  step_keep(ask->core->copying, edit.step);
  stream_shown(ask->core, its->showing);
  copy_soon(ask->core, its->playlist);
  return true;
}

void stream_rename_playlist(StreamCore *core, StreamId playlist, const char *name) {
  AzaStr trimmed = aza_trim(aza_str(name));
  if (!trimmed.length) return;
  StreamAsk *ask = quiet_edit(core, (Wanted){.playlist = playlist});
  Wanted *its = STREAM_WITH(Wanted, ask);
  its->name = aza_put_text(&ask->arena, trimmed);
  its->showing = stream_show(core, STREAM_SHOW_NAME, playlist, true, NULL, its->name);
  stream_ask_in_order(ask, rename_it);
}

static bool write_deleted(AzaTx *tx, void *context) {
  Step *step = context;
  AzaStr id = aza_str(step->playlist);
  step->rows.count = 0;
  StreamTexts rows = {0};
  AzaArena arena = {0};
  AzaQuery *query = SQL_ASK(aza_tx_db(tx), "SELECT id FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0'", v_str(id));
  while (aza_next(query)) AZA_PUSH(&rows, aza_put_str(&arena, aza_col_str(query, 0)));
  for (size_t i = 0; i < rows.count; i++) step_gone(step, aza_tx_db(tx), rows.items[i]);
  free(rows.items);
  aza_arena_free(&arena);
  aza_delete(tx, "playlists", id);
  aza_clear_under(tx, "entries", id);
  return aza_db_good(aza_tx_db(tx));
}

static bool delete_it(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Wanted *its = STREAM_WITH(Wanted, ask);
  Step *step = step_new(DELETED, bare(its->playlist));
  step->pinned = stream_is_pinned(ask->core, its->playlist);
  stream_unpin(ask->core, its->playlist);
  stream_library_share(ask->core->lib, write_deleted, step);
  step_keep(ask->core->copying, step);
  return true;
}

// Gone from every device. Its copies elsewhere stay, as yours.
void stream_delete_playlist(StreamCore *core, StreamId playlist) {
  stream_ask_in_order(quiet_edit(core, (Wanted){.playlist = playlist}), delete_it);
}

static bool take_out(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Wanted *its = STREAM_WITH(Wanted, ask);
  Edit edit = {.id = bare(its->playlist), .gone = AZA_PUTS(&ask->arena, const char *, its->count + 1), .gone_count = its->count, .step = step_new(TOOK_OUT, bare(its->playlist))};
  for (uint32_t i = 0; i < its->count; i++) edit.gone[i] = stream_text(its->keys[i]);
  stream_library_share(ask->core->lib, write_changes, &edit);
  step_keep(ask->core->copying, edit.step);
  copy_soon(ask->core, its->playlist);
  return true;
}

void stream_remove_songs(StreamCore *core, StreamId playlist, const StreamId *keys, uint32_t count) {
  if (!count) return;
  StreamAsk *ask = quiet_edit(core, (Wanted){.playlist = playlist, .count = count});
  StreamId *copy = AZA_PUTS(&ask->arena, StreamId, count);
  memcpy(copy, keys, count * sizeof *copy);
  STREAM_WITH(Wanted, ask)->keys = copy;
  stream_ask_in_order(ask, take_out);
}

static bool write_moved(AzaTx *tx, void *context) {
  const Edit *edit = context;
  AzaArena arena = {0};
  AzaStr last = AZA_NONE;   // the place of the row before the one looked at
  AzaStr after = AZA_NONE;
  bool found = false;
  AzaQuery *query = SQL_ASK(aza_tx_db(tx), "SELECT id, position FROM entries WHERE id > ?1 || '/' AND id < ?1 || '0' AND id <> ?2 ORDER BY position, id", v_text(edit->id), v_text(edit->key));
  while (!found && aza_next(query)) {
    found = edit->before && aza_same(aza_col_str(query, 0), aza_str(edit->before));
    AzaStr place = aza_put_str(&arena, aza_col_str(query, 1));
    if (found) after = place;
    else last = place;
  }
  if (found) aza_done(query);
  AzaStr place = aza_one_str(aza_tx_db(tx), &edit->step->arena, "SELECT position FROM entries WHERE id = ?1", "t", edit->key);
  edit->step->rows.count = 0;
  step_row(edit->step, aza_str(edit->key));
  edit->step->before = place.at;
  aza_set_field(tx, "entries", aza_str(edit->key), "position", v_str(aza_order_between(&arena, last, after)));
  aza_arena_free(&arena);
  return aza_db_good(aza_tx_db(tx));
}

static bool move_it(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Wanted *its = STREAM_WITH(Wanted, ask);
  Edit edit = {.id = bare(its->playlist), .key = stream_text(its->key), .before = its->before ? stream_text(its->before) : NULL, .step = step_new(MOVED, bare(its->playlist))};
  stream_library_share(ask->core->lib, write_moved, &edit);
  step_keep(ask->core->copying, edit.step);
  copy_soon(ask->core, its->playlist);
  return true;
}

void stream_move_song(StreamCore *core, StreamId playlist, StreamId key, StreamId before) {
  stream_ask_in_order(quiet_edit(core, (Wanted){.playlist = playlist, .key = key, .before = before}), move_it);
}

// ---- taken back -----------------------------------------------------------------------------------

typedef struct {
  const Step *step;
  size_t count;  // songs that came back, or went
  AzaArena arena;
  AzaStr name;
  bool gone;
} Back;

static bool write_back(AzaTx *tx, void *context) {
  Back *back = context;
  const Step *step = back->step;
  back->count = 0;
  if (step->what == DELETED) aza_restore(tx, "playlists", aza_str(step->playlist));
  AzaArena scratch = {0};
  back->gone = !aza_one_str(aza_tx_db(tx), &scratch, "SELECT id FROM playlists WHERE id = ?1", "t", step->playlist).at;
  aza_arena_free(&scratch);
  if (back->gone) return aza_db_good(aza_tx_db(tx));  // deleted since, maybe on another device
  if (step->what == NAMED && step->before) aza_set_field(tx, "playlists", aza_str(step->playlist), "name", v_text(step->before));
  for (size_t i = 0; i < step->rows.count; i++) {
    AzaStr row = aza_str(step->rows.items[i].id);
    if (step->what == PUT_IN) back->count += aza_erase(tx, "entries", row);
    else if (step->what == MOVED) back->count += step->before && aza_set_field(tx, "entries", row, "position", v_text(step->before));
    else back->count += aza_insert(tx, "entries", row, (AzaSet[]){{"position", v_str(step->rows.items[i].position)}, {"song", v_str(step->rows.items[i].song)}}, 2);
  }
  back->name = aza_one_str(aza_tx_db(tx), &back->arena, "SELECT name FROM playlists WHERE id = ?1", "t", step->playlist);
  return aza_db_good(aza_tx_db(tx));
}

static void say_back(AzaBuf *said, const Back *back) {
  const char *name = back->name.at ? back->name.at : "";
  switch (back->step->what) {
    case TOOK_OUT: aza_add_format(said, back->count == 1 ? "%zu song is back" : "%zu songs are back", back->count); break;
    case PUT_IN: aza_add_format(said, back->count == 1 ? "%zu song taken out again" : "%zu songs taken out again", back->count); break;
    case DELETED: aza_add_format(said, "“%s” is back", name); break;
    case NAMED: aza_add_format(said, "Named “%s” again", name); break;
    case MOVED: aza_add_text(said, "Moved back"); break;
  }
}

static bool undo(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  Step *step = NULL;
  pthread_mutex_lock(&core->copying->lock);
  if (core->copying->steps.count) step = core->copying->steps.items[--core->copying->steps.count];
  pthread_mutex_unlock(&core->copying->lock);
  if (!step) return aza_fail(error, AZA_FAILED, "Nothing to undo");
  Back back = {.step = step};
  StreamId id = stream_id_format("%s%s", PREFIX, step->playlist);
  AzaBuf said = {0};
  stream_library_share(core->lib, write_back, &back);
  bool nothing = back.gone || (!back.count && (step->what == TOOK_OUT || step->what == PUT_IN || step->what == MOVED));
  StreamItem item;
  if (step->pinned && stream_library_item(core->lib, &back.arena, id, &item)) stream_pin(core, &item);
  say_back(&said, &back);
  ask->answer.text = aza_put_text(&ask->arena, aza_all(&said));
  if (!nothing) copy_soon(core, id);
  aza_free(&said);
  aza_arena_free(&back.arena);
  step_free(step);
  return !nothing || aza_fail(error, AZA_FAILED, back.gone ? "That playlist is gone" : "There is nothing left to undo there");
}

StreamTicket stream_undo(StreamCore *core, StreamDone done, void *context) {
  return stream_ask_in_order(stream_ask_new(core, done, context, 0), undo);
}

static bool keep_copy(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Wanted *its = STREAM_WITH(Wanted, ask);
  Copy copy;
  if (its->service == STREAM_LOCAL || !copy_of(ask->core, &ask->arena, bare(its->playlist), its->service, &copy)) return true;
  copy.on = its->on;
  set_copy(ask->core, bare(its->playlist), its->service, &copy);
  free(copy.songs.items);
  copy_soon(ask->core, its->playlist);
  return true;
}

void stream_set_copy_on(StreamCore *core, StreamId playlist, StreamSource service, bool on) {
  stream_ask_in_order(quiet_edit(core, (Wanted){.playlist = playlist, .service = service, .on = on}), keep_copy);
}

// ---- from a link ----------------------------------------------------------------------------------

typedef struct {
  AzaStr host;   // in lower case
  AzaStr parts[16];
  size_t count;
} Link;

static bool read_link(AzaArena *arena, AzaStr text, Link *link) {
  *link = (Link){0};
  ptrdiff_t scheme = aza_find(text, AZA_STR("://"));
  if (scheme <= 0) return false;
  AzaStr rest = aza_from(text, (size_t)scheme + 3);
  for (size_t i = 0; i < rest.length; i++) {
    if (rest.at[i] == '?' || rest.at[i] == '#') rest.length = i;
  }
  AzaStr host = aza_split(&rest, AZA_STR("/"));
  ptrdiff_t port = aza_find(host, AZA_STR(":"));
  link->host = stream_lowered(arena, port < 0 ? host : aza_upto(host, (size_t)port));
  while (rest.at && link->count < 16) {
    AzaStr part = aza_split(&rest, AZA_STR("/"));
    if (part.length) link->parts[link->count++] = part;
  }
  return link->host.length > 0;
}

static bool is_of(AzaStr host, const char *domain) {
  AzaStr ending = aza_str(domain);
  if (aza_same(host, ending)) return true;
  return host.length > ending.length && aza_ends(host, ending) && host.at[host.length - ending.length - 1] == '.';
}

static bool not_one(AzaError *error) {
  return aza_fail(error, AZA_FAILED, "Paste a link to a Spotify or SoundCloud playlist or album");
}

static bool names_songs(AzaStr kind) {
  return aza_same(kind, AZA_STR("playlist")) || aza_same(kind, AZA_STR("album"));
}

// Where a short link leads.
static const char *follow(StreamCore *core, AzaArena *arena, const char *link, AzaCancel *cancel, AzaError *error) {
  for (int hop = 0; hop < 8; hop++) {
    Link parts;
    if (!read_link(arena, aza_str(link), &parts) || !aza_starts(parts.host, AZA_STR("on."))) return link;
    AzaAnswer answer = {0};
    bool good = aza_http(core->http, &(AzaAsk){.url = link, .keep_redirects = true, .cancel = cancel}, &answer, error);
    const char *to = good ? aza_put_text(arena, aza_str(aza_header(&answer, "location"))) : NULL;
    aza_answer_free(&answer);
    if (!good) return NULL;
    if (!to) return link;
    link = to;
  }
  return link;
}

// `https://open.spotify.com/playlist/…`, `spotify:album:…`, `https://soundcloud.com/…/sets/…` or a short
// `on.soundcloud.com` link, as the id it goes by here.
static bool link_id(StreamCore *core, AzaArena *arena, AzaStr text, StreamId *id, AzaCancel *cancel, AzaError *error) {
  Link link;
  if (aza_starts(text, AZA_STR("spotify:"))) {
    AzaStr kind = stream_id_kind(text);
    AzaStr rest = stream_id_rest(text);
    *id = names_songs(kind) && rest.length ? stream_id_format("spotify:%.*s:%.*s", AZA_ARG(kind), AZA_ARG(rest)) : 0;
    return *id || not_one(error);
  }
  if (!read_link(arena, text, &link)) return not_one(error);
  if (is_of(link.host, "spotify.com")) {
    // `/playlist/<id>`, or `/intl-xx/playlist/<id>`.
    size_t i = 0;
    while (i < link.count && !names_songs(link.parts[i])) i++;
    if (i + 1 >= link.count) return not_one(error);
    *id = stream_id_format("spotify:%.*s:%.*s", AZA_ARG(link.parts[i]), AZA_ARG(link.parts[i + 1]));
    return true;
  }
  if (!is_of(link.host, "soundcloud.com")) return not_one(error);
  const char *whole = follow(core, arena, aza_put_text(arena, text), cancel, error);
  if (!whole) return false;
  AzaBuf path = {0};
  aza_add_text(&path, "/resolve?");
  aza_add_pair(&path, "url", aza_str(whole));
  const AzaJson *v = stream_cloud_get(core->cloud, arena, path.at, cancel, error);
  aza_free(&path);
  if (!v) return false;
  int64_t n = aza_json_int(aza_json_get(v, "id"), 0);
  if (n <= 0 || !aza_same(aza_json_str(aza_json_get(v, "kind")), AZA_STR("playlist"))) return not_one(error);
  *id = stream_id_format("soundcloud:playlist:%lld", (long long)n);
  return true;
}

static bool import(StreamAsk *ask, AzaError *error) {
  const Wanted *its = STREAM_WITH(Wanted, ask);
  StreamCore *core = ask->core;
  StreamId id;
  if (!link_id(core, &ask->arena, aza_str(its->name), &id, ask->cancel, error)) return false;
  if (!stream_fetch_page(core, id, ask->cancel, error)) return false;
  StreamTrackList tracks = {0};
  StreamList list = stream_songs_of(id);
  stream_all_songs(core, &list, &(StreamOrder){0}, &tracks, NULL);
  if (!tracks.count) return aza_fail(error, AZA_FAILED, "That playlist has no songs Stream can find");
  StreamItem from;
  const char *name = stream_library_item(core->lib, &ask->arena, id, &from) ? from.title : "";
  answer_item(ask, new_playlist(core, &ask->arena, name, its->copies, &tracks));
  stream_drop_tracks(&tracks);
  return true;
}

StreamTicket stream_import_link(StreamCore *core, const char *link, uint32_t copies, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Wanted));
  *STREAM_WITH(Wanted, ask) = (Wanted){.name = aza_put_text(&ask->arena, aza_trim(aza_str(link))), .copies = copies};
  if (!STREAM_WITH(Wanted, ask)->name) STREAM_WITH(Wanted, ask)->name = "";
  return stream_ask_go(ask, import);
}

// ---- finding a song -------------------------------------------------------------------------------

static const char *isrc_of(StreamCore *core, AzaArena *arena, const Song *song, AzaCancel *cancel) {
  if (song->isrc) return song->isrc;
  for (int i = 0; i < 2; i++) {
    const char *there = song->there[SERVICES[i]];
    const char *isrc = there ? stream_library_isrc(core->lib, arena, stream_id(there)) : NULL;
    if (isrc) return isrc;
  }
  StreamStreamed row = {0};
  const char *spotify = song->there[STREAM_SPOTIFY];
  StreamWeb *web = spotify ? stream_web_held(core) : NULL;
  if (web) {
    const AzaJson *v = stream_web_get(web, arena, aza_put_format(arena, "/tracks/%.*s", AZA_ARG(stream_id_rest(aza_str(spotify)))).at, cancel, NULL);
    stream_web_drop(web);
    if (v && stream_web_track(arena, v, NULL, &row) && row.isrc) return row.isrc;
  }
  uint64_t n = song->there[STREAM_SOUNDCLOUD] ? stream_cloud_number(stream_id(song->there[STREAM_SOUNDCLOUD])) : 0;
  if (!n) return NULL;
  const AzaJson *v = stream_cloud_get(core->cloud, arena, aza_put_format(arena, "/tracks/%llu", n).at, cancel, NULL);
  return v && stream_cloud_track(arena, v, &row) ? row.isrc : NULL;
}

// The best of these rows for a song, noted in the library.
static const char *best_of(StreamCore *core, AzaArena *arena, const StreamSong *want, const StreamStreamed *rows, size_t count) {
  StreamSong *songs = AZA_PUTS(arena, StreamSong, count + 1);
  for (size_t i = 0; i < count; i++) songs[i] = (StreamSong){.title = rows[i].title, .artist = rows[i].artist, .duration_ms = rows[i].duration_ms, .isrc = rows[i].isrc};
  ptrdiff_t best = stream_best_match(want, songs, count);
  if (best < 0) return NULL;
  stream_library_streamed(core->lib, &rows[best], 1);
  return stream_text(rows[best].id);
}

// `found` stays NULL where it has none and said so.
static bool find_on_spotify(StreamCore *core, AzaArena *arena, const Song *song, const char **found, AzaCancel *cancel, AzaError *error) {
  StreamWeb *web = stream_web_held(core);
  if (!web) return aza_fail(error, AZA_FAILED, "%s", CONNECT_SPOTIFY);
  StreamSong want = tags_of(song);
  want.isrc = isrc_of(core, arena, song, cancel);
  StreamTrack known;
  if (want.isrc && stream_library_with_isrc(core->lib, arena, want.isrc, &known)) {
    *found = stream_text(known.id);
    stream_web_drop(web);
    return true;
  }
  AzaStr first = aza_trim(first_artist(song->artist));
  AzaStr asks[] = {
      want.isrc ? aza_put_format(arena, "isrc:%s", want.isrc) : AZA_NONE,
      aza_put_format(arena, "track:%s artist:%.*s", song->title, AZA_ARG(first)),
      aza_put_format(arena, "%.*s %s", AZA_ARG(first), song->title),
  };
  bool good = true;
  for (int i = 0; i < 3 && good && !*found; i++) {
    if (!asks[i].at) continue;
    AzaBuf path = {0};
    aza_add_text(&path, "/search?");
    aza_add_pair(&path, "q", asks[i]);
    aza_add_text(&path, "&type=track&limit=10");
    const AzaJson *v = stream_web_get(web, arena, path.at, cancel, error);
    aza_free(&path);
    good = v != NULL;
    const AzaJson *items = aza_json_path(v, "tracks.items");
    if (!aza_json_is(items, AZA_LISTED)) continue;
    StreamStreamed *rows = AZA_PUTS(arena, StreamStreamed, items->count + 1);
    size_t count = 0;
    AZA_EACH(one, items) count += stream_web_track(arena, one, NULL, &rows[count]);
    *found = best_of(core, arena, &want, rows, count);
  }
  stream_web_drop(web);
  return good;
}

static bool find_on_cloud(StreamCore *core, AzaArena *arena, const Song *song, const char **found, AzaCancel *cancel, AzaError *error) {
  StreamSong want = tags_of(song);
  want.isrc = isrc_of(core, arena, song, cancel);
  AzaBuf path = {0};
  aza_add_text(&path, "/search/tracks?");
  aza_add_pair(&path, "q", aza_put_format(arena, "%.*s %s", AZA_ARG(aza_trim(first_artist(song->artist))), song->title));
  aza_add_text(&path, "&limit=10");
  const AzaJson *v = stream_cloud_get(core->cloud, arena, path.at, cancel, error);
  aza_free(&path);
  const AzaJson *items = aza_json_get(v, "collection");
  if (!aza_json_is(items, AZA_LISTED)) return v != NULL;
  StreamStreamed *rows = AZA_PUTS(arena, StreamStreamed, items->count + 1);
  size_t count = 0;
  AZA_EACH(one, items) count += stream_cloud_track(arena, one, &rows[count]);
  *found = best_of(core, arena, &want, rows, count);
  return true;
}

// The same song where it plays, the best sounding copy: for one SoundCloud only has encrypted.
bool stream_elsewhere(StreamCore *core, AzaArena *arena, const StreamTrack *track, StreamTrack *other, AzaCancel *cancel) {
  Song song = {.title = track->title, .artist = track->artist, .album = "", .duration_ms = track->duration_ms, .there = {[STREAM_SOUNDCLOUD] = stream_text(track->id)}};
  if (track->source != STREAM_SOUNDCLOUD) song.there[STREAM_SOUNDCLOUD] = NULL;
  song.isrc = isrc_of(core, arena, &song, cancel);
  StreamId file;
  bool found = stream_is_on(core, STREAM_LOCAL) && find_file(core, arena, &song, &file) && stream_library_track(core->lib, arena, file, other);
  const char *there = NULL;
  StreamTrack spotify;
  if (!stream_is_on(core, STREAM_SPOTIFY) || !find_on_spotify(core, arena, &song, &there, cancel, NULL) || !there) return found;
  if (!stream_library_track(core->lib, arena, stream_id(there), &spotify)) return found;
  if (!found || stream_better_copy(&spotify, other)) *other = spotify;
  return true;
}

// ---- keeping the copies ---------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  AzaArena arena;
  AzaCancel *cancel;
  AzaError *error;
  StreamId playlist;
  const char *id;
  StreamSource service;
} Syncing;

static bool spotify_songs(Syncing *s, const char *there, StreamTexts *ids) {
  StreamWeb *web = stream_web_held(s->core);
  if (!web) return aza_fail(s->error, AZA_FAILED, "%s", CONNECT_SPOTIFY);
  StreamJsonList items = {0};
  const char *path = aza_put_format(&s->arena, "/playlists/%.*s/items?limit=100", AZA_ARG(stream_id_rest(aza_str(there)))).at;
  bool good = stream_web_upto(web, &s->arena, path, 10000, &items, s->cancel, s->error);
  stream_web_drop(web);
  if (!good) return false;
  StreamStreamed *rows = AZA_PUTS(&s->arena, StreamStreamed, items.count + 1);
  size_t count = 0;
  for (size_t i = 0; i < items.count; i++) {
    const AzaJson *song = aza_json_get(items.items[i], "item");
    if (!aza_json_is(song, AZA_OBJECT)) song = aza_json_get(items.items[i], "track");
    count += stream_web_track(&s->arena, song, NULL, &rows[count]);
  }
  stream_library_streamed(s->core->lib, rows, count);
  for (size_t i = 0; i < count; i++) AZA_PUSH(ids, stream_str(rows[i].id));
  return true;
}

static bool cloud_songs(Syncing *s, const char *there, StreamTexts *ids) {
  uint64_t n = stream_cloud_number(stream_id(there));
  if (!n) return aza_fail(s->error, AZA_FAILED, "not a SoundCloud playlist");
  const AzaJson *v = stream_cloud_get(s->core->cloud, &s->arena, aza_put_format(&s->arena, "/playlists/%llu?representation=id", n).at, s->cancel, s->error);
  if (!v) return false;
  const AzaJson *songs = aza_json_get(v, "tracks");
  uint64_t *new = AZA_PUTS(&s->arena, uint64_t, aza_json_is(songs, AZA_LISTED) ? songs->count + 1 : 1);
  size_t count = 0;
  AZA_EACH(song, aza_json_is(songs, AZA_LISTED) ? songs : NULL) {
    int64_t number = aza_json_int(aza_json_get(song, "id"), 0);
    if (number <= 0) continue;
    StreamId id = stream_id_format("soundcloud:track:%lld", (long long)number);
    StreamTrack known;
    AZA_PUSH(ids, stream_str(id));
    if (!stream_library_track(s->core->lib, &s->arena, id, &known)) new[count++] = (uint64_t)number;
  }
  StreamStreamedList rows = {0};
  if (count && !stream_cloud_tracks(s->core->cloud, &s->arena, new, count, &rows, s->cancel, s->error)) return false;
  stream_library_streamed(s->core->lib, rows.items, rows.count);
  return true;
}

static void put_ids(AzaJsonOut *out, const StreamTexts *songs, size_t from, size_t to, bool numbers) {
  aza_json_open_list(out);
  for (size_t i = from; i < to && i < songs->count; i++) {
    if (!numbers) aza_json_put_str(out, songs->items[i]);
    else if (stream_cloud_number(stream_id_str(songs->items[i]))) aza_json_put_uint(out, stream_cloud_number(stream_id_str(songs->items[i])));
  }
  aza_json_close_list(out);
}

static const AzaJson *send_web(Syncing *s, StreamWeb *web, const char *method, const char *path, const AzaBuf *body, bool *good) {
  AzaError why = {0};
  const AzaJson *v = stream_web_send(web, &s->arena, method, path, aza_all(body), s->cancel, &why);
  *good = why.problem == AZA_OK || aza_failed_with(s->error, why);
  return v;
}

static bool write_on_spotify(Syncing *s, const char *there, const char *name, const StreamTexts *songs) {
  StreamWeb *web = stream_web_held(s->core);
  if (!web) return aza_fail(s->error, AZA_FAILED, "%s", CONNECT_SPOTIFY);
  AzaStr path = aza_put_format(&s->arena, "/playlists/%.*s", AZA_ARG(stream_id_rest(aza_str(there))));
  const char *items = aza_put_format(&s->arena, "%s/items", path.at).at;
  AzaBuf body = {0};
  AzaJsonOut out = {.buf = &body};
  bool good;
  aza_json_open(&out);
  aza_json_key(&out, "name");
  aza_json_put_text(&out, name);
  aza_json_close(&out);
  send_web(s, web, "PUT", path.at, &body, &good);
  // The first hundred take the place of what's there.
  for (size_t from = 0; good && (from == 0 || from < songs->count); from += PLACES) {
    aza_clear(&body);
    out = (AzaJsonOut){.buf = &body};
    aza_json_open(&out);
    aza_json_key(&out, "uris");
    put_ids(&out, songs, from, from + PLACES, false);
    aza_json_close(&out);
    send_web(s, web, from ? "POST" : "PUT", items, &body, &good);
  }
  aza_free(&body);
  stream_web_drop(web);
  return good;
}

static const char *create_on_spotify(Syncing *s, const char *name, const StreamTexts *songs) {
  StreamWeb *web = stream_web_held(s->core);
  if (!web) {
    aza_fail(s->error, AZA_FAILED, "%s", CONNECT_SPOTIFY);
    return NULL;
  }
  AzaBuf body = {0};
  AzaJsonOut out = {.buf = &body};
  aza_json_open(&out);
  aza_json_key(&out, "name");
  aza_json_put_text(&out, name);
  aza_json_key(&out, "public");
  aza_json_put_bool(&out, false);
  aza_json_key(&out, "description");
  aza_json_put_text(&out, "Kept in sync by Stream");
  aza_json_close(&out);
  bool good;
  const char *id = text_in(send_web(s, web, "POST", "/me/playlists", &body, &good), "uri");
  if (good && !id) aza_fail(s->error, AZA_FAILED, "Spotify didn't make the playlist");
  aza_free(&body);
  stream_web_drop(web);
  return id && write_on_spotify(s, id, name, songs) ? id : NULL;
}

// Makes the copy on SoundCloud, or writes the one that's `there`. Answers its id.
static const char *write_on_cloud(Syncing *s, const char *there, const char *name, const StreamTexts *songs) {
  uint64_t n = there ? stream_cloud_number(stream_id(there)) : 0;
  if (there && !n) {
    aza_fail(s->error, AZA_FAILED, "not a SoundCloud playlist");
    return NULL;
  }
  AzaBuf body = {0};
  AzaJsonOut out = {.buf = &body};
  aza_json_open(&out);
  aza_json_key(&out, "playlist");
  aza_json_open(&out);
  aza_json_key(&out, "title");
  aza_json_put_text(&out, name);
  if (!there) {
    aza_json_key(&out, "sharing");
    aza_json_put_text(&out, "private");
  }
  aza_json_key(&out, "tracks");
  put_ids(&out, songs, 0, songs->count, true);
  aza_json_close(&out);
  aza_json_close(&out);
  AzaError why = {0};
  const char *path = there ? aza_put_format(&s->arena, "/playlists/%llu", n).at : "/playlists";
  const AzaJson *v = stream_cloud_send(s->core->cloud, &s->arena, there ? "PUT" : "POST", path, aza_all(&body), s->cancel, &why);
  aza_free(&body);
  if (why.problem) {
    aza_failed_with(s->error, why);
    return NULL;
  }
  if (there) return there;
  int64_t made = aza_json_int(aza_json_get(v, "id"), 0);
  if (made > 0) return aza_put_format(&s->arena, "soundcloud:playlist:%lld", (long long)made).at;
  aza_fail(s->error, AZA_FAILED, "SoundCloud didn't make the playlist");
  return NULL;
}

static bool same_texts(const StreamTexts *a, const StreamTexts *b) {
  if (a->count != b->count) return false;
  for (size_t i = 0; i < a->count; i++) {
    if (!aza_same(a->items[i], b->items[i])) return false;
  }
  return true;
}

static bool has_text(const StreamTexts *texts, AzaStr text) {
  for (size_t i = 0; i < texts->count; i++) {
    if (aza_same(texts->items[i], text)) return true;
  }
  return false;
}

// What was added or taken out there since it was last written or read here.
static void take_theirs(Syncing *s, const Copy *copy, const StreamTexts *there) {
  Songs entries = entries_of(s->core, &s->arena, s->id);
  Edit edit = {.id = s->id, .gone = AZA_PUTS(&s->arena, const char *, entries.count + 1)};
  for (size_t i = 0; i < entries.count; i++) {
    AzaStr on = aza_str(entries.items[i].there[s->service]);
    if (on.at && has_text(&copy->songs, on) && !has_text(there, on)) edit.gone[edit.gone_count++] = aza_put_format(&s->arena, "%s/%s", s->id, entries.items[i].key).at;
  }
  StreamIds new = {0};
  for (size_t i = 0; i < there->count; i++) {
    if (!has_text(&copy->songs, there->items[i])) AZA_PUSH(&new, stream_id_str(there->items[i]));
  }
  StreamTrackList tracks = {0};
  stream_library_tracks(s->core->lib, new.items, new.count, &tracks);
  add_tracks(s->core, &s->arena, &tracks, &edit.songs);
  stream_library_share(s->core->lib, write_changes, &edit);
  Copy taken = *copy;
  taken.songs = *there;
  set_copy(s->core, s->id, s->service, &taken);
  free(edit.songs.items);
  free(new.items);
  free(entries.items);
  stream_drop_tracks(&tracks);
}

static bool read_there(Syncing *s, const Copy *copy) {
  StreamTexts there = {0};
  AzaError why = {0};
  AzaError *error = s->error;
  s->error = &why;
  bool good = s->service == STREAM_SPOTIFY ? spotify_songs(s, copy->id, &there) : cloud_songs(s, copy->id, &there);
  s->error = error;
  if (good && !same_texts(&there, &copy->songs)) take_theirs(s, copy, &there);
  free(there.items);
  if (good) return true;
  if (!strstr(why.message, "doesn't have this anymore")) return aza_failed_with(error, why);
  set_copy(s->core, s->id, s->service, &(Copy){0});
  return aza_fail(error, AZA_FAILED, "The %s copy was deleted there", NAMES[s->service]);
}

static void find_songs(Syncing *s) {
  Songs entries = entries_of(s->core, &s->arena, s->id);
  for (size_t i = 0; i < entries.count && !aza_cancelled(s->cancel); i++) {
    Song *song = &entries.items[i];
    const char *what = aza_put_format(&s->arena, "%s/%s/%s", s->id, song->key, COLUMNS[s->service]).at;
    if (song->there[s->service] || stream_library_missed(s->core->lib, what, stream_now() - AGAIN_S)) continue;
    const char *found = NULL;
    AzaError why = {0};
    bool asked = s->service == STREAM_SPOTIFY ? find_on_spotify(s->core, &s->arena, song, &found, s->cancel, &why) : find_on_cloud(s->core, &s->arena, song, &found, s->cancel, &why);
    if (found) {
      song->there[s->service] = found;
      stream_library_share(s->core->lib, write_field,
                           &(Field){"entries", aza_put_format(&s->arena, "%s/%s", s->id, song->key), "song", v_str(song_json(&s->arena, song))});
    } else if (asked) {
      stream_library_miss(s->core->lib, what);
    } else {
      aza_log("a song couldn't be looked for (%d)", why.problem);
    }
  }
  free(entries.items);
}

static bool write_there(Syncing *s) {
  Copy copy;
  const char *name = copy_of(s->core, &s->arena, s->id, s->service, &copy);
  if (!name) return aza_fail(s->error, AZA_FAILED, "gone");
  Songs entries = entries_of(s->core, &s->arena, s->id);
  StreamTexts want = {0};
  for (size_t i = 0; i < entries.count; i++) {
    if (entries.items[i].there[s->service]) AZA_PUSH(&want, aza_str(entries.items[i].there[s->service]));
  }
  const char *there = copy.id;
  bool changed = !there || !same_texts(&want, &copy.songs) || strcmp(name, copy.name) != 0;
  bool good = true;
  if (changed && s->service == STREAM_SOUNDCLOUD) good = (there = write_on_cloud(s, there, name, &want)) != NULL;
  else if (changed && there) good = write_on_spotify(s, there, name, &want);
  else if (changed) good = (there = create_on_spotify(s, name, &want)) != NULL;
  if (good && changed) {
    // Switched off or on meanwhile, it stays so.
    Copy now;
    if (copy_of(s->core, &s->arena, s->id, s->service, &now)) set_copy(s->core, s->id, s->service, &(Copy){.on = now.on, .id = there, .songs = want, .name = name});
    free(now.songs.items);
  }
  free(entries.items);
  free(want.items);
  free(copy.songs.items);
  return good;
}

// One copy: takes up what changed there, finds the songs it hasn't got, writes it.
static bool sync_copy(Syncing *s, const Copy *copy) {
  StreamWeb *web = s->service == STREAM_SPOTIFY ? stream_web_held(s->core) : NULL;
  bool connected = web || (s->service == STREAM_SOUNDCLOUD && stream_cloud_signed_in(s->core->cloud));
  if (web) stream_web_drop(web);
  if (!connected) return aza_fail(s->error, AZA_FAILED, "Connect %s in Settings", NAMES[s->service]);
  if (copy->id && !read_there(s, copy)) return false;
  find_songs(s);
  return write_there(s);
}

static void set_state(StreamCore *core, StreamId playlist, StreamSource service, bool syncing, const char *problem) {
  pthread_mutex_lock(&core->copying->lock);
  Kept *kept = kept_of(core->copying, playlist);
  kept->syncing[service] = syncing;
  if (!syncing) {
    free(kept->problem[service]);
    kept->problem[service] = aza_text(aza_str(problem));
  }
  pthread_mutex_unlock(&core->copying->lock);
  stream_feeds_moved(core, STREAM_FEEDS_YOURS);
}

static void take_turn(StreamCopying *copying, StreamId playlist, bool take) {
  pthread_mutex_lock(&copying->lock);
  Kept *kept = kept_of(copying, playlist);
  while (take && kept->busy) pthread_cond_wait(&copying->turn, &copying->lock);
  kept->busy = take;
  if (!take) pthread_cond_broadcast(&copying->turn);
  pthread_mutex_unlock(&copying->lock);
}

static void sync_copies(StreamCore *core, StreamId playlist, AzaCancel *cancel) {
  take_turn(core->copying, playlist, true);
  for (int i = 0; i < 2 && !aza_cancelled(cancel); i++) {
    AzaError error = {0};
    Syncing s = {.core = core, .cancel = cancel, .error = &error, .playlist = playlist, .id = bare(playlist), .service = SERVICES[i]};
    Copy copy;
    bool there = copy_of(core, &s.arena, s.id, s.service, &copy);
    if (there && copy.on && stream_is_on(core, s.service)) {
      set_state(core, playlist, s.service, true, NULL);
      bool good = sync_copy(&s, &copy);
      if (!good) stream_answer_of(&error);
      set_state(core, playlist, s.service, false, good || error.problem == AZA_CANCELLED ? NULL : error.message);
    }
    free(copy.songs.items);
    aza_arena_free(&s.arena);
  }
  take_turn(core->copying, playlist, false);
}

static bool read_playlists(AzaDb *db, void *context) {
  AzaQuery *query = aza_query(db, "SELECT id FROM playlists", "");
  while (aza_next(query)) AZA_PUSH((StreamIds *)context, stream_id_format("%s%.*s", PREFIX, AZA_ARG(aza_col_str(query, 0))));
  return aza_db_good(db);
}

// Brings every playlist's copies up to date, both ways.
void stream_sync_playlists(StreamCore *core, AzaCancel *cancel) {
  StreamIds all = {0};
  stream_library_read(core->lib, read_playlists, &all);
  for (size_t i = 0; i < all.count && !aza_cancelled(cancel); i++) sync_copies(core, all.items[i], cancel);
  free(all.items);
}

typedef struct {
  StreamCore *core;
  StreamId playlist;
  uint64_t edit;
} Soon;

static void copy_now(void *context) {
  Soon *its = context;
  StreamCopying *copying = its->core->copying;
  pthread_mutex_lock(&copying->lock);
  bool last = kept_of(copying, its->playlist)->edits == its->edit;
  pthread_mutex_unlock(&copying->lock);
  if (last && !aza_cancelled(its->core->life)) sync_copies(its->core, its->playlist, its->core->life);
  free(its);
}

// In a moment, so that a run of edits goes out once.
static void copy_soon(StreamCore *core, StreamId playlist) {
  Soon *its = AZA_NEW(Soon);
  *its = (Soon){.core = core, .playlist = playlist};
  pthread_mutex_lock(&core->copying->lock);
  its->edit = ++kept_of(core->copying, playlist)->edits;
  pthread_mutex_unlock(&core->copying->lock);
  if (!aza_run_later(core->pool, PAUSE_MS, copy_now, its)) free(its);
}
