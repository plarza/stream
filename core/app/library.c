#include "library.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "schema.inc"

// ---- opening --------------------------------------------------------------------------------------

#define VALUE(text) {.name = text, .kind = AZA_FIELD_VALUE}
#define FILED(text, when) {.name = text, .kind = AZA_FIELD_VALUE, .file = when}
#define COUNT(array) (sizeof(array) / sizeof *(array))

// Kept the same on every device.
static const AzaField SONGS[] = {  // by the file's SHA-256, which `file` repeats for the engine
    VALUE("path"),  VALUE("size"), VALUE("title"),      VALUE("artist"),  VALUE("albumArtist"), VALUE("album"), VALUE("track"),
    VALUE("disc"),  VALUE("year"), VALUE("durationMs"), VALUE("quality"), VALUE("gain"),        VALUE("peak"),  FILED("art", AZA_FETCH_ALWAYS),
    FILED("file", AZA_FETCH_ON_DEMAND),
};
// `spotify` and `soundcloud`: the copy kept there. `made`: when, in milliseconds.
static const AzaField PLAYLISTS[] = {VALUE("name"), VALUE("spotify"), VALUE("soundcloud"), {.name = "made", .kind = AZA_FIELD_MIN}};
static const AzaField ENTRIES[] = {VALUE("position"), VALUE("song")};  // `<playlist>/<key>`. `song`: as the playlist holds it
static const AzaField PINS[] = {VALUE("position"), VALUE("item"), VALUE("hash")};
static const AzaField PLAYS[] = {VALUE("device"), VALUE("at"), VALUE("track"), VALUE("hash")};  // `<device>/<second>`
static const AzaField PLAYING[] = {VALUE("state")};
static const AzaField SETTINGS[] = {VALUE("value")};
static const AzaCollection COLLECTIONS[] = {
    {"songs", SONGS, COUNT(SONGS)}, {"playlists", PLAYLISTS, COUNT(PLAYLISTS)}, {"entries", ENTRIES, COUNT(ENTRIES)}, {"pins", PINS, COUNT(PINS)},
    {"plays", PLAYS, COUNT(PLAYS)}, {"playing", PLAYING, COUNT(PLAYING)},       {"settings", SETTINGS, COUNT(SETTINGS)},
};

// `text` with each `$` as `row.`.
static void add_columns(AzaBuf *buf, const char *text, const char *row) {
  for (; *text; text++) {
    if (*text == '$') aza_add_format(buf, "%s.", row);
    else aza_add_byte(buf, (uint8_t)*text);
  }
}

// The triggers that keep `names` in step with a table: a thing is found while `when` holds.
static void add_named(AzaBuf *buf, const char *table, const char *kind, const char *title, const char *by, const char *when, const char *columns) {
  AzaBuf new = {0};
  AzaBuf old = {0};
  AzaBuf put = {0};
  add_columns(&new, when, "new");
  add_columns(&old, when, "old");
  aza_add_format(&put, "INSERT INTO names (id, kind, title, by) SELECT new.id, '%s', ", kind);
  add_columns(&put, title, "new");
  aza_add_text(&put, ", ");
  add_columns(&put, by, "new");
  aza_add_format(&put,
                 " WHERE %s\n         ON CONFLICT (id) DO UPDATE SET title = excluded.title, by = excluded.by WHERE title IS NOT excluded.title OR by IS NOT "
                 "excluded.by;",
                 new.at);
  aza_add_format(buf, "CREATE TRIGGER %s_named_in AFTER INSERT ON %s WHEN %s BEGIN %s END;\n", table, table, new.at, put.at);
  aza_add_format(buf, "         CREATE TRIGGER %s_named_on AFTER UPDATE OF %s ON %s WHEN %s OR %s BEGIN\n", table, columns, table, new.at, old.at);
  aza_add_format(buf, "            DELETE FROM names WHERE id = old.id AND NOT (%s); %s END;\n", new.at, put.at);
  aza_add_format(buf, "         CREATE TRIGGER %s_named_out AFTER DELETE ON %s WHEN %s BEGIN DELETE FROM names WHERE id = old.id; END;\n", table, table, old.at);
  aza_free(&new);
  aza_free(&old);
  aza_free(&put);
}

// The song an entry names on a service, noted where nothing better is known.
static void add_stub(AzaBuf *buf, int source, const char *name, const char *quality) {
  aza_add_format(buf,
                 "INSERT INTO tracks (id, source, title, artist, album, ms, quality, good, art, isrc, added, k_title, k_artist, k_album)\n"
                 "             SELECT new.song ->> '%s', %d, ifnull(new.song ->> 'title', ''), ifnull(new.song ->> 'artist', ''), ifnull(new.song ->> 'album', ''),\n"
                 "                ifnull(new.song ->> 'duration_ms', 0), '%s', %u, new.song ->> 'art', new.song ->> 'isrc', unixepoch(),\n"
                 "                lower(ifnull(new.song ->> 'title', '')), lower(ifnull(new.song ->> 'artist', '')), lower(ifnull(new.song ->> 'album', ''))\n"
                 "             WHERE new.song ->> '%s' IS NOT NULL AND NOT EXISTS (SELECT 1 FROM tracks WHERE id = new.song ->> '%s');",
                 name, source, quality, stream_quality(aza_str(quality)), name, name);
}

void stream_add_library_steps(AzaBuf steps[3]) {
  AzaBuf stubs = {0};
  AzaArena arena = {0};
  add_stub(&stubs, 1, "spotify", "OGG 320");
  add_stub(&stubs, 2, "soundcloud", "AAC 160");
  aza_add(&steps[0], stream_replace(&arena, aza_str(TABLES), AZA_STR("STUBS"), aza_all(&stubs)));
  aza_free(&stubs);
  aza_arena_free(&arena);
  add_named(&steps[1], "tracks", "track", "$title", "$artist || ' ' || $album", "$source = 0", "title, artist, album");
  add_named(&steps[1], "albums", "album", "$title", "$artist", "$saved = 1", "title, artist, saved");
  add_named(&steps[1], "artists", "artist", "$name", "''", "$saved = 1", "name, saved");
  add_named(&steps[1], "lists", "playlist", "$name", "$owner", "$saved = 1", "name, owner, saved");
  add_named(&steps[1], "shows", "show", "$title", "$publisher", "$saved = 1", "title, publisher, saved");
  static const char *const columns[] = {"title", "by"};
  static const char *const scopes[] = {"kind"};
  aza_add_index_sql(&steps[2], &(AzaIndex){.name = "words", .table = "names", .id = "n", .columns = columns, .column_count = 2, .scopes = scopes, .scope_count = 1});
}

StreamLibrary *stream_library_open(const char *path, const char *files) {
  StreamLibrary *lib = AZA_NEW(StreamLibrary);
  AzaBuf steps[3] = {0};
  stream_add_library_steps(steps);
  const char *local[3] = {steps[0].at, steps[1].at, steps[2].at};
  lib->files = aza_text(aza_str(files));
  lib->tracks = stream_tracks_new();
  lib->sync = aza_sync_open(&(AzaSyncOptions){
      .path = path, .collections = COLLECTIONS, .collection_count = COUNT(COLLECTIONS), .local = local, .local_count = 3, .files = files});
  lib->store = aza_sync_store(lib->sync);
  for (int i = 0; i < 3; i++) aza_free(&steps[i]);
  return lib;
}

void stream_library_close(StreamLibrary *lib) {
  aza_sync_close(lib->sync);
  stream_tracks_free(lib->tracks);
  free(lib->files);
  free(lib);
}

static bool went_well(bool good, const char *what, const AzaError *error) {
  if (!good && error->problem != AZA_CANCELLED) aza_log("%s failed (%d, %d)", what, error->problem, error->status);
  return good;
}

bool stream_library_read(StreamLibrary *lib, AzaDbWork work, void *context) {
  AzaError error = {0};
  return went_well(aza_read(lib->store, NULL, work, context, &error), "a read of the library", &error);
}

bool stream_library_write(StreamLibrary *lib, AzaDbWork work, void *context) {
  AzaError error = {0};
  return went_well(aza_write(lib->store, work, context, &error), "a write to the library", &error);
}

bool stream_library_share(StreamLibrary *lib, AzaTxWork work, void *context) {
  AzaError error = {0};
  return went_well(aza_sync_write(lib->sync, work, context, &error), "a shared write", &error);
}

typedef struct {
  const char *sql;
  const AzaValue *values;
  size_t count;
  int64_t changed;
} Statement;

static bool run_statement(AzaDb *db, void *context) {
  Statement *its = context;
  its->changed = aza_sql_values(db, its->sql, its->values, its->count);
  return aza_db_good(db);
}

