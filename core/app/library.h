// Everything known on this device: your files, what the services said, pins, plays, playlists. One SQLite file.
// What your devices share is in the sync engine's collections; the rest is this device's own. As library.rs.
//
// Functions that take an `AzaDb` are for inside a read or a write; those that take the library do one, wait for
// it, and answer nothing when it fails, which is logged.
#pragma once

#include "names.h"
#include "store/store.h"
#include "sync/sync.h"

typedef struct StreamTracks StreamTracks;

typedef struct {
  AzaSync *sync;
  AzaStore *store;
  char *files;  // covers, and files on their way to the account, by their SHA-256
  StreamTracks *tracks;
} StreamLibrary;

StreamLibrary *stream_library_open(const char *path, const char *files);  // behind the caller
void stream_library_close(StreamLibrary *lib);
void stream_add_library_steps(AzaBuf steps[3]);

bool stream_library_read(StreamLibrary *lib, AzaDbWork work, void *context);
bool stream_library_write(StreamLibrary *lib, AzaDbWork work, void *context);
bool stream_library_share(StreamLibrary *lib, AzaTxWork work, void *context);

// ---- values for a statement -------------------------------------------------------------------------

static inline AzaValue v_int(int64_t n) { return aza_value_int(n); }
static inline AzaValue v_str(AzaStr s) { return aza_value_str(s); }
static inline AzaValue v_text(const char *s) { return aza_value_str(aza_str(s)); }
static inline AzaValue v_id(StreamId id) { return id ? aza_value_str(stream_str(id)) : (AzaValue){0}; }
static inline AzaValue v_some(int64_t n) { return n ? aza_value_int(n) : (AzaValue){0}; }  // 0 is NULL
static inline AzaValue v_real(double n) { return n == n ? aza_value_real(n) : (AzaValue){0}; }  // NAN is NULL
static inline AzaValue v_null(void) { return (AzaValue){0}; }

#define STREAM_VALUES(...) (AzaValue[]){__VA_ARGS__}, sizeof((AzaValue[]){__VA_ARGS__}) / sizeof(AzaValue)
#define SQL_RUN(db, sql, ...) aza_sql_values(db, sql, STREAM_VALUES(__VA_ARGS__))
#define SQL_ASK(db, sql, ...) aza_query_values(db, sql, STREAM_VALUES(__VA_ARGS__))
// One statement by itself: a write of this device's own tables.
#define LIBRARY_RUN(lib, sql, ...) stream_library_run(lib, sql, STREAM_VALUES(__VA_ARGS__))
int64_t stream_library_run(StreamLibrary *lib, const char *sql, const AzaValue *values, size_t count);

// ---- rows -------------------------------------------------------------------------------------------

// A song's columns, always the first of a query; `t` is `tracks`.
#define STREAM_SONG                                                                                                                             \
  "t.id AS id, t.source AS source, t.title AS title, t.artist AS artist, t.artist_id AS artist_id, t.artists AS artists,\n"                       \
  "    t.album AS album, t.album_id AS album_id, t.art AS art, t.ms AS ms, t.track_no AS track_no, t.disc_no AS disc_no, t.quality AS quality,\n" \
  "    t.kept > '' AS downloaded, t.source = 0 AND t.path IS NULL AS remote"
enum { STREAM_SONG_COLUMNS = 15 };

StreamTrack stream_row_track(AzaArena *arena, AzaQuery *row);
// The song itself, shared by everyone who shows it while it stays as it is. Held for the caller.
const StreamTrack *stream_row_held(StreamTracks *tracks, AzaQuery *row);
// A cover's columns: id, kind, source, title, subtitle, art, downloaded.
StreamItem stream_row_item(AzaArena *arena, AzaQuery *row);

StreamTracks *stream_tracks_new(void);
void stream_tracks_free(StreamTracks *tracks);

// The first row's song, of a statement that begins with STREAM_SONG. False when there is none.
bool stream_db_track(AzaDb *db, AzaArena *arena, StreamTrack *track, const char *sql, const AzaValue *values, size_t count);
bool stream_db_track_by_id(AzaDb *db, AzaArena *arena, StreamId id, StreamTrack *track);
bool stream_db_item(AzaDb *db, AzaArena *arena, StreamId id, StreamItem *item);  // any one thing, as a tile shows it
void stream_db_json_items(AzaDb *db, AzaArena *arena, const char *sql, StreamItemList *items);
// The columns of a list of covers, for each table; `playlists` for yours. `a` is the table.
const char *stream_covers(const char *table);

typedef AZA_LIST(StreamId) StreamIds;
typedef AZA_LIST(const StreamTrack *) StreamTrackList;  // each held
void stream_drop_tracks(StreamTrackList *tracks);

// ---- small things by name -----------------------------------------------------------------------------

char *stream_library_get(StreamLibrary *lib, const char *key);  // from malloc, or NULL
void stream_library_set(StreamLibrary *lib, const char *key, const char *value);
void stream_library_set_soon(StreamLibrary *lib, const char *key, AzaStr value);  // with whatever is written next
void stream_db_set(AzaDb *db, const char *key, AzaStr value);

// ---- songs --------------------------------------------------------------------------------------------

bool stream_library_track(StreamLibrary *lib, AzaArena *arena, StreamId id, StreamTrack *track);
// By id, in that order; those not known are left out.
void stream_library_tracks(StreamLibrary *lib, const StreamId *ids, size_t count, StreamTrackList *out);
bool stream_library_item(StreamLibrary *lib, AzaArena *arena, StreamId id, StreamItem *item);

// Where a song's sound may be. Texts in the arena, or NULL.
typedef struct {
  const char *path;
  const char *hash;
  const char *rel;
  uint64_t size;
  const char *kept;
  float gain;  // NAN: not known
  float peak;
} StreamWhere;
StreamWhere stream_library_where(StreamLibrary *lib, AzaArena *arena, StreamId id);
const char *stream_library_hash(StreamLibrary *lib, AzaArena *arena, StreamId id);
const char *stream_library_isrc(StreamLibrary *lib, AzaArena *arena, StreamId id);
bool stream_library_with_hash(StreamLibrary *lib, AzaArena *arena, const char *hash, StreamTrack *track);  // this device's own copy first
bool stream_library_with_isrc(StreamLibrary *lib, AzaArena *arena, const char *isrc, StreamTrack *track);  // Spotify's
// A file in a Spotify playlist, by what its id says: yours, or 0.
StreamId stream_library_file_like(StreamLibrary *lib, AzaStr artist, AzaStr album, AzaStr title);

bool stream_is_only_a_face(const char *art);  // whoever put an upload there, in place of a cover (covers.c)
void stream_db_streamed(AzaDb *db, const StreamStreamed *row);
void stream_library_streamed(StreamLibrary *lib, const StreamStreamed *rows, size_t count);
StreamStreamed stream_as_streamed(const StreamTrack *track);  // as a service would describe it, from how another device had it

// ---- your files ----------------------------------------------------------------------------------------

typedef struct {
  const char *path;  // or NULL: on another device
  const char *rel;
  const char *title;
  const char *artist;
  const char *album_artist;
  const char *album;
  uint32_t track_number;
  uint32_t disc_number;
  uint32_t year;  // 0: none
  uint32_t duration_ms;
  const char *quality;
  float gain;  // NAN: none
  float peak;
  const char *art;   // or NULL
  int64_t size;
  int64_t mtime;
  const char *hash;  // or NULL
} StreamFileSong;
typedef AZA_LIST(StreamFileSong) StreamFileSongs;

// Albums and artists of your files that go by another id now.
typedef struct {
  StreamId from;
  StreamId to;
} StreamMove;
typedef AZA_LIST(StreamMove) StreamMoves;