int64_t stream_library_run(StreamLibrary *lib, const char *sql, const AzaValue *values, size_t count) {
  Statement its = {.sql = sql, .values = values, .count = count};
  return stream_library_write(lib, run_statement, &its) ? its.changed : 0;
}

// The first column of the first row, in the arena.
static bool read_statement(AzaDb *db, void *context) {
  struct {
    Statement its;
    AzaArena *arena;
    AzaValue value;
  } *asked = context;
  AzaQuery *query = aza_query_values(db, asked->its.sql, asked->its.values, asked->its.count);
  if (aza_next(query)) {
    asked->value = aza_put_value(asked->arena, aza_col(query, 0));
    aza_done(query);
  }
  return aza_db_good(db);
}

static AzaValue first_value(StreamLibrary *lib, AzaArena *arena, const char *sql, const AzaValue *values, size_t count) {
  struct {
    Statement its;
    AzaArena *arena;
    AzaValue value;
  } asked = {.its = {.sql = sql, .values = values, .count = count}, .arena = arena};
  stream_library_read(lib, read_statement, &asked);
  return asked.value;
}
#define FIRST(lib, arena, sql, ...) first_value(lib, arena, sql, STREAM_VALUES(__VA_ARGS__))

static const char *text_of(AzaArena *arena, AzaValue value) {
  return value.kind == AZA_VALUE_TEXT ? aza_put_text(arena, value.bytes) : NULL;
}

// ---- songs that are shared ------------------------------------------------------------------------

typedef struct {
  StreamId id;
  uint64_t artists;  // what its credits were made of
  const StreamTrack *track;
} Shared;

struct StreamTracks {
  pthread_mutex_t lock;
  Shared *places;
  size_t room;  // a power of two
  size_t count;
};

StreamTracks *stream_tracks_new(void) {
  StreamTracks *tracks = AZA_NEW(StreamTracks);
  pthread_mutex_init(&tracks->lock, NULL);
  tracks->room = 1 << 10;
  tracks->places = AZA_ARRAY(Shared, tracks->room);
  return tracks;
}

void stream_tracks_free(StreamTracks *tracks) {
  if (!tracks) return;
  for (size_t i = 0; i < tracks->room; i++) aza_snap_drop(tracks->places[i].track);
  pthread_mutex_destroy(&tracks->lock);
  free(tracks->places);
  free(tracks);
}

static Shared *place_of(StreamTracks *tracks, StreamId id) {
  size_t at = (size_t)(id * 0x9e3779b97f4a7c15u >> 20) & (tracks->room - 1);
  while (tracks->places[at].id && tracks->places[at].id != id) at = (at + 1) & (tracks->room - 1);
  return &tracks->places[at];
}

// Lets go of songs nobody shows any more, and only then takes more room.
static void make_room(StreamTracks *tracks) {
  Shared *before = tracks->places;
  size_t room = tracks->room;
  size_t shown = 0;
  for (size_t i = 0; i < room; i++) {
    if (!before[i].track) continue;
    if (aza_snap_alone(before[i].track)) {
      aza_snap_drop(before[i].track);
      before[i].track = NULL;
      continue;
    }
    shown++;
  }
  while (shown * 4 >= tracks->room) tracks->room *= 2;
  tracks->places = AZA_ARRAY(Shared, tracks->room);
  tracks->count = shown;
  for (size_t i = 0; i < room; i++) {
    if (before[i].track) *place_of(tracks, before[i].id) = before[i];
  }
  free(before);
}

static bool same_text(const char *a, const char *b) {
  return a == b || (a && b && strcmp(a, b) == 0);
}

static bool same_song(const StreamTrack *a, const StreamTrack *b) {
  return a->artist_id == b->artist_id && a->album_id == b->album_id && a->source == b->source && a->downloaded == b->downloaded && a->remote == b->remote &&
         a->track_number == b->track_number && a->disc_number == b->disc_number && a->duration_ms == b->duration_ms && same_text(a->title, b->title) &&
         same_text(a->artist, b->artist) && same_text(a->album, b->album) && same_text(a->art, b->art) && same_text(a->quality, b->quality);
}

// ---- rows -----------------------------------------------------------------------------------------

static StreamSource source_numbered(int64_t n) {
  return n == 0 ? STREAM_LOCAL : n == 2 ? STREAM_SOUNDCLOUD : STREAM_SPOTIFY;
}