void stream_library_found(StreamLibrary *lib, const StreamFileSongs *files, StreamMoves *moves);
void stream_library_lost(StreamLibrary *lib, AzaArena *arena, const StreamTexts *paths, StreamTexts *hashes);
void stream_library_hashed(StreamLibrary *lib, StreamId id, const char *hash);
// Takes up to 1,024 songs that changed on other devices. True when there are more. `gone`: downloads to remove.
bool stream_library_take_arrived(StreamLibrary *lib, AzaArena *arena, StreamTexts *gone, StreamMoves *moves);
void stream_library_keep(StreamLibrary *lib, StreamId id, const char *name);  // downloaded as this; NULL: isn't any more

// ---- albums, artists, playlists, podcasts of the services ------------------------------------------------

typedef enum { STREAM_AS_IT_WAS, STREAM_SAVED, STREAM_NOT_SAVED } StreamSaving;
typedef struct {
  StreamItem item;
  StreamId artist;  // or 0
  uint32_t year;    // or 0
} StreamAlbumRow;
typedef AZA_LIST(StreamAlbumRow) StreamAlbumRows;
typedef struct {
  StreamItem item;
  const char *description;  // or NULL
} StreamShowRow;
typedef AZA_LIST(StreamShowRow) StreamShowRows;
typedef struct {
  StreamItem item;
  const char *description;  // or NULL
  const char *snapshot;     // or NULL
  bool made_for_you;
} StreamListRow;
typedef AZA_LIST(StreamListRow) StreamListRows;

void stream_library_put_album(StreamLibrary *lib, const StreamAlbumRow *album, StreamSaving saving);
void stream_library_put_artist(StreamLibrary *lib, const StreamItem *artist, StreamSaving saving);
void stream_library_put_show(StreamLibrary *lib, const StreamShowRow *show, StreamSaving saving);
void stream_library_save_albums(StreamLibrary *lib, const StreamAlbumRows *albums);  // exactly these, the first saved last
void stream_library_save_artists(StreamLibrary *lib, const StreamItemList *artists);
void stream_library_save_shows(StreamLibrary *lib, const StreamShowRows *shows);
void stream_library_save_lists(StreamLibrary *lib, const char *prefix, const StreamListRows *lists);  // one service's
void stream_library_set_list_songs(StreamLibrary *lib, const StreamListRow *list, const StreamId *songs, size_t count);
bool stream_library_list_is_fresh(StreamLibrary *lib, StreamId id);  // the songs here are of the version there
void stream_library_old_artists(StreamLibrary *lib, int64_t before, StreamIds *ids);  // followed, and not asked for news since: `news:<id>` in what was missed
void stream_library_set_saved(StreamLibrary *lib, StreamId id, bool saved);
void stream_library_whole(StreamLibrary *lib, StreamId id, const char *label);  // every song of it is here
bool stream_library_is_whole(StreamLibrary *lib, StreamId id);
const char *stream_library_page(StreamLibrary *lib, AzaArena *arena, StreamId id);  // what it said last, or NULL
void stream_library_set_page(StreamLibrary *lib, StreamId id, AzaStr json);

// ---- what you did here -----------------------------------------------------------------------------------

void stream_library_add_recent(StreamLibrary *lib, const StreamItem *item);
void stream_library_add_picked(StreamLibrary *lib, const StreamItem *item);
bool stream_library_episode(StreamLibrary *lib, StreamId id, uint32_t *ms, bool *played);
void stream_library_set_episode(StreamLibrary *lib, StreamId id, uint32_t ms, bool played);
bool stream_library_missed(StreamLibrary *lib, const char *what, int64_t after);  // looked for and not found since
void stream_library_miss(StreamLibrary *lib, const char *what);

// What's in the library with these words, the best first, labelled ("Song · Neon Coast").
void stream_db_search(AzaDb *db, AzaArena *arena, const char *typed, StreamFilter filter, uint32_t limit, StreamItemList *out);

static inline int64_t stream_now(void) { return aza_now_ms() / 1000; }