static uint32_t col_u32(AzaQuery *row, int column) {
  int64_t n = aza_col_int(row, column);
  return n < 0 ? 0 : n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

static const char *col_or(AzaQuery *row, int column) {
  const char *text = aza_col_str(row, column).at;
  return text ? text : "";
}

// The row as it is, its texts SQLite's own: good until the next row. Without its credits.
static StreamTrack look_at_row(AzaQuery *row) {
  return (StreamTrack){
      .id = stream_id_str(aza_col_str(row, 0)),
      .source = source_numbered(aza_col_int(row, 1)),
      .title = col_or(row, 2),
      .artist = col_or(row, 3),
      .artist_id = stream_id_str(aza_col_str(row, 4)),
      .album = col_or(row, 6),
      .album_id = stream_id_str(aza_col_str(row, 7)),
      .art = aza_col_str(row, 8).at,
      .duration_ms = col_u32(row, 9),
      .track_number = (uint16_t)col_u32(row, 10),
      .disc_number = (uint16_t)col_u32(row, 11),
      .quality = col_or(row, 12),
      .downloaded = aza_col_int(row, 13) != 0,
      .remote = aza_col_int(row, 14) != 0,
  };
}

// Each credited artist: from the JSON when there are several, else the one there is.
static void read_credits(AzaArena *arena, AzaStr json, StreamTrack *track) {
  const AzaJson *all = json.at ? aza_json_read(arena, json, NULL) : NULL;
  bool sound = aza_json_is(all, AZA_LISTED);
  AZA_EACH(one, all) sound = sound && aza_json_str_at(one, "id").at && aza_json_str_at(one, "name").at;
  size_t count = sound ? all->count : track->artist_id != 0;
  if (!count) return;
  StreamCredit *credits = AZA_PUTS(arena, StreamCredit, count);
  if (!sound) {
    credits[0] = (StreamCredit){.id = track->artist_id, .name = track->artist};
  } else {
    AZA_EACH(one, all) credits[track->artist_count++] = (StreamCredit){.id = stream_id_str(aza_json_str_at(one, "id")), .name = aza_json_str_at(one, "name").at};
  }
  track->artists = credits;
  track->artist_count = (uint32_t)count;
}

StreamTrack stream_row_track(AzaArena *arena, AzaQuery *row) {
  StreamTrack track = look_at_row(row);
  track.title = aza_put_text(arena, aza_str(track.title));
  track.artist = aza_put_text(arena, aza_str(track.artist));
  track.album = aza_put_text(arena, aza_str(track.album));
  track.art = aza_put_text(arena, aza_str(track.art));
  track.quality = aza_put_text(arena, aza_str(track.quality));
  read_credits(arena, aza_col_str(row, 5), &track);
  return track;
}

const StreamTrack *stream_row_held(StreamTracks *tracks, AzaQuery *row) {
  StreamTrack now = look_at_row(row);
  AzaStr json = aza_col_str(row, 5);
  uint64_t artists = json.at ? aza_hash(json) | 1 : 0;
  pthread_mutex_lock(&tracks->lock);
  Shared *place = place_of(tracks, now.id);
  const StreamTrack *track = NULL;
  if (place->track && place->artists == artists && same_song(place->track, &now)) track = aza_snap_hold(place->track);
  pthread_mutex_unlock(&tracks->lock);
  if (track) return track;

  AzaArena arena = {0};
  read_credits(&arena, json, &now);
  track = stream_track_copy(&now);
  aza_arena_free(&arena);
  pthread_mutex_lock(&tracks->lock);
  if ((tracks->count + 1) * 2 > tracks->room) make_room(tracks);
  place = place_of(tracks, now.id);
  const StreamTrack *before = place->track;
  if (!before) tracks->count++;
  *place = (Shared){.id = now.id, .artists = artists, .track = aza_snap_hold(track)};
  pthread_mutex_unlock(&tracks->lock);
  aza_snap_drop(before);
  return track;
}

static StreamKind kind_named(AzaStr kind) {
  if (aza_same(kind, AZA_STR("album"))) return STREAM_ALBUM;
  if (aza_same(kind, AZA_STR("artist"))) return STREAM_ARTIST;
  if (aza_same(kind, AZA_STR("playlist"))) return STREAM_PLAYLIST;
  if (aza_same(kind, AZA_STR("show"))) return STREAM_SHOW;
  return STREAM_TRACK;
}

StreamItem stream_row_item(AzaArena *arena, AzaQuery *row) {
  return (StreamItem){
      .id = stream_id_str(aza_col_str(row, 0)),
      .kind = kind_named(aza_col_str(row, 1)),
      .source = source_numbered(aza_col_int(row, 2)),
      .title = aza_put_text(arena, aza_str(col_or(row, 3))),
      .subtitle = aza_put_text(arena, aza_str(col_or(row, 4))),
      .art = aza_put_text(arena, aza_col_str(row, 5)),
      .downloaded = aza_col_int(row, 6) != 0,
  };
}

bool stream_db_track(AzaDb *db, AzaArena *arena, StreamTrack *track, const char *sql, const AzaValue *values, size_t count) {
  AzaQuery *query = aza_query_values(db, sql, values, count);
  if (!aza_next(query)) return false;
  *track = stream_row_track(arena, query);
  aza_done(query);
  return true;
}

bool stream_db_track_by_id(AzaDb *db, AzaArena *arena, StreamId id, StreamTrack *track) {
  return stream_db_track(db, arena, track, "SELECT " STREAM_SONG " FROM tracks t WHERE t.id = ?1", STREAM_VALUES(v_id(id)));
}

// Whether every song of an album that can be downloaded is.
#define ALBUM_KEPT                                                                     \
  "EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = a.id AND t.path IS NULL)\n"       \
  "    AND NOT EXISTS (SELECT 1 FROM tracks t WHERE t.album_id = a.id AND t.path IS NULL AND ifnull(t.kept, '') = '')"

const char *stream_covers(const char *table) {
  if (strcmp(table, "albums") == 0) {
    return "a.id AS id, 'album' AS kind, a.source AS source, a.title AS title, a.artist AS subtitle, a.art AS art, " ALBUM_KEPT " AS downloaded";
  }
  if (strcmp(table, "artists") == 0) {
    return "a.id AS id, 'artist' AS kind, a.source AS source, a.name AS title, 'Artist' AS subtitle, a.art AS art, 0 AS downloaded";
  }
  if (strcmp(table, "lists") == 0) {
    return "a.id AS id, 'playlist' AS kind, CASE WHEN a.id LIKE 'soundcloud:%' THEN 2 ELSE 1 END AS source, a.name AS title, a.owner AS subtitle,\n"
           "            a.art AS art, 0 AS downloaded";
  }
  if (strcmp(table, "shows") == 0) {
    return "a.id AS id, 'show' AS kind, 1 AS source, a.title AS title, a.publisher AS subtitle, a.art AS art, 0 AS downloaded";
  }
  // Yours: how many songs, and the first cover among them.
  return "'stream:playlist:' || a.id AS id, 'playlist' AS kind, 0 AS source, a.name AS title,\n"
         "            (SELECT count(*) || CASE count(*) WHEN 1 THEN ' song' ELSE ' songs' END FROM entries e WHERE e.id > a.id || '/' AND e.id < a.id || '0') AS subtitle,\n"
         "            (SELECT coalesce((SELECT t.art FROM tracks t WHERE t.hash = e.song ->> 'hash' LIMIT 1), e.song ->> 'art') AS art\n"
         "                FROM entries e WHERE e.id > a.id || '/' AND e.id < a.id || '0' AND art IS NOT NULL ORDER BY e.position, e.id LIMIT 1) AS art,\n"
         "            0 AS downloaded";
}

static bool cover_by_id(AzaDb *db, AzaArena *arena, const char *table, AzaStr id, StreamItem *item) {
  char sql[2048];
  snprintf(sql, sizeof sql, "SELECT %s FROM %s a WHERE a.id = ?1", stream_covers(table), table);
  AzaQuery *query = SQL_ASK(db, sql, v_str(id));
  if (!aza_next(query)) return false;
  *item = stream_row_item(arena, query);
  aza_done(query);
  return true;
}

// Something never saved or opened, but that a song here is on or by.
static bool from_a_song(AzaDb *db, AzaArena *arena, StreamId id, StreamItem *item) {
  StreamKind kind = stream_kind_of(id);
  AzaStr text = stream_str(id);
  AzaQuery *query = NULL;
  if (kind == STREAM_ALBUM) query = SQL_ASK(db, "SELECT album, artist, art FROM tracks WHERE album_id = ?1 AND album <> '' LIMIT 1", v_str(text));
  if (kind == STREAM_ARTIST) query = SQL_ASK(db, "SELECT artist, 'Artist', NULL FROM tracks WHERE artist_id = ?1 AND artists IS NULL LIMIT 1", v_str(text));
  if (!query || !aza_next(query)) return false;
  *item = (StreamItem){.id = id, .kind = kind, .source = stream_source_of(id), .title = aza_put_text(arena, aza_col_str(query, 0)), .subtitle = aza_put_text(arena, aza_col_str(query, 1)), .art = aza_col_str(query, 2).length ? aza_put_text(arena, aza_col_str(query, 2)) : NULL};
  aza_done(query);
  return true;
}

bool stream_db_item(AzaDb *db, AzaArena *arena, StreamId id, StreamItem *item) {
  AzaStr text = stream_str(id);
  AzaStr yours = AZA_STR("stream:playlist:");
  if (aza_starts(text, yours)) return cover_by_id(db, arena, "playlists", aza_from(text, yours.length), item);
  switch (stream_kind_of(id)) {
    case STREAM_ALBUM: return cover_by_id(db, arena, "albums", text, item);
    case STREAM_ARTIST: return cover_by_id(db, arena, "artists", text, item);
    case STREAM_PLAYLIST: return cover_by_id(db, arena, "lists", text, item);
    case STREAM_SHOW: return cover_by_id(db, arena, "shows", text, item);
    case STREAM_TRACK: break;
  }
  StreamTrack track;
  if (!stream_db_track_by_id(db, arena, id, &track)) return false;
  *item = stream_item_of(&track);
  return true;
}

void stream_db_json_items(AzaDb *db, AzaArena *arena, const char *sql, StreamItemList *items) {
  AzaQuery *query = aza_query(db, sql, "");
  while (aza_next(query)) {
    StreamItem item;
    if (stream_read_item(arena, aza_json_read(arena, aza_col_str(query, 0), NULL), &item)) AZA_PUSH(items, item);
  }
}

void stream_drop_tracks(StreamTrackList *tracks) {
  for (size_t i = 0; i < tracks->count; i++) aza_snap_drop(tracks->items[i]);
  free(tracks->items);
  *tracks = (StreamTrackList){0};
}

// ---- small things by name -------------------------------------------------------------------------

char *stream_library_get(StreamLibrary *lib, const char *key) {
  AzaArena arena = {0};
  AzaValue value = FIRST(lib, &arena, "SELECT value FROM kv WHERE key = ?1", v_text(key));
  char *text = value.kind == AZA_VALUE_TEXT ? aza_text(value.bytes) : NULL;
  aza_arena_free(&arena);
  return text;
}

#define SET_SQL "INSERT INTO kv VALUES (?1, ?2) ON CONFLICT (key) DO UPDATE SET value = excluded.value WHERE value <> excluded.value"

void stream_db_set(AzaDb *db, const char *key, AzaStr value) {
  SQL_RUN(db, SET_SQL, v_text(key), v_str(value));
}

void stream_library_set(StreamLibrary *lib, const char *key, const char *value) {
  LIBRARY_RUN(lib, SET_SQL, v_text(key), v_text(value));
}

typedef struct {
  AzaBuf key;
  AzaBuf value;
} Soon;

static bool set_soon(AzaDb *db, void *context) {
  Soon *soon = context;
  stream_db_set(db, soon->key.at, aza_all(&soon->value));
  return aza_db_good(db);
}

static void soon_free(void *context) {
  Soon *soon = context;
  aza_free(&soon->key);
  aza_free(&soon->value);
  free(soon);
}

void stream_library_set_soon(StreamLibrary *lib, const char *key, AzaStr value) {
  Soon *soon = AZA_NEW(Soon);
  aza_add_text(&soon->key, key);
  aza_add(&soon->value, value);
  aza_write_lazy(lib->store, set_soon, soon, soon_free);
}

// ---- songs ----------------------------------------------------------------------------------------

typedef struct {
  AzaArena *arena;
  StreamId id;
  StreamTrack *track;
  StreamItem *item;
  const char *sql;
  AzaValue value;
  bool found;
} One;

static bool read_track(AzaDb *db, void *context) {
  One *one = context;
  one->found = stream_db_track(db, one->arena, one->track, one->sql, &one->value, 1);
  return aza_db_good(db);
}

static bool one_track(StreamLibrary *lib, AzaArena *arena, const char *sql, AzaValue value, StreamTrack *track) {
  One one = {.arena = arena, .track = track, .sql = sql, .value = value};
  return stream_library_read(lib, read_track, &one) && one.found;
}

bool stream_library_track(StreamLibrary *lib, AzaArena *arena, StreamId id, StreamTrack *track) {
  return one_track(lib, arena, "SELECT " STREAM_SONG " FROM tracks t WHERE t.id = ?1", v_id(id), track);
}

bool stream_library_with_hash(StreamLibrary *lib, AzaArena *arena, const char *hash, StreamTrack *track) {
  return one_track(lib, arena, "SELECT " STREAM_SONG " FROM tracks t WHERE t.hash = ?1 ORDER BY t.path IS NULL LIMIT 1", v_text(hash), track);
}

bool stream_library_with_isrc(StreamLibrary *lib, AzaArena *arena, const char *isrc, StreamTrack *track) {
  return one_track(lib, arena, "SELECT " STREAM_SONG " FROM tracks t WHERE t.isrc = ?1 AND t.source = 1 LIMIT 1", v_text(isrc), track);
}

static bool read_item(AzaDb *db, void *context) {
  One *one = context;
  one->found = stream_db_item(db, one->arena, one->id, one->item) || from_a_song(db, one->arena, one->id, one->item);
  return aza_db_good(db);
}

bool stream_library_item(StreamLibrary *lib, AzaArena *arena, StreamId id, StreamItem *item) {
  One one = {.arena = arena, .id = id, .item = item};
  return stream_library_read(lib, read_item, &one) && one.found;
}

typedef struct {
  StreamLibrary *lib;
  const StreamId *ids;
  size_t count;
  StreamTrackList *out;
} Several;

static bool read_several(AzaDb *db, void *context) {
  Several *its = context;
  for (size_t i = 0; i < its->count; i++) {
    AzaQuery *query = SQL_ASK(db, "SELECT " STREAM_SONG " FROM tracks t WHERE t.id = ?1", v_id(its->ids[i]));
    if (!aza_next(query)) continue;
    AZA_PUSH(its->out, stream_row_held(its->lib->tracks, query));
    aza_done(query);
  }
  return aza_db_good(db);
}

void stream_library_tracks(StreamLibrary *lib, const StreamId *ids, size_t count, StreamTrackList *out) {
  Several its = {.lib = lib, .ids = ids, .count = count, .out = out};
  if (!stream_library_read(lib, read_several, &its)) stream_drop_tracks(out);
}

typedef struct {
  AzaArena *arena;
  StreamId id;
  StreamWhere where;
} Where;

static bool read_where(AzaDb *db, void *context) {
  Where *its = context;
  AzaQuery *query = SQL_ASK(db, "SELECT path, hash, rel, size, kept, gain, peak FROM tracks WHERE id = ?1", v_id(its->id));
  if (!aza_next(query)) return aza_db_good(db);
  int64_t size = aza_col_int(query, 3);
  its->where = (StreamWhere){
      .path = aza_put_text(its->arena, aza_col_str(query, 0)),
      .hash = aza_put_text(its->arena, aza_col_str(query, 1)),
      .rel = aza_put_text(its->arena, aza_col_str(query, 2)),
      .size = size > 0 ? (uint64_t)size : 0,
      .kept = aza_put_text(its->arena, aza_col_str(query, 4)),
      .gain = aza_col_null(query, 5) ? NAN : (float)aza_col_double(query, 5),
      .peak = aza_col_null(query, 6) ? NAN : (float)aza_col_double(query, 6),
  };
  aza_done(query);
  return aza_db_good(db);
}

StreamWhere stream_library_where(StreamLibrary *lib, AzaArena *arena, StreamId id) {
  Where its = {.arena = arena, .id = id, .where = {.gain = NAN, .peak = NAN}};
  stream_library_read(lib, read_where, &its);
  return its.where;
}

const char *stream_library_hash(StreamLibrary *lib, AzaArena *arena, StreamId id) {
  return text_of(arena, FIRST(lib, arena, "SELECT hash FROM tracks WHERE id = ?1", v_id(id)));
}

const char *stream_library_isrc(StreamLibrary *lib, AzaArena *arena, StreamId id) {
  return text_of(arena, FIRST(lib, arena, "SELECT isrc FROM tracks WHERE id = ?1", v_id(id)));
}

StreamId stream_library_file_like(StreamLibrary *lib, AzaStr artist, AzaStr album, AzaStr title) {
  AzaArena arena = {0};
  AzaValue found = FIRST(lib, &arena,
                         "SELECT id FROM tracks WHERE source = 0 AND k_title = ?1 AND (k_artist = ?2 OR ?2 = '') AND (k_album = ?3 OR ?3 = '') LIMIT 1",
                         v_text(stream_sorting(&arena, title)), v_text(stream_sorting(&arena, artist)), v_text(stream_sorting(&arena, album)));
  StreamId id = found.kind == AZA_VALUE_TEXT ? stream_id_str(found.bytes) : 0;
  aza_arena_free(&arena);
  return id;
}

// serde's: only when there are several.
static AzaStr credits_json(AzaArena *arena, const StreamCredit *credits, uint32_t count) {
  if (count < 2) return AZA_NONE;
  AzaBuf buf = {0};
  AzaJsonOut out = {.buf = &buf};
  aza_json_open_list(&out);
  for (uint32_t i = 0; i < count; i++) {
    aza_json_open(&out);
    aza_json_key(&out, "id");
    aza_json_put_str(&out, stream_str(credits[i].id));
    aza_json_key(&out, "name");
    aza_json_put_text(&out, credits[i].name);
    aza_json_close(&out);
  }
  aza_json_close_list(&out);
  AzaStr json = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return json;
}

void stream_db_streamed(AzaDb *db, const StreamStreamed *t) {
  AzaArena arena = {0};
  StreamSource source = stream_source_of(t->id);
  const char *quality = source == STREAM_SOUNDCLOUD ? "AAC 160" : "OGG 320";
  SQL_RUN(db,
          "INSERT INTO tracks (id, source, title, artist, artist_id, artists, album, album_id, track_no, disc_no, ms, quality, good, art, isrc, added, k_title, k_artist, k_album)\n"
          "         VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19)\n"
          "         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = coalesce(excluded.artist_id, artist_id),\n"
          "            artists = coalesce(excluded.artists, artists), ms = excluded.ms, art = CASE WHEN ?20 THEN coalesce(art, excluded.art) ELSE coalesce(excluded.art, art) END, isrc = coalesce(excluded.isrc, isrc),\n"
          "            album = coalesce(nullif(excluded.album, ''), album), k_album = coalesce(nullif(excluded.k_album, ''), k_album),\n"
          "            album_id = coalesce(excluded.album_id, album_id), track_no = coalesce(nullif(excluded.track_no, 0), track_no),\n"
          "            disc_no = coalesce(nullif(excluded.disc_no, 0), disc_no), k_title = excluded.k_title, k_artist = excluded.k_artist\n"
          "         WHERE (title, artist, ms) IS NOT (excluded.title, excluded.artist, excluded.ms) OR (excluded.artist_id IS NOT NULL AND artist_id IS NOT excluded.artist_id)\n"
          "            OR (excluded.art IS NOT NULL AND art IS NOT excluded.art AND NOT (?20 AND art IS NOT NULL)) OR (excluded.isrc IS NOT NULL AND isrc IS NOT excluded.isrc)\n"
          "            OR (excluded.artists IS NOT NULL AND artists IS NOT excluded.artists) OR (excluded.album <> '' AND album <> excluded.album)\n"
          "            OR (excluded.album_id IS NOT NULL AND album_id IS NOT excluded.album_id) OR (excluded.track_no > 0 AND track_no <> excluded.track_no)",
          v_id(t->id), v_int(source), v_text(t->title), v_text(t->artist), v_id(t->artist_id), v_str(credits_json(&arena, t->artists, t->artist_count)), v_text(t->album),
          v_id(t->album_id), v_int(t->track_number), v_int(t->disc_number), v_int(t->duration_ms), v_text(quality), v_int(stream_quality(aza_str(quality))), v_text(t->art),
          v_text(t->isrc), v_int(stream_now()), v_text(stream_sorting(&arena, aza_str(t->title))), v_text(stream_sorting(&arena, aza_str(t->artist))),
          v_text(stream_sorting(&arena, aza_str(t->album))), v_int(stream_is_only_a_face(t->art)));   // a cover that was found stays over that
  aza_arena_free(&arena);
}

typedef struct {
  const void *items;
  size_t count;
  StreamSaving saving;
} Rows;

static bool write_streamed(AzaDb *db, void *context) {
  Rows *rows = context;
  const StreamStreamed *all = rows->items;
  for (size_t i = 0; i < rows->count; i++) stream_db_streamed(db, &all[i]);
  return aza_db_good(db);
}

void stream_library_streamed(StreamLibrary *lib, const StreamStreamed *rows, size_t count) {
  if (count) stream_library_write(lib, write_streamed, &(Rows){.items = rows, .count = count});
}

StreamStreamed stream_as_streamed(const StreamTrack *track) {
  return (StreamStreamed){
      .id = track->id,
      .title = track->title,
      .artist = track->artist,
      .artist_id = track->artist_id,
      .artists = track->artists,
      .artist_count = track->artist_count,
      .album = track->album,
      .album_id = track->album_id,
      .art = track->art && strncmp(track->art, "http", 4) == 0 ? track->art : NULL,
      .duration_ms = track->duration_ms,
      .track_number = track->track_number,
      .disc_number = track->disc_number,
  };
}

// ---- your files -----------------------------------------------------------------------------------

// Albums and artists that songs left, to look at once the songs are where they're going.
typedef struct {
  StreamIds albums;
  StreamIds artists;
  StreamMoves moved;  // where a song of each went
} Left;

static bool has_id(const StreamIds *ids, StreamId id) {
  for (size_t i = 0; i < ids->count; i++) {
    if (ids->items[i] == id) return true;
  }
  return false;
}

static void note_id(StreamIds *ids, StreamId id) {
  if (id && !has_id(ids, id)) AZA_PUSH(ids, id);
}

static void note_move(Left *left, StreamId from, StreamId to) {
  if (!from || from == to) return;
  for (size_t i = 0; i < left->moved.count; i++) {
    if (left->moved.items[i].from != from) continue;
    left->moved.items[i].to = to;
    return;
  }
  AZA_PUSH(&left->moved, ((StreamMove){.from = from, .to = to}));
}

// What the song of this row belongs to as it still is.
static void note_left(AzaDb *db, Left *left, const char *sql, AzaValue value, StreamId *album, StreamId *artist) {
  AzaQuery *query = SQL_ASK(db, sql, value);
  if (!aza_next(query)) return;
  *album = stream_id_str(aza_col_str(query, 0));
  *artist = stream_id_str(aza_col_str(query, 1));
  aza_done(query);
  note_id(&left->albums, *album);
  note_id(&left->artists, *artist);
}

// Removes those with nothing left. What was played of a regrouped one follows it, and the moves are answered for
// the pins, which every device shares.
static void tidy(AzaDb *db, Left *left, StreamMoves *moves) {
  StreamIds gone = {0};
  for (size_t i = 0; i < left->albums.count; i++) {
    StreamId id = left->albums.items[i];
    AzaQuery *query = SQL_ASK(db, "SELECT artist_id FROM albums a WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM tracks WHERE album_id = a.id)", v_id(id));
    if (!aza_next(query)) continue;
    StreamId by = stream_id_str(aza_col_str(query, 0));
    aza_done(query);
    note_id(&left->artists, by);
    SQL_RUN(db, "DELETE FROM albums WHERE id = ?1", v_id(id));
    AZA_PUSH(&gone, id);
  }
  for (size_t i = 0; i < left->artists.count; i++) {
    StreamId id = left->artists.items[i];
    int64_t removed = SQL_RUN(db,
                              "DELETE FROM artists WHERE id = ?1 AND NOT EXISTS (SELECT 1 FROM tracks WHERE artist_id = ?1)\n"
                              "                AND NOT EXISTS (SELECT 1 FROM albums WHERE artist_id = ?1)",
                              v_id(id));
    if (removed > 0) AZA_PUSH(&gone, id);
  }
  AzaArena arena = {0};
  for (size_t i = 0; i < left->moved.count; i++) {
    StreamMove move = left->moved.items[i];
    if (!has_id(&gone, move.from)) continue;
    AZA_PUSH(moves, move);
    StreamItem item;
    if (!stream_db_item(db, &arena, move.to, &item)) continue;
    AzaBuf json = {0};
    stream_write_item(&(AzaJsonOut){.buf = &json}, &item);
    SQL_RUN(db, "UPDATE OR REPLACE recents SET id = ?2, item = ?3 WHERE id = ?1", v_id(move.from), v_id(move.to), v_str(aza_all(&json)));
    aza_free(&json);
  }
  aza_arena_free(&arena);
  free(gone.items);
  free(left->albums.items);
  free(left->artists.items);
  free(left->moved.items);
}

static void put_file_artist(AzaDb *db, AzaArena *arena, StreamId id, const char *name, const char *art) {
  SQL_RUN(db,
          "INSERT INTO artists (id, source, name, art, saved, k_name) VALUES (?1, 0, ?2, ?3, 1, ?4)\n"
          "             ON CONFLICT (id) DO UPDATE SET art = excluded.art WHERE art IS NULL AND excluded.art IS NOT NULL",
          v_id(id), v_text(name), v_text(art), v_text(stream_sorting(arena, aza_str(name))));
}

// Writes one of your files, and the album and artists it belongs to. Grouped by the main artist, so features and
// collaborations don't split albums.
static void put_file(AzaDb *db, StreamId id, const StreamFileSong *f, Left *left) {
  AzaArena arena = {0};
  const char *owner = f->album_artist[0] ? stream_primary_artist(&arena, aza_str(f->album_artist)) : NULL;
  const char *primary = stream_credited_artist(&arena, aza_str(f->artist), aza_str(owner));
  const char *album_artist = owner ? owner : primary;
  StreamId album_id = stream_local_album(aza_str(album_artist), aza_str(f->album));
  StreamId artist_id = stream_local_artist(aza_str(primary));
  StreamId by_id = stream_local_artist(aza_str(album_artist));
  StreamId was_album = 0;
  StreamId was_artist = 0;
  note_left(db, left, "SELECT album_id, artist_id FROM tracks WHERE id = ?1", v_id(id), &was_album, &was_artist);
  note_move(left, was_album, album_id);
  note_move(left, was_artist, artist_id);
  const char *k_album = stream_sorting(&arena, aza_str(f->album));
  SQL_RUN(db,
          "INSERT INTO tracks (id, source, title, artist, artist_id, album, album_id, track_no, disc_no, year, ms, quality, good, art, gain, peak, added,\n"
          "            hash, path, rel, size, mtime, k_title, k_artist, k_album)\n"
          "         VALUES (?1, 0, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24)\n"
          "         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = excluded.artist_id, album = excluded.album,\n"
          "            album_id = excluded.album_id, track_no = excluded.track_no, disc_no = excluded.disc_no, year = excluded.year, ms = excluded.ms,\n"
          "            quality = excluded.quality, good = excluded.good, art = coalesce(excluded.art, art), gain = excluded.gain, peak = excluded.peak,\n"
          "            hash = coalesce(excluded.hash, hash), rel = excluded.rel, size = excluded.size, mtime = excluded.mtime,\n"
          "            k_title = excluded.k_title, k_artist = excluded.k_artist, k_album = excluded.k_album",
          v_id(id), v_text(f->title), v_text(f->artist), v_id(artist_id), v_text(f->album), v_id(album_id), v_int(f->track_number), v_int(f->disc_number), v_some(f->year),
          v_int(f->duration_ms), v_text(f->quality), v_int(stream_quality(aza_str(f->quality))), v_text(f->art), v_real(f->gain), v_real(f->peak), v_int(stream_now()),
          v_text(f->hash), v_text(f->path), v_text(f->rel), v_int(f->size), v_int(f->mtime), v_text(stream_sorting(&arena, aza_str(f->title))),
          v_text(stream_sorting(&arena, aza_str(f->artist))), v_text(k_album));
  SQL_RUN(db,
          "INSERT INTO albums (id, source, title, artist, artist_id, year, art, added, saved, k_title) VALUES (?1, 0, ?2, ?3, ?4, ?5, ?6, ?7, 1, ?8)\n"
          "         ON CONFLICT (id) DO UPDATE SET year = coalesce(excluded.year, year), art = coalesce(art, excluded.art)\n"
          "         WHERE (year IS NOT excluded.year AND excluded.year IS NOT NULL) OR (art IS NULL AND excluded.art IS NOT NULL)",
          v_id(album_id), v_text(f->album), v_text(album_artist), v_id(by_id), v_some(f->year), v_text(f->art), v_int(stream_now()), v_text(k_album));
  put_file_artist(db, &arena, artist_id, primary, f->art);
  put_file_artist(db, &arena, by_id, album_artist, f->art);
  aza_arena_free(&arena);
}

typedef struct {
  AzaArena *arena;
  const StreamFileSongs *files;
  const StreamTexts *paths;
  StreamTexts *texts;
  StreamMoves *moves;
  bool more;
} Files;

// The id this file has, or a new one. One that changed gets a new hash.
static StreamId id_of_file(AzaDb *db, const StreamFileSong *f) {
  AzaQuery *query = SQL_ASK(db, "SELECT n, id, mtime, size FROM tracks WHERE path = ?1", v_text(f->path));
  if (!aza_next(query)) return stream_id_format("local:track:%lld", (long long)aza_one_int(db, 0, "SELECT max(n) FROM tracks", "") + 1);
  StreamId id = stream_id_str(aza_col_str(query, 1));
  bool same = !aza_col_null(query, 2) && !aza_col_null(query, 3) && aza_col_int(query, 2) == f->mtime && aza_col_int(query, 3) == f->size;
  aza_done(query);
  if (!same) SQL_RUN(db, "UPDATE tracks SET hash = NULL WHERE id = ?1", v_id(id));
  return id;
}

static bool write_found(AzaDb *db, void *context) {
  Files *its = context;
  Left left = {0};
  for (size_t i = 0; i < its->files->count; i++) put_file(db, id_of_file(db, &its->files->items[i]), &its->files->items[i], &left);
  tidy(db, &left, its->moves);
  return aza_db_good(db);
}

void stream_library_found(StreamLibrary *lib, const StreamFileSongs *files, StreamMoves *moves) {
  if (files->count && !stream_library_write(lib, write_found, &(Files){.files = files, .moves = moves})) moves->count = 0;
}

static bool write_lost(AzaDb *db, void *context) {
  Files *its = context;
  Left left = {0};
  StreamMoves ignored = {0};
  for (size_t i = 0; i < its->paths->count; i++) {
    AzaValue path = v_str(its->paths->items[i]);
    StreamId album = 0;
    StreamId artist = 0;
    note_left(db, &left, "SELECT album_id, artist_id FROM tracks WHERE path = ?1", path, &album, &artist);
    AzaQuery *query = SQL_ASK(db, "SELECT hash FROM tracks WHERE path = ?1", path);
    if (aza_next(query)) {
      if (!aza_col_null(query, 0)) AZA_PUSH(its->texts, aza_put_str(its->arena, aza_col_str(query, 0)));
      aza_done(query);
    }
    SQL_RUN(db, "DELETE FROM tracks WHERE path = ?1", path);
  }
  tidy(db, &left, &ignored);
  free(ignored.items);
  return aza_db_good(db);
}

void stream_library_lost(StreamLibrary *lib, AzaArena *arena, const StreamTexts *paths, StreamTexts *hashes) {
  if (!stream_library_write(lib, write_lost, &(Files){.arena = arena, .paths = paths, .texts = hashes})) hashes->count = 0;
}

typedef struct {
  StreamId id;
  const char *text;
} Hashed;

static bool write_hashed(AzaDb *db, void *context) {
  Hashed *its = context;
  SQL_RUN(db, "UPDATE tracks SET hash = ?2 WHERE id = ?1 AND hash IS NOT ?2", v_id(its->id), v_text(its->text));
  SQL_RUN(db, "DELETE FROM tracks WHERE hash = ?1 AND path IS NULL AND id <> ?2", v_text(its->text), v_id(its->id));
  return aza_db_good(db);
}

// The same song from another device goes: this device's own copy stands for it.
void stream_library_hashed(StreamLibrary *lib, StreamId id, const char *hash) {
  stream_library_write(lib, write_hashed, &(Hashed){.id = id, .text = hash});
}

static const char *put_or(AzaArena *arena, AzaQuery *row, int column) {
  const char *text = aza_put_text(arena, aza_col_str(row, column));
  return text ? text : "";
}

static float col_float(AzaQuery *row, int column) {
  return aza_col_null(row, column) ? NAN : (float)aza_col_double(row, column);
}

// A row of `songs`, as another device wrote it.
static bool shared_song(AzaDb *db, AzaArena *arena, AzaStr hash, StreamFileSong *f) {
  AzaQuery *row = SQL_ASK(db, "SELECT path, title, artist, albumArtist, album, track, disc, year, durationMs, quality, gain, peak, art, size, id FROM songs WHERE id = ?1", v_str(hash));
  if (!aza_next(row)) return false;
  *f = (StreamFileSong){
      .rel = put_or(arena, row, 0),
      .title = put_or(arena, row, 1),
      .artist = put_or(arena, row, 2),
      .album_artist = put_or(arena, row, 3),
      .album = put_or(arena, row, 4),
      .track_number = col_u32(row, 5),
      .disc_number = col_u32(row, 6),
      .year = col_u32(row, 7),
      .duration_ms = col_u32(row, 8),
      .quality = put_or(arena, row, 9),
      .gain = col_float(row, 10),
      .peak = col_float(row, 11),
      .art = aza_put_text(arena, aza_col_str(row, 12)),
      .size = aza_col_int(row, 13),
      .hash = aza_put_text(arena, aza_col_str(row, 14)),
  };
  aza_done(row);
  return true;
}

static void take_one(AzaDb *db, Files *its, AzaStr hash, Left *left) {
  SQL_RUN(db, "DELETE FROM arrived WHERE hash = ?1", v_str(hash));
  if (aza_one_int(db, 0, "SELECT 1 FROM tracks WHERE hash = ?1 AND path IS NOT NULL", "s", hash)) return;
  AzaArena arena = {0};
  StreamFileSong song;
  if (shared_song(db, &arena, hash, &song)) {
    put_file(db, stream_remote_id(hash), &song, left);
  } else {
    StreamId album = 0;
    StreamId artist = 0;
    note_left(db, left, "SELECT album_id, artist_id FROM tracks WHERE hash = ?1", v_str(hash), &album, &artist);
    AzaStr kept = aza_one_str(db, its->arena, "SELECT kept FROM tracks WHERE hash = ?1", "s", hash);
    if (kept.at) AZA_PUSH(its->texts, kept);
    SQL_RUN(db, "DELETE FROM tracks WHERE hash = ?1", v_str(hash));
  }
  aza_arena_free(&arena);
}

static bool write_arrived(AzaDb *db, void *context) {
  Files *its = context;
  Left left = {0};
  StreamTexts some = {0};
  AzaQuery *query = aza_query(db, "SELECT hash FROM arrived LIMIT 1024", "");
  while (aza_next(query)) AZA_PUSH(&some, aza_put_str(its->arena, aza_col_str(query, 0)));
  for (size_t i = 0; i < some.count; i++) take_one(db, its, some.items[i], &left);
  its->more = some.count == 1024;
  tidy(db, &left, its->moves);
  free(some.items);
  return aza_db_good(db);
}

bool stream_library_take_arrived(StreamLibrary *lib, AzaArena *arena, StreamTexts *gone, StreamMoves *moves) {
  Files its = {.arena = arena, .texts = gone, .moves = moves};
  if (stream_library_write(lib, write_arrived, &its)) return its.more;
  gone->count = 0;
  moves->count = 0;
  return false;
}

void stream_library_keep(StreamLibrary *lib, StreamId id, const char *name) {
  LIBRARY_RUN(lib, "UPDATE tracks SET kept = ?2 WHERE id = ?1", v_id(id), v_text(name));
}

// ---- albums, artists, playlists, podcasts of the services -----------------------------------------

static AzaValue v_saving(StreamSaving saving) {
  return saving == STREAM_AS_IT_WAS ? v_null() : v_int(saving == STREAM_SAVED);
}

static void put_album(AzaDb *db, const StreamAlbumRow *a, StreamSaving saving) {
  AzaArena arena = {0};
  SQL_RUN(db,
          "INSERT INTO albums (id, source, title, artist, artist_id, year, art, added, saved, k_title) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, coalesce(?9, 0), ?10)\n"
          "         ON CONFLICT (id) DO UPDATE SET title = excluded.title, artist = excluded.artist, artist_id = coalesce(excluded.artist_id, artist_id),\n"
          "            year = coalesce(excluded.year, year), art = coalesce(excluded.art, art), saved = coalesce(?9, saved), k_title = excluded.k_title,\n"
          "            added = CASE WHEN ?9 = 1 AND saved = 0 THEN excluded.added ELSE added END\n"
          "         WHERE (title, artist) IS NOT (excluded.title, excluded.artist) OR (?5 IS NOT NULL AND artist_id IS NOT ?5) OR (?6 IS NOT NULL AND year IS NOT ?6)\n"
          "            OR (?7 IS NOT NULL AND art IS NOT ?7) OR (?9 IS NOT NULL AND saved <> ?9)",
          v_id(a->item.id), v_int(a->item.source), v_text(a->item.title), v_text(a->item.subtitle), v_id(a->artist), v_some(a->year), v_text(a->item.art), v_int(stream_now()),
          v_saving(saving), v_text(stream_sorting(&arena, aza_str(a->item.title))));
  aza_arena_free(&arena);
}

static void put_artist(AzaDb *db, const StreamItem *i, StreamSaving saving) {
  AzaArena arena = {0};
  SQL_RUN(db,
          "INSERT INTO artists (id, source, name, art, saved, k_name) VALUES (?1, ?2, ?3, ?4, coalesce(?5, 0), ?6)\n"
          "         ON CONFLICT (id) DO UPDATE SET name = excluded.name, k_name = excluded.k_name, art = coalesce(excluded.art, art), saved = coalesce(?5, saved)\n"
          "         WHERE name <> excluded.name OR (?4 IS NOT NULL AND art IS NOT ?4) OR (?5 IS NOT NULL AND saved <> ?5)",
          v_id(i->id), v_int(i->source), v_text(i->title), v_text(i->art), v_saving(saving), v_text(stream_sorting(&arena, aza_str(i->title))));
  aza_arena_free(&arena);
}

static void put_show(AzaDb *db, const StreamShowRow *s, StreamSaving saving) {
  SQL_RUN(db,
          "INSERT INTO shows (id, title, publisher, art, description, saved) VALUES (?1, ?2, ?3, ?4, ?5, coalesce(?6, 0))\n"
          "         ON CONFLICT (id) DO UPDATE SET title = excluded.title, publisher = excluded.publisher, art = coalesce(excluded.art, art),\n"
          "            description = coalesce(excluded.description, description), saved = coalesce(?6, saved)\n"
          "         WHERE (title, publisher) IS NOT (excluded.title, excluded.publisher) OR (?4 IS NOT NULL AND art IS NOT ?4)\n"
          "            OR (?5 IS NOT NULL AND description IS NOT ?5) OR (?6 IS NOT NULL AND saved <> ?6)",
          v_id(s->item.id), v_text(s->item.title), v_text(s->item.subtitle), v_text(s->item.art), v_text(s->description), v_saving(saving));
}

static void put_list(AzaDb *db, const StreamListRow *l, bool saved, size_t position) {
  SQL_RUN(db,
          "INSERT INTO lists (id, name, owner, art, description, snapshot, made_for_you, position, saved) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)\n"
          "         ON CONFLICT (id) DO UPDATE SET name = excluded.name, owner = excluded.owner, art = excluded.art, description = excluded.description,\n"
          "            snapshot = excluded.snapshot, made_for_you = excluded.made_for_you, position = excluded.position, saved = excluded.saved\n"
          "         WHERE (name, owner, art, description, snapshot, made_for_you, position, saved) IS NOT (excluded.name, excluded.owner, excluded.art,\n"
          "            excluded.description, excluded.snapshot, excluded.made_for_you, excluded.position, excluded.saved)",
          v_id(l->item.id), v_text(l->item.title), v_text(l->item.subtitle), v_text(l->item.art), v_text(l->description), v_text(l->snapshot), v_int(l->made_for_you),
          v_int((int64_t)position), v_int(saved));
}

// The saved ids of a statement that aren't among these.
static StreamIds others(AzaDb *db, const char *sql, AzaValue value, const StreamIds *kept) {
  StreamIds others = {0};
  AzaQuery *query = value.kind ? SQL_ASK(db, sql, value) : aza_query(db, sql, "");
  while (aza_next(query)) {
    StreamId id = stream_id_str(aza_col_str(query, 0));
    if (!has_id(kept, id)) AZA_PUSH(&others, id);
  }
  return others;
}

// Spotify's rows that aren't among `kept` aren't saved. It takes over `kept`.
static void unsave(AzaDb *db, const char *table, StreamIds *kept) {
  char sql[128];
  snprintf(sql, sizeof sql, "SELECT id FROM %s WHERE saved = 1 AND id LIKE 'spotify:%%'", table);
  StreamIds gone = others(db, sql, v_null(), kept);
  snprintf(sql, sizeof sql, "UPDATE %s SET saved = 0 WHERE id = ?1", table);
  for (size_t i = 0; i < gone.count; i++) SQL_RUN(db, sql, v_id(gone.items[i]));
  free(gone.items);
  free(kept->items);
}

static bool write_albums(AzaDb *db, void *context) {
  Rows *rows = context;
  const StreamAlbumRow *all = rows->items;
  for (size_t i = 0; i < rows->count; i++) put_album(db, &all[i], rows->saving);
  return aza_db_good(db);
}

static bool write_saved_albums(AzaDb *db, void *context) {
  const StreamAlbumRows *albums = context;
  StreamIds kept = {0};
  int64_t now = stream_now();
  for (size_t i = 0; i < albums->count; i++) {
    StreamId id = albums->items[i].item.id;
    put_album(db, &albums->items[i], STREAM_SAVED);
    SQL_RUN(db, "UPDATE albums SET added = ?2 WHERE id = ?1 AND added > ?2", v_id(id), v_int(now - (int64_t)i));
    AZA_PUSH(&kept, id);
  }
  unsave(db, "albums", &kept);
  return aza_db_good(db);
}

static bool write_artists(AzaDb *db, void *context) {
  Rows *rows = context;
  const StreamItem *all = rows->items;
  for (size_t i = 0; i < rows->count; i++) put_artist(db, &all[i], rows->saving);
  return aza_db_good(db);
}

static bool write_saved_artists(AzaDb *db, void *context) {
  const StreamItemList *artists = context;
  StreamIds kept = {0};
  for (size_t i = 0; i < artists->count; i++) {
    put_artist(db, &artists->items[i], STREAM_SAVED);
    AZA_PUSH(&kept, artists->items[i].id);
  }
  unsave(db, "artists", &kept);
  return aza_db_good(db);
}

static bool write_shows(AzaDb *db, void *context) {
  Rows *rows = context;
  const StreamShowRow *all = rows->items;
  for (size_t i = 0; i < rows->count; i++) put_show(db, &all[i], rows->saving);
  return aza_db_good(db);
}

static bool write_saved_shows(AzaDb *db, void *context) {
  const StreamShowRows *shows = context;
  StreamIds kept = {0};
  for (size_t i = 0; i < shows->count; i++) {
    StreamId id = shows->items[i].item.id;
    put_show(db, &shows->items[i], STREAM_SAVED);
    SQL_RUN(db, "UPDATE shows SET position = ?2 WHERE id = ?1 AND position <> ?2", v_id(id), v_int((int64_t)i));
    AZA_PUSH(&kept, id);
  }
  unsave(db, "shows", &kept);
  return aza_db_good(db);
}

void stream_library_put_album(StreamLibrary *lib, const StreamAlbumRow *album, StreamSaving saving) {
  stream_library_write(lib, write_albums, &(Rows){.items = album, .count = 1, .saving = saving});
}

void stream_library_put_artist(StreamLibrary *lib, const StreamItem *artist, StreamSaving saving) {
  stream_library_write(lib, write_artists, &(Rows){.items = artist, .count = 1, .saving = saving});
}

void stream_library_put_show(StreamLibrary *lib, const StreamShowRow *show, StreamSaving saving) {
  stream_library_write(lib, write_shows, &(Rows){.items = show, .count = 1, .saving = saving});
}

void stream_library_save_albums(StreamLibrary *lib, const StreamAlbumRows *albums) {
  stream_library_write(lib, write_saved_albums, (void *)albums);
}

void stream_library_save_artists(StreamLibrary *lib, const StreamItemList *artists) {
  stream_library_write(lib, write_saved_artists, (void *)artists);
}

void stream_library_save_shows(StreamLibrary *lib, const StreamShowRows *shows) {
  stream_library_write(lib, write_saved_shows, (void *)shows);
}

typedef struct {
  const char *prefix;
  const StreamListRows *lists;
  const StreamListRow *list;
  const StreamId *songs;
  size_t count;
} Lists;

static bool write_lists(AzaDb *db, void *context) {
  Lists *its = context;
  StreamIds kept = {0};
  for (size_t i = 0; i < its->lists->count; i++) {
    put_list(db, &its->lists->items[i], true, i);
    AZA_PUSH(&kept, its->lists->items[i].item.id);
  }
  StreamIds gone = others(db, "SELECT id FROM lists WHERE substr(id, 1, length(?1)) = ?1 AND saved = 1", v_text(its->prefix), &kept);
  for (size_t i = 0; i < gone.count; i++) {
    SQL_RUN(db, "DELETE FROM lists WHERE id = ?1", v_id(gone.items[i]));
    SQL_RUN(db, "DELETE FROM list_songs WHERE list = ?1", v_id(gone.items[i]));
  }
  free(kept.items);
  free(gone.items);
  return aza_db_good(db);
}

void stream_library_save_lists(StreamLibrary *lib, const char *prefix, const StreamListRows *lists) {
  stream_library_write(lib, write_lists, &(Lists){.prefix = prefix, .lists = lists});
}

static bool same_songs(AzaDb *db, const Lists *its) {
  size_t i = 0;
  bool same = true;
  AzaQuery *query = SQL_ASK(db, "SELECT track FROM list_songs WHERE list = ?1 ORDER BY position", v_id(its->list->item.id));
  while (aza_next(query)) {
    same = same && i < its->count && aza_same(aza_col_str(query, 0), stream_str(its->songs[i]));
    i++;
  }
  return same && i == its->count;
}

static bool write_list_songs(AzaDb *db, void *context) {
  Lists *its = context;
  AzaValue id = v_id(its->list->item.id);
  if (!aza_one_int(db, 0, "SELECT 1 FROM lists WHERE id = ?1", "s", id.bytes)) put_list(db, its->list, false, 0);
  if (!same_songs(db, its)) {
    SQL_RUN(db, "DELETE FROM list_songs WHERE list = ?1", id);
    for (size_t i = 0; i < its->count; i++) SQL_RUN(db, "INSERT INTO list_songs VALUES (?1, ?2, ?3)", id, v_int((int64_t)i), v_id(its->songs[i]));
  }
  SQL_RUN(db, "UPDATE lists SET songs_snapshot = ?2, snapshot = coalesce(?2, snapshot) WHERE id = ?1", id, v_text(its->list->snapshot));
  return aza_db_good(db);
}

void stream_library_set_list_songs(StreamLibrary *lib, const StreamListRow *list, const StreamId *songs, size_t count) {
  stream_library_write(lib, write_list_songs, &(Lists){.list = list, .songs = songs, .count = count});
}

static int64_t first_int(StreamLibrary *lib, const char *sql, AzaValue value) {
  AzaArena arena = {0};
  AzaValue found = first_value(lib, &arena, sql, &value, 1);
  aza_arena_free(&arena);
  return found.kind == AZA_VALUE_INT ? found.integer : 0;
}

bool stream_library_list_is_fresh(StreamLibrary *lib, StreamId id) {
  return first_int(lib, "SELECT snapshot = songs_snapshot FROM lists WHERE id = ?1", v_id(id)) == 1;
}

void stream_library_set_saved(StreamLibrary *lib, StreamId id, bool saved) {
  const char *sql = NULL;
  switch (stream_kind_of(id)) {
    case STREAM_ALBUM: sql = "UPDATE albums SET saved = ?2 WHERE id = ?1"; break;
    case STREAM_ARTIST: sql = "UPDATE artists SET saved = ?2 WHERE id = ?1"; break;
    case STREAM_SHOW: sql = "UPDATE shows SET saved = ?2 WHERE id = ?1"; break;
    default: return;
  }
  LIBRARY_RUN(lib, sql, v_id(id), v_int(saved));
}

void stream_library_whole(StreamLibrary *lib, StreamId id, const char *label) {
  LIBRARY_RUN(lib, "UPDATE albums SET whole = ?2 WHERE id = ?1", v_id(id), v_text(label));
}

// Whether all of a page's songs are here, so that playing it needn't ask first.
bool stream_library_is_whole(StreamLibrary *lib, StreamId id) {
  StreamSource source = stream_source_of(id);
  if (source == STREAM_LOCAL) return true;
  StreamKind kind = stream_kind_of(id);
  if (kind == STREAM_ALBUM) return first_int(lib, "SELECT whole IS NOT NULL FROM albums WHERE id = ?1", v_id(id)) == 1;
  return source == STREAM_SPOTIFY && kind == STREAM_PLAYLIST && stream_library_list_is_fresh(lib, id);
}

const char *stream_library_page(StreamLibrary *lib, AzaArena *arena, StreamId id) {
  return text_of(arena, FIRST(lib, arena, "SELECT json FROM pages WHERE id = ?1", v_id(id)));
}

void stream_library_set_page(StreamLibrary *lib, StreamId id, AzaStr json) {
  LIBRARY_RUN(lib, "INSERT INTO pages VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET json = excluded.json, at = excluded.at WHERE json <> excluded.json", v_id(id), v_str(json), v_int(stream_now()));
}

// The artists you follow that were last asked for news before `before`, oldest first.
static bool read_old_artists(AzaDb *db, void *context) {
  struct {
    StreamIds *ids;
    int64_t before;
  } *its = context;
  AzaQuery *query = aza_query(db, "SELECT a.id FROM artists a LEFT JOIN misses m ON m.id = 'news:' || a.id WHERE a.saved = 1 AND a.source = 1 AND coalesce(m.at, 0) < ?1 ORDER BY m.at, a.k_name", "i", its->before);
  while (aza_next(query)) AZA_PUSH(its->ids, stream_id_str(aza_col_str(query, 0)));
  return aza_db_good(db);
}

void stream_library_old_artists(StreamLibrary *lib, int64_t before, StreamIds *ids) {
  struct {
    StreamIds *ids;
    int64_t before;
  } its = {.ids = ids, .before = before};
  stream_library_read(lib, read_old_artists, &its);
}

// ---- what you did here ----------------------------------------------------------------------------

typedef struct {
  const char *put;
  const char *trim;
  const StreamItem *item;
  int64_t at;
  int64_t most;
} Noted;

static bool write_noted(AzaDb *db, void *context) {
  Noted *its = context;
  AzaBuf json = {0};
  stream_write_item(&(AzaJsonOut){.buf = &json}, its->item);
  SQL_RUN(db, its->put, v_id(its->item->id), v_str(aza_all(&json)), v_int(its->at));
  SQL_RUN(db, its->trim, v_int(its->most));
  aza_free(&json);
  return aza_db_good(db);
}

#define NOTE(table)                                                                                                             \
  .put = "INSERT INTO " table " VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET item = excluded.item, at = excluded.at",      \
  .trim = "DELETE FROM " table " WHERE id NOT IN (SELECT id FROM " table " ORDER BY at DESC LIMIT ?1)"

// In milliseconds: two in one second keep their order.
void stream_library_add_recent(StreamLibrary *lib, const StreamItem *item) {
  stream_library_write(lib, write_noted, &(Noted){NOTE("recents"), .item = item, .at = aza_now_ms(), .most = 256});
}

void stream_library_add_picked(StreamLibrary *lib, const StreamItem *item) {
  stream_library_write(lib, write_noted, &(Noted){NOTE("picked"), .item = item, .at = aza_now_ms(), .most = 32});
}

bool stream_library_episode(StreamLibrary *lib, StreamId id, uint32_t *ms, bool *played) {
  // One number of both: there is no episode of 2^40 milliseconds.
  int64_t both = first_int(lib, "SELECT 1 + played * 2 + ms * 4 FROM episodes WHERE id = ?1", v_id(id));
  *ms = (uint32_t)(both >> 2);
  *played = both & 2;
  return both != 0;
}

void stream_library_set_episode(StreamLibrary *lib, StreamId id, uint32_t ms, bool played) {
  LIBRARY_RUN(lib, "INSERT INTO episodes VALUES (?1, ?2, ?3) ON CONFLICT (id) DO UPDATE SET ms = excluded.ms, played = excluded.played", v_id(id), v_int(ms), v_int(played));
}

bool stream_library_missed(StreamLibrary *lib, const char *what, int64_t after) {
  return first_int(lib, "SELECT at FROM misses WHERE id = ?1", v_text(what)) > after;
}

void stream_library_miss(StreamLibrary *lib, const char *what) {
  LIBRARY_RUN(lib, "INSERT INTO misses VALUES (?1, ?2) ON CONFLICT (id) DO UPDATE SET at = excluded.at", v_text(what), v_int(stream_now()));
}

// ---- search ---------------------------------------------------------------------------------------

static const char *const LABELS[] = {[STREAM_TRACK] = "Song · ", [STREAM_ALBUM] = "Album · ", [STREAM_ARTIST] = "", [STREAM_PLAYLIST] = "Playlist · ", [STREAM_SHOW] = "Podcast · "};

void stream_db_search(AzaDb *db, AzaArena *arena, const char *typed, StreamFilter filter, uint32_t limit, StreamItemList *out) {
  static const char *const kinds[] = {[STREAM_FIND_SONGS] = "track", [STREAM_FIND_ALBUMS] = "album", [STREAM_FIND_ARTISTS] = "artist", [STREAM_FIND_PLAYLISTS] = "playlist", [STREAM_FIND_PODCASTS] = "show"};
  AzaBuf words = {0};
  AzaScope scope = {.column = "kind", .value = aza_str(kinds[filter])};
  if (aza_add_search(&words, aza_str(typed), &scope, filter != STREAM_FIND_ALL, NULL, 0)) {
    StreamIds ids = {0};
    // The kind isn't a word: only the title, five times over, and who it's by count.
    AzaQuery *query = SQL_ASK(db, "SELECT id FROM names JOIN words ON words.rowid = names.n WHERE words MATCH ?1 ORDER BY bm25(words, 0, 10, 2) LIMIT ?2",
                              v_str(aza_all(&words)), v_int(limit));
    while (aza_next(query)) AZA_PUSH(&ids, stream_id_str(aza_col_str(query, 0)));
    for (size_t i = 0; i < ids.count; i++) {
      StreamItem item;
      if (!stream_db_item(db, arena, ids.items[i], &item)) continue;
      item.subtitle = aza_put_format(arena, "%s%s", LABELS[item.kind], item.subtitle).at;
      AZA_PUSH(out, item);
    }
    free(ids.items);
  }
  aza_free(&words);
}
