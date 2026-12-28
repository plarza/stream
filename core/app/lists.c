#include "lists.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

// ---- statements -----------------------------------------------------------------------------------

static void bind(StreamListing *l, AzaValue value) {
  AZA_PUSH(&l->values, value);
}

// Binds a text, copied, and answers its number.
static size_t bind_text(StreamListing *l, AzaStr text) {
  bind(l, v_str(aza_put_str(&l->arena, text)));
  return l->values.count;
}

// "0, 2": the numbers of the services that are off.
static void add_off(AzaBuf *buf, uint32_t off) {
  const char *before = "";
  for (int source = STREAM_LOCAL; source < STREAM_SOURCES; source++) {
    if (!(off >> source & 1)) continue;
    aza_add_format(buf, "%s%d", before, source);
    before = ", ";
  }
}

static const char *off_text(StreamListing *l, uint32_t off) {
  AzaBuf buf = {0};
  add_off(&buf, off);
  const char *text = aza_put_text(&l->arena, aza_all(&buf));
  aza_free(&buf);
  return text;
}

typedef struct {
  const char *key;
  const char *place;
  const char *from;
  const char *own;  // the list's own order
} Shape;

static const char *made(StreamListing *l, const char *format, ...) __attribute__((format(printf, 2, 3)));
static const char *made(StreamListing *l, const char *format, ...) {
  AzaBuf buf = {0};
  va_list args;
  va_start(args, format);
  aza_add_vformat(&buf, format, args);
  va_end(args);
  const char *text = aza_put_text(&l->arena, aza_all(&buf));
  aza_free(&buf);
  return text;
}

// Of an entry of one of your playlists, the copy that plays: the best sounding on a service that's on,
// SoundCloud's last, since those are fetched whole first; or any copy at all. Each looked up by its own index:
// joined by OR, every song would be read for each of the playlist's.
#define BEST_COPY                                                                                                                       \
  "SELECT x.n FROM tracks x WHERE x.n IN (SELECT n FROM tracks WHERE hash = e.song ->> 'hash' UNION ALL\n"                               \
  "            SELECT n FROM tracks WHERE id = e.song ->> 'spotify' UNION ALL SELECT n FROM tracks WHERE id = e.song ->> 'soundcloud')\n" \
  "         ORDER BY x.source IN (%s), x.source = 2, x.good DESC, x.path IS NULL LIMIT 1"

static Shape songs_of(StreamListing *l, StreamId id, uint32_t off) {
  AzaStr text = stream_str(id);
  AzaStr yours = AZA_STR("stream:playlist:");
  if (aza_starts(text, yours)) {
    size_t v = bind_text(l, aza_from(text, yours.length));
    const char *best = made(l, BEST_COPY, off_text(l, off));
    return (Shape){"e.id", "e.position", made(l, "entries e JOIN tracks t ON t.n = (%s) WHERE e.id > ?%zu || '/' AND e.id < ?%zu || '0'", best, v, v), "place, key"};
  }
  size_t v = bind_text(l, text);
  switch (stream_kind_of(id)) {
    case STREAM_ALBUM: return (Shape){"t.id", "0", made(l, "tracks t WHERE t.album_id = ?%zu", v), "disc_no, track_no, k_title, key"};
    case STREAM_PLAYLIST:
      return (Shape){"printf('%08d', l.position)", "l.position", made(l, "list_songs l CROSS JOIN tracks t ON t.id = l.track WHERE l.list = ?%zu", v), "place, key"};
    case STREAM_ARTIST:
      if (aza_starts(text, AZA_STR("local:"))) return (Shape){"t.id", "0", made(l, "tracks t WHERE t.artist_id = ?%zu", v), "k_album, disc_no, track_no, key"};
      break;
    default: break;
  }
  // An artist's popular songs and a podcast's episodes, as their page last said.
  const char *from = made(l, "pages p JOIN json_each(p.json, '$.songs') j CROSS JOIN tracks t ON t.id = j.value WHERE p.id = ?%zu", v);
  return (Shape){"printf('%08d', j.key)", "j.key", from, "place, key"};
}

static Shape these_songs(StreamListing *l, const StreamList *list) {
  AzaBuf json = {0};
  AzaJsonOut out = {.buf = &json};
  aza_json_open_list(&out);
  for (uint32_t i = 0; i < list->count; i++) aza_json_put_str(&out, stream_str(list->ids[i]));
  aza_json_close_list(&out);
  size_t v = bind_text(l, aza_all(&json));
  aza_free(&json);
  return (Shape){"printf('%08d', j.key)", "j.key", made(l, "json_each(?%zu) j CROSS JOIN tracks t ON t.id = j.value WHERE 1", v), "place, key"};
}

static Shape shape_of(StreamListing *l, const StreamList *list, uint32_t off) {
  switch (list->kind) {
    case STREAM_UPLOADS: return (Shape){"t.id", "0", "tracks t WHERE t.source = 0", "k_title, key"};
    case STREAM_DOWNLOADED: return (Shape){"t.id", "0", "tracks t WHERE t.kept > ''", "added, key"};
    case STREAM_THESE: return these_songs(l, list);
    case STREAM_SONGS_OF: return songs_of(l, list->of, off);
  }
  return songs_of(l, 0, off);
}

static const char *order_of(StreamSort sort, const char *own) {
  switch (sort) {
    case STREAM_BY_TITLE: return "k_title, key";
    case STREAM_BY_ARTIST: return "k_artist, k_album, disc_no, track_no, key";
    case STREAM_BY_ALBUM: return "k_album, disc_no, track_no, key";
    case STREAM_BY_LENGTH: return "ms, key";
    default: return own;
  }
}

// Only what has all of these words in `where`.
static void add_words(StreamListing *l, AzaBuf *sql, const char *find, const char *where) {
  AzaStr rest = aza_str(stream_sorting(&l->arena, aza_str(find)));
  while (rest.at) {
    AzaStr word = aza_split(&rest, AZA_STR(" "));
    if (word.length) aza_add_format(sql, " AND instr(%s, ?%zu) > 0", where, bind_text(l, word));
  }
}

void stream_list_songs(StreamListing *l, const StreamList *list, const StreamOrder *order, uint32_t off) {
  *l = (StreamListing){0};
  Shape shape = shape_of(l, list, off);
  l->order = order_of(order->sort, shape.own);
  l->newest = (list->kind == STREAM_DOWNLOADED && order->sort == STREAM_OWN_ORDER) != order->reversed;
  aza_add_text(&l->sql, "SELECT " STREAM_SONG ", ");
  aza_add_format(&l->sql, "%s AS key, %s AS place, t.kept = '' AS coming, t.added AS added, t.k_title AS k_title, t.k_artist AS k_artist, t.k_album AS k_album FROM %s",
                 shape.key, shape.place, shape.from);
  add_words(l, &l->sql, order->find, "t.k_title || ' ' || t.k_artist || ' ' || t.k_album");
}

// Playlists that are copies of your own, which shows once.
#define COPIES                                                                        \
  "SELECT spotify ->> 'id' FROM playlists WHERE spotify ->> 'id' IS NOT NULL\n"       \
  "    UNION ALL SELECT soundcloud ->> 'id' FROM playlists WHERE soundcloud ->> 'id' IS NOT NULL"

typedef struct {
  const char *table;
  const char *key;
  const char *name;  // what a search looks in
  const char *order;
  const char *which;
} Section;

static void add_section(StreamListing *l, const Section *s, size_t words) {
  aza_add_format(&l->sql, "SELECT %s, %s AS key, %s FROM %s a WHERE %s", stream_covers(s->table), s->key, s->order, s->table, s->which);
  for (size_t i = 1; i <= words; i++) aza_add_format(&l->sql, " AND instr(lower(%s), ?%zu) > 0", s->name, i);
}

static size_t bind_words(StreamListing *l, const char *find) {
  AzaStr rest = aza_str(stream_sorting(&l->arena, aza_str(find)));
  while (rest.at) {
    AzaStr word = aza_split(&rest, AZA_STR(" "));
    if (word.length) bind_text(l, word);
  }
  return l->values.count;
}

void stream_list_shelf(StreamListing *l, StreamShelfKind shelf, const char *find, uint32_t services_off) {
  *l = (StreamListing){.order = "k, key"};
  size_t words = bind_words(l, find);
  const char *off = off_text(l, services_off);
  const char *saved = made(l, "a.saved = 1 AND a.source > 0 AND a.source NOT IN (%s)", off);
  switch (shelf) {
    case STREAM_PLAYLISTS: {
      l->order = "g, k, key";
      add_section(l, &(Section){"playlists", "'stream:playlist:' || a.id", "a.name || ' '", "0 AS g, -ifnull(a.made, 0) AS k", "1"}, words);
      aza_add_text(&l->sql, " UNION ALL ");
      const char *which = made(l, "a.saved = 1 AND a.id NOT IN (" COPIES ") AND CASE WHEN a.id LIKE 'soundcloud:%%' THEN 2 ELSE 1 END NOT IN (%s)", off);
      add_section(l, &(Section){"lists", "a.id", "a.name || ' ' || a.owner", "1 + a.made_for_you AS g, a.position AS k", which}, words);
      return;
    }
    case STREAM_ALBUMS:
      l->newest = true;
      return add_section(l, &(Section){"albums", "a.id", "a.title || ' ' || a.artist", "a.added AS k", saved}, words);
    case STREAM_ARTISTS: return add_section(l, &(Section){"artists", "a.id", "a.name", "a.k_name AS k", saved}, words);
    case STREAM_UPLOADED_ALBUMS: return add_section(l, &(Section){"albums", "a.id", "a.title || ' ' || a.artist", "a.k_title AS k", "a.saved = 1 AND a.source = 0"}, words);
    case STREAM_UPLOADED_ARTISTS: return add_section(l, &(Section){"artists", "a.id", "a.name", "a.k_name AS k", "a.saved = 1 AND a.source = 0"}, words);
    default: return add_section(l, &(Section){"shows", "a.id", "a.title || ' ' || a.publisher", "a.position AS k", made(l, "a.saved = 1 AND 1 NOT IN (%s)", off)}, words);
  }
}

// "Local" for a file; anything else plays from its service, here or not.
#define PLAYED_FROM "CASE p.track ->> 'source' WHEN 'Local' THEN 0 WHEN 'SoundCloud' THEN 2 ELSE 1 END"

// Every play, newest first: a song's columns, `key`, when, on which device, whether it can play, and whether the
// song is in the library. One whose song is gone is as it was noted. A file is found by its hash, or by its id
// where it was played on this device: two questions and not one with an OR, which would read every song for every
// play.
void stream_list_history(StreamListing *l, const char *device) {
  *l = (StreamListing){.order = "at, key", .newest = true};
  bind_text(l, aza_str(device));
  aza_add_text(&l->sql,
               "SELECT coalesce(t.id, p.track ->> 'id') AS id, coalesce(t.source, " PLAYED_FROM ") AS source, coalesce(t.title, p.track ->> 'title') AS title, "
               "coalesce(t.artist, p.track ->> 'artist') AS artist, coalesce(t.artist_id, p.track ->> 'artist_id') AS artist_id, t.artists AS artists, "
               "ifnull(coalesce(t.album, p.track ->> 'album'), '') AS album, coalesce(t.album_id, p.track ->> 'album_id') AS album_id,\n"
               "            coalesce(t.art, CASE WHEN p.track ->> 'art' LIKE 'http%' THEN p.track ->> 'art' END) AS art, coalesce(t.ms, p.track ->> 'duration_ms', 0) AS ms,\n"
               "            ifnull(t.track_no, 0) AS track_no, ifnull(t.disc_no, 0) AS disc_no, ifnull(coalesce(t.quality, p.track ->> 'quality'), '') AS quality,\n"
               "            t.kept > '' AS downloaded, ifnull(t.source = 0 AND t.path IS NULL, 0) AS remote,\n"
               "            p.id AS key, p.at AS at, p.device AS device, (t.n IS NOT NULL OR " PLAYED_FROM " > 0) AS playable, t.n IS NOT NULL AS here\n"
               "         FROM plays p LEFT JOIN tracks t ON t.n = coalesce(\n"
               "            (SELECT x.n FROM tracks x WHERE x.hash = p.hash ORDER BY x.path IS NULL LIMIT 1),\n"
               "            (SELECT x.n FROM tracks x WHERE x.id = p.track ->> 'id' AND (x.source > 0 OR (p.hash IS NULL AND p.id LIKE ?1 || '/%'))))");
}

void stream_listing_free(StreamListing *l) {
  aza_free(&l->sql);
  aza_arena_free(&l->arena);
  free(l->values.items);
  *l = (StreamListing){0};
}

void stream_listing_in_order(const StreamListing *l, AzaBuf *sql) {
  aza_add_text(sql, "SELECT * FROM (");
  aza_add(sql, aza_all(&l->sql));
  aza_add_text(sql, ") ORDER BY ");
  AzaStr rest = aza_str(l->order);
  for (const char *before = ""; rest.at; before = ", ") {
    AzaStr column = aza_split(&rest, AZA_STR(", "));
    aza_add_format(sql, "%s%.*s%s", before, AZA_ARG(column), l->newest ? " DESC" : "");
  }
}

// ---- letting go of long lists ---------------------------------------------------------------------

static AzaPool *freeing;

static void make_freeing(void) {
  freeing = aza_pool_new("stream-free", 1);
}

void stream_free_behind(void (*work)(void *context), void *context) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, make_freeing);
  aza_run(freeing, work, context);
}

// ---- rows -----------------------------------------------------------------------------------------

static void hear_of(AzaWatch *watch, AzaDb *db, const char *sql) {
  if (watch) aza_watch_reads(watch, db, sql);
}

static AzaQuery *ask(AzaDb *db, const StreamListing *l, AzaBuf *sql, AzaWatch *watch) {
  stream_listing_in_order(l, sql);
  hear_of(watch, db, sql->at);
  return aza_query_values(db, sql->at, l->values.items, l->values.count);
}

typedef AZA_LIST(StreamRow) RowList;

static void free_rows(void *context) {
  RowList *rows = context;
  for (size_t i = 0; i < rows->count; i++) aza_snap_drop(rows->items[i].track);
  free(rows->items);
  free(rows);
}

static void rows_end(void *snap) {
  StreamRows *rows = snap;
  if (!rows->rows) return;
  RowList *list = AZA_NEW(RowList);
  list->items = (StreamRow *)rows->rows;
  list->count = rows->count;
  stream_free_behind(free_rows, list);
}

const StreamRows *stream_read_rows(AzaDb *db, StreamLibrary *lib, const StreamListing *l, AzaWatch *watch) {
  RowList list = {0};
  AzaBuf sql = {0};
  AzaQuery *query = ask(db, l, &sql, watch);
  while (aza_next(query)) {
    const StreamTrack *track = stream_row_held(lib->tracks, query);
    AZA_PUSH(&list, ((StreamRow){.key = stream_id_str(aza_col_str(query, STREAM_SONG_COLUMNS)), .track = track}));
  }
  aza_free(&sql);
  StreamRows *rows = aza_snap_new(sizeof *rows, rows_end);
  rows->rows = list.items;
  rows->count = (uint32_t)list.count;
  return rows;
}

bool stream_same_rows(const StreamRows *a, const StreamRows *b) {
  return a->count == b->count && (a->count == 0 || memcmp(a->rows, b->rows, a->count * sizeof *a->rows) == 0);
}

// ---- covers ---------------------------------------------------------------------------------------

static StreamItems settle(AzaArena *arena, StreamItemList *list) {
  StreamItems items = {.count = (uint32_t)list->count};
  if (list->count) {
    StreamItem *all = AZA_PUTS(arena, StreamItem, list->count);
    memcpy(all, list->items, list->count * sizeof *all);
    items.items = all;
  }
  free(list->items);
  *list = (StreamItemList){0};
  return items;
}

const StreamItems *stream_read_items(AzaDb *db, const StreamListing *l, AzaWatch *watch) {
  AzaArena *arena;
  StreamItems *items = aza_snap_with_arena(sizeof *items, &arena);
  StreamItemList list = {0};
  AzaBuf sql = {0};
  AzaQuery *query = ask(db, l, &sql, watch);
  while (aza_next(query)) AZA_PUSH(&list, stream_row_item(arena, query));
  *items = settle(arena, &list);
  aza_free(&sql);
  return items;
}

const StreamItems *stream_read_picked(AzaDb *db, AzaWatch *watch) {
  static const char sql[] = "SELECT item FROM picked ORDER BY at DESC LIMIT 32";
  AzaArena *arena;
  StreamItems *items = aza_snap_with_arena(sizeof *items, &arena);
  StreamItemList list = {0};
  hear_of(watch, db, sql);
  stream_db_json_items(db, arena, sql, &list);
  *items = settle(arena, &list);
  return items;
}

static bool same_text(const char *a, const char *b) {
  return a == b || (a && b && strcmp(a, b) == 0);
}

static bool same_item(const StreamItem *a, const StreamItem *b) {
  return a->id == b->id && a->kind == b->kind && a->source == b->source && a->downloaded == b->downloaded && same_text(a->title, b->title) &&
         same_text(a->subtitle, b->subtitle) && same_text(a->art, b->art);
}

bool stream_same_items(const StreamItems *a, const StreamItems *b) {
  if (a->count != b->count) return false;
  for (uint32_t i = 0; i < a->count; i++) {
    if (!same_item(&a->items[i], &b->items[i])) return false;
  }
  return true;
}

// ---- history --------------------------------------------------------------------------------------

typedef struct {
  StreamPlay *plays;
  uint32_t count;
} PlayList;

static void free_plays(void *context) {
  PlayList *list = context;
  for (uint32_t i = 0; i < list->count; i++) aza_snap_drop(list->plays[i].track);
  free(list->plays);
  free(list);
}

static void history_end(void *snap) {
  StreamHistory *history = snap;
  if (!history->plays) return;
  PlayList *list = AZA_NEW(PlayList);
  *list = (PlayList){.plays = (StreamPlay *)history->plays, .count = history->count};
  stream_free_behind(free_plays, list);
}

typedef struct {
  AZA_LIST(StreamDay) list;
  int64_t from;  // when the day last named began
  int64_t to;
} Days;

static void note_day(Days *days, int64_t at, uint32_t place) {
  if (!days->list.count || at < days->from || at >= days->to) {
    time_t when = (time_t)at;
    struct tm day;
    StreamDay new = {.first = place};
    if (!localtime_r(&when, &day)) return;
    if (!strftime(new.day, sizeof new.day, "%Y-%m-%d", &day)) return;
    day.tm_hour = day.tm_min = day.tm_sec = 0;
    day.tm_isdst = -1;
    days->from = mktime(&day);
    day.tm_mday++;
    day.tm_isdst = -1;
    days->to = mktime(&day);
    AZA_PUSH(&days->list, new);
  }
  days->list.items[days->list.count - 1].plays++;
}

// Names of devices: a few, each kept once.
static const char *device_named(AzaArena *arena, StreamTexts *names, AzaStr name) {
  for (size_t i = 0; i < names->count; i++) {
    if (aza_same(names->items[i], name)) return names->items[i].at;
  }
  AZA_PUSH(names, aza_put_str(arena, name.at ? name : AZA_STR("")));
  return names->items[names->count - 1].at;
}

// A song that's gone from the library isn't among those shared: its id may be another's by now.
static const StreamTrack *gone_track(AzaQuery *row) {
  AzaArena arena = {0};
  StreamTrack track = stream_row_track(&arena, row);
  const StreamTrack *copy = stream_track_copy(&track);
  aza_arena_free(&arena);
  return copy;
}

const StreamHistory *stream_read_history(AzaDb *db, StreamLibrary *lib, const char *device, AzaWatch *watch) {
  StreamListing l;
  AzaBuf sql = {0};
  AZA_LIST(StreamPlay) plays = {0};
  Days days = {0};
  StreamTexts names = {0};
  AzaArena arena = {0};
  stream_list_history(&l, device);
  AzaQuery *query = ask(db, &l, &sql, watch);
  while (aza_next(query)) {
    StreamPlay play = {
        .key = stream_id_str(aza_col_str(query, STREAM_SONG_COLUMNS)),
        .played_at = aza_col_int(query, STREAM_SONG_COLUMNS + 1),
        .device = device_named(&arena, &names, aza_col_str(query, STREAM_SONG_COLUMNS + 2)),
        .playable = aza_col_int(query, STREAM_SONG_COLUMNS + 3) != 0,
    };
    play.track = aza_col_int(query, STREAM_SONG_COLUMNS + 4) ? stream_row_held(lib->tracks, query) : gone_track(query);
    note_day(&days, play.played_at, (uint32_t)plays.count);
    AZA_PUSH(&plays, play);
  }
  aza_free(&sql);
  stream_listing_free(&l);

  // The days and the devices' names go with it, in one piece.
  StreamHistory *history = aza_snap_new(sizeof *history, history_end);
  AzaArena *kept;
  void *texts = aza_snap_with_arena(0, &kept);
  *kept = arena;
  if (days.list.count) {
    StreamDay *all = AZA_PUTS(kept, StreamDay, days.list.count);
    memcpy(all, days.list.items, days.list.count * sizeof *all);
    history->days = all;
  }
  history->day_count = (uint32_t)days.list.count;
  history->plays = plays.items;
  history->count = (uint32_t)plays.count;
  aza_snap_also(history, texts);
  free(days.list.items);
  free(names.items);
  return history;
}

static bool same_credits(const StreamTrack *a, const StreamTrack *b) {
  if (a->artist_count != b->artist_count) return false;
  for (uint32_t i = 0; i < a->artist_count; i++) {
    if (a->artists[i].id != b->artists[i].id || !same_text(a->artists[i].name, b->artists[i].name)) return false;
  }
  return true;
}

static bool same_track(const StreamTrack *a, const StreamTrack *b) {
  if (a == b) return true;
  return a->id == b->id && a->source == b->source && a->downloaded == b->downloaded && a->remote == b->remote && a->track_number == b->track_number &&
         a->disc_number == b->disc_number && a->duration_ms == b->duration_ms && a->artist_id == b->artist_id && a->album_id == b->album_id && same_text(a->title, b->title) &&
         same_text(a->artist, b->artist) && same_text(a->album, b->album) && same_text(a->art, b->art) && same_text(a->quality, b->quality) && same_credits(a, b);
}

bool stream_same_history(const StreamHistory *a, const StreamHistory *b) {
  if (a->count != b->count || a->day_count != b->day_count) return false;
  for (uint32_t i = 0; i < a->count; i++) {
    const StreamPlay *x = &a->plays[i];
    const StreamPlay *y = &b->plays[i];
    if (x->key != y->key || x->played_at != y->played_at || x->playable != y->playable || !same_text(x->device, y->device) || !same_track(x->track, y->track)) return false;
  }
  return a->day_count == 0 || memcmp(a->days, b->days, a->day_count * sizeof *a->days) == 0;
}

// ---- home -----------------------------------------------------------------------------------------

typedef struct {
  int64_t at;
  size_t order;
  StreamItem item;
} Heard;
typedef AZA_LIST(Heard) HeardList;

typedef struct {
  AzaDb *db;
  AzaArena *arena;
  uint32_t off;
  HeardList all;
  struct {
    StreamId *items;
    size_t count;
    size_t room;
  } asked;
  StreamItemList known;  // for each of `asked`; id 0: isn't there
} Homing;

static bool is_shown(const Homing *h, StreamSource source) {
  return !(h->off >> source & 1);
}

static void hear(Homing *h, int64_t at, StreamItem item) {
  AZA_PUSH(&h->all, ((Heard){.at = at, .order = h->all.count, .item = item}));
}

static void hear_id(Homing *h, int64_t at, StreamId id) {
  size_t i = 0;
  while (i < h->asked.count && h->asked.items[i] != id) i++;
  if (i == h->asked.count) {
    StreamItem item = {0};
    if (!stream_db_item(h->db, h->arena, id, &item)) item.id = 0;
    AZA_PUSH(&h->asked, id);
    AZA_PUSH(&h->known, item);
  }
  if (h->known.items[i].id) hear(h, at, h->known.items[i]);
}

// A pin as it is on this device: its cover, its name, and a file by its hash.
static StreamItems read_pins(Homing *h, StreamIds *ids) {
  StreamItemList pins = {0};
  AzaQuery *query = aza_query(h->db, "SELECT item, hash FROM pins ORDER BY position, id", "");
  while (aza_next(query)) {
    StreamItem pin;
    StreamItem here;
    if (!stream_read_item(h->arena, aza_json_read(h->arena, aza_col_str(query, 0), NULL), &pin)) continue;
    bool found;
    if (aza_col_null(query, 1)) {
      found = stream_db_item(h->db, h->arena, pin.id, &here);
    } else {
      StreamTrack track;
      found = stream_db_track(h->db, h->arena, &track, "SELECT " STREAM_SONG " FROM tracks t WHERE t.hash = ?1 ORDER BY t.path IS NULL LIMIT 1",
                              STREAM_VALUES(v_str(aza_col_str(query, 1))));
      if (found) here = stream_item_of(&track);
    }
    // The library's copy may have no cover where the pin does.
    if (found && !here.art) here.art = pin.art;
    if (!found) here = pin;
    AZA_PUSH(ids, here.id);
    if (is_shown(h, here.source)) AZA_PUSH(&pins, here);
  }
  return settle(h->arena, &pins);
}

static StreamItems read_recents(Homing *h) {
  StreamItemList recents = {0};
  AzaQuery *query = aza_query(h->db, "SELECT item, at FROM recents ORDER BY at DESC, id LIMIT 64", "");
  while (aza_next(query)) {
    StreamItem kept;
    StreamItem item;
    if (!stream_read_item(h->arena, aza_json_read(h->arena, aza_col_str(query, 0), NULL), &kept)) continue;
    if (!stream_db_item(h->db, h->arena, kept.id, &item)) item = kept;
    if (!is_shown(h, item.source)) continue;
    hear(h, aza_col_int(query, 1), item);
    AZA_PUSH(&recents, item);
  }
  return settle(h->arena, &recents);
}

// Another device wrote it: it may be any number.
static int64_t in_milliseconds(int64_t seconds) {
  int64_t ms;
  return __builtin_mul_overflow(seconds, 1000, &ms) ? 0 : ms;
}

static void read_heard(Homing *h, const char *device, AzaWatch *watch) {
  StreamListing l;
  AzaBuf sql = {0};
  stream_list_history(&l, device);
  aza_add_format(&sql, "SELECT * FROM (%s) ORDER BY at DESC, key DESC LIMIT 256", l.sql.at);
  hear_of(watch, h->db, sql.at);
  AzaQuery *query = aza_query_values(h->db, sql.at, l.values.items, l.values.count);
  while (aza_next(query)) {
    StreamTrack track = stream_row_track(h->arena, query);
    if (!is_shown(h, track.source)) continue;
    // A song brings its album and its artists along.
    int64_t at = in_milliseconds(aza_col_int(query, STREAM_SONG_COLUMNS + 1));
    hear(h, at, stream_item_of(&track));
    if (track.album_id) hear_id(h, at, track.album_id);
    for (uint32_t i = 0; i < track.artist_count; i++) hear_id(h, at, track.artists[i].id);
  }
  aza_free(&sql);
  stream_listing_free(&l);
}

static int latest_first(const void *a, const void *b) {
  const Heard *x = a;
  const Heard *y = b;
  if (x->at != y->at) return x->at > y->at ? -1 : 1;
  return x->order < y->order ? -1 : 1;
}

static void keep_first(HeardList *all) {
  size_t kept = 0;
  for (size_t i = 0; i < all->count; i++) {
    size_t k = 0;
    while (k < kept && all->items[k].item.id != all->items[i].item.id) k++;
    if (k == kept) all->items[kept++] = all->items[i];
  }
  all->count = kept;
}

static StreamItems heard_of(Homing *h, StreamKind kind) {
  StreamItemList some = {0};
  for (size_t i = 0; i < h->all.count && some.count < 12; i++) {
    if (h->all.items[i].item.kind == kind) AZA_PUSH(&some, h->all.items[i].item);
  }
  return settle(h->arena, &some);
}

static bool has_id(const StreamItemList *items, StreamId id) {
  for (size_t i = 0; i < items->count; i++) {
    if (items->items[i].id == id) return true;
  }
  return false;
}

// What the artists you follow brought out lately, as their pages said last. Opened once, it's among the recents.
static StreamItems read_fresh(Homing *h, AzaWatch *watch) {
  enum { DAYS = 32, MOST = 32 };
  static const char SQL[] =
      "SELECT r.value, a.name FROM artists a JOIN pages p ON p.id = a.id, json_each(json_extract(p.json, '$.releases')) r\n"
      "WHERE a.saved = 1 AND a.source = 1 AND r.value ->> 'date' BETWEEN date('now', 'localtime', ?1) AND date('now', 'localtime') AND r.value ->> 'kind' <> 'Compilation'\n"
      "  AND NOT EXISTS (SELECT 1 FROM recents WHERE id = r.value ->> '$.item.id') AND NOT EXISTS (SELECT 1 FROM albums WHERE saved = 1 AND id = r.value ->> '$.item.id')\n"
      "ORDER BY r.value ->> 'date' DESC, a.k_name, r.key";
  StreamItemList fresh = {0};
  if (!is_shown(h, STREAM_SPOTIFY)) return settle(h->arena, &fresh);
  hear_of(watch, h->db, SQL);
  char since[16];
  snprintf(since, sizeof since, "-%d days", DAYS);
  AzaQuery *query = aza_query_values(h->db, SQL, STREAM_VALUES(v_text(since)));
  while (aza_next(query)) {
    StreamRelease release;
    if (fresh.count == MOST || !stream_read_release(h->arena, aza_json_read(h->arena, aza_col_str(query, 0), NULL), &release) || has_id(&fresh, release.item.id)) continue;
    release.item.subtitle = aza_put_text(h->arena, aza_col_str(query, 1));
    AZA_PUSH(&fresh, release.item);
  }
  return settle(h->arena, &fresh);
}

const StreamHomeHeld *stream_read_home(AzaDb *db, const char *device, uint32_t off, AzaWatch *watch) {
  Homing h = {.db = db, .off = off};
  StreamIds pinned = {0};
  StreamHomeHeld *held = aza_snap_with_arena(sizeof *held, &h.arena);
  StreamHome *home = &held->shown;
  hear_of(watch, db, "SELECT position, item, hash FROM pins");
  hear_of(watch, db, "SELECT item, at FROM recents");
  static const char *const tables[] = {"albums", "artists", "lists", "shows", "playlists"};
  for (size_t i = 0; watch && i < sizeof tables / sizeof *tables; i++) {
    char sql[2048];
    snprintf(sql, sizeof sql, "SELECT %s FROM %s a", stream_covers(tables[i]), tables[i]);
    hear_of(watch, db, sql);
  }
  home->pins = read_pins(&h, &pinned);
  StreamId *ids = AZA_PUTS(h.arena, StreamId, pinned.count + 1);
  if (pinned.count) memcpy(ids, pinned.items, pinned.count * sizeof *ids);
  held->pinned = ids;
  held->pinned_count = (uint32_t)pinned.count;
  free(pinned.items);
  home->recents = read_recents(&h);
  read_heard(&h, device, watch);
  for (uint32_t i = 0; i < home->recents.count; i++) {
    const StreamItem *item = &home->recents.items[i];
    if (item->kind != STREAM_ALBUM) continue;
    AzaStr by = aza_one_str(db, h.arena, "SELECT artist_id FROM albums WHERE id = ?1", "s", stream_str(item->id));
    if (by.at) hear_id(&h, h.all.items[i].at, stream_id_str(by));
  }
  if (h.all.count) qsort(h.all.items, h.all.count, sizeof *h.all.items, latest_first);
  keep_first(&h.all);
  home->artists = heard_of(&h, STREAM_ARTIST);
  home->albums = heard_of(&h, STREAM_ALBUM);
  home->songs = heard_of(&h, STREAM_TRACK);
  home->fresh = read_fresh(&h, watch);
  if (home->recents.count > 24) home->recents.count = 24;
  free(h.all.items);
  free(h.asked.items);
  free(h.known.items);
  return held;
}

bool stream_same_home(const StreamHomeHeld *x, const StreamHomeHeld *y) {
  if (x->pinned_count != y->pinned_count || memcmp(x->pinned, y->pinned, x->pinned_count * sizeof *x->pinned) != 0) return false;
  const StreamHome *a = &x->shown;
  const StreamHome *b = &y->shown;
  return stream_same_items(&a->pins, &b->pins) && stream_same_items(&a->recents, &b->recents) && stream_same_items(&a->artists, &b->artists) &&
         stream_same_items(&a->albums, &b->albums) && stream_same_items(&a->songs, &b->songs) && stream_same_items(&a->fresh, &b->fresh);
}

// ---- what a page said last ------------------------------------------------------------------------

static const char *text_or(AzaArena *arena, const AzaJson *json, const char *key) {
  AzaStr text = aza_json_str(aza_json_get(json, key));
  return text.at ? aza_put_text(arena, text) : "";
}

bool stream_read_kept(AzaArena *arena, AzaStr json, StreamKeptPage *kept) {
  *kept = (StreamKeptPage){.detail = ""};
  const AzaJson *all = json.at ? aza_json_read(arena, json, NULL) : NULL;
  if (!aza_json_is(all, AZA_OBJECT)) return false;
  kept->detail = text_or(arena, all, "detail");
  AZA_EACH(song, aza_json_get(all, "songs")) {
    if (aza_json_str(song).length) AZA_PUSH(&kept->songs, stream_id_str(aza_json_str(song)));
  }
  AZA_EACH(one, aza_json_get(all, "releases")) {
    StreamRelease release;
    if (stream_read_release(arena, one, &release)) AZA_PUSH(&kept->releases, release);
  }
  StreamArtist *artist = AZA_PUT(arena, StreamArtist);
  if (stream_read_artist(arena, aza_json_get(all, "artist"), artist)) kept->artist = artist;
  const AzaJson *episodes = aza_json_get(all, "episodes");
  if (!aza_json_is(episodes, AZA_LISTED) || !episodes->count) return true;
  kept->episodes = aza_put(arena, episodes->count * sizeof *kept->episodes);
  AZA_EACH(one, episodes) {
    const char *released = aza_put_text(arena, aza_json_str(aza_json_at(one, 0)));
    const char *description = aza_put_text(arena, aza_json_str(aza_json_at(one, 1)));
    kept->episodes[kept->episode_count].released = released ? released : "";
    kept->episodes[kept->episode_count++].description = description ? description : "";
  }
  return true;
}

void stream_write_kept(AzaBuf *buf, const StreamKeptPage *kept) {
  AzaJsonOut out = {.buf = buf};
  aza_json_open(&out);
  aza_json_key(&out, "songs");
  aza_json_open_list(&out);
  for (size_t i = 0; i < kept->songs.count; i++) aza_json_put_str(&out, stream_str(kept->songs.items[i]));
  aza_json_close_list(&out);
  aza_json_key(&out, "detail");
  aza_json_put_text(&out, kept->detail ? kept->detail : "");
  aza_json_key(&out, "releases");
  aza_json_open_list(&out);
  for (size_t i = 0; i < kept->releases.count; i++) stream_write_release(&out, &kept->releases.items[i]);
  aza_json_close_list(&out);
  aza_json_key(&out, "artist");
  if (kept->artist) stream_write_artist(&out, kept->artist);
  else aza_json_put_null(&out);
  aza_json_key(&out, "episodes");
  aza_json_open_list(&out);
  for (size_t i = 0; i < kept->episode_count; i++) {
    aza_json_open_list(&out);
    aza_json_put_text(&out, kept->episodes[i].released);
    aza_json_put_text(&out, kept->episodes[i].description);
    aza_json_close_list(&out);
  }
  aza_json_close_list(&out);
  aza_json_close(&out);
}

void stream_free_kept(StreamKeptPage *kept) {
  free(kept->songs.items);
  free(kept->releases.items);
}

// ---- pages ----------------------------------------------------------------------------------------

const char *stream_songs_detail(AzaArena *arena, uint32_t year, uint32_t songs, uint64_t ms) {
  AzaBuf buf = {0};
  if (year) aza_add_format(&buf, "%u · ", year);
  aza_add_format(&buf, "%u song%s · ", songs, songs == 1 ? "" : "s");
  if (ms < 60000) aza_add_format(&buf, "%llu sec", ms / 1000);
  else if (ms < 3600000) aza_add_format(&buf, "%llu min", ms / 60000);
  else if (ms / 60000 % 60 == 0) aza_add_format(&buf, "%llu hr", ms / 3600000);
  else aza_add_format(&buf, "%llu hr %llu min", ms / 3600000, ms / 60000 % 60);
  const char *detail = aza_put_text(arena, aza_all(&buf));
  aza_free(&buf);
  return detail;
}

typedef struct {
  AzaDb *db;
  AzaArena *arena;
  AzaWatch *watch;
  StreamId id;
  StreamPage *page;
  uint64_t ms;
} Paging;

static AzaQuery *of_page(Paging *p, const char *sql) {
  hear_of(p->watch, p->db, sql);
  return SQL_ASK(p->db, sql, v_id(p->id));
}

static void add_up(Paging *p, uint32_t off) {
  StreamListing l;
  AzaBuf sql = {0};
  StreamList list = stream_songs_of(p->id);
  stream_list_songs(&l, &list, &(StreamOrder){0}, off);
  aza_add_format(&sql,
                 "SELECT count(*), ifnull(sum(ms), 0), ifnull(sum(source = 1 OR remote), 0), ifnull(sum(downloaded), 0), ifnull(sum(coming), 0), min(quality), max(quality)\n"
                 "         FROM (%s)",
                 l.sql.at);
  hear_of(p->watch, p->db, sql.at);
  AzaQuery *query = aza_query_values(p->db, sql.at, l.values.items, l.values.count);
  if (aza_next(query)) {
    p->page->songs = (uint32_t)aza_col_int(query, 0);
    p->ms = (uint64_t)aza_col_int(query, 1);
    p->page->can_download = (uint32_t)aza_col_int(query, 2);
    p->page->downloaded = (uint32_t)aza_col_int(query, 3);
    p->page->coming = (uint32_t)aza_col_int(query, 4);
    AzaStr quality = aza_col_str(query, 5);
    if (quality.length && aza_same(quality, aza_col_str(query, 6))) p->page->quality = aza_put_text(p->arena, quality);
    aza_done(query);
  }
  aza_free(&sql);
  stream_listing_free(&l);
}

static bool album_page(Paging *p) {
  StreamPage *page = p->page;
  bool local = page->item.source == STREAM_LOCAL;
  uint32_t year = 0;
  const char *whole = NULL;
  AzaQuery *query = of_page(p, "SELECT year, saved, whole FROM albums WHERE id = ?1");
  if (aza_next(query)) {
    year = (uint32_t)aza_col_int(query, 0);
    page->saved = aza_col_int(query, 1) != 0 && !local;
    whole = aza_put_text(p->arena, aza_col_str(query, 2));
    aza_done(query);
  }
  if (!local && !whole) return false;
  page->detail = stream_songs_detail(p->arena, year, page->songs, p->ms);
  if (whole && whole[0]) page->description = aza_put_format(p->arena, "℗ %s", whole).at;
  StreamTrack first;
  bool any = stream_db_track(p->db, p->arena, &first, "SELECT " STREAM_SONG " FROM tracks t WHERE t.album_id = ?1 ORDER BY t.disc_no, t.track_no, t.k_title LIMIT 1",
                             STREAM_VALUES(v_id(p->id)));
  if (any && first.artist_count) page->by = first.artists[0];
  return true;
}

static bool playlist_page(Paging *p) {
  AzaQuery *query = of_page(p, "SELECT description FROM lists WHERE id = ?1");
  if (aza_next(query)) {
    p->page->description = aza_put_text(p->arena, aza_col_str(query, 0));
    aza_done(query);
  }
  return p->page->item.source == STREAM_LOCAL || p->page->songs > 0;
}

static void put_releases(Paging *p, StreamReleaseList *releases) {
  if (!releases->count) return;
  StreamRelease *all = AZA_PUTS(p->arena, StreamRelease, releases->count);
  memcpy(all, releases->items, releases->count * sizeof *all);
  p->page->releases = all;
  p->page->release_count = (uint32_t)releases->count;
}

static bool local_artist_page(Paging *p) {
  StreamReleaseList releases = {0};
  char sql[2048];
  snprintf(sql, sizeof sql, "SELECT %s, a.year FROM albums a WHERE a.artist_id = ?1 ORDER BY a.year DESC, a.k_title", stream_covers("albums"));
  AzaQuery *query = of_page(p, sql);
  while (aza_next(query)) {
    StreamRelease release = {.item = stream_row_item(p->arena, query), .kind = STREAM_RELEASE_ALBUM, .date = ""};
    int64_t year = aza_col_int(query, 7);
    if (year > 0) release.date = aza_put_format(p->arena, "%lld", (long long)year).at;
    release.item.subtitle = release.date;
    AZA_PUSH(&releases, release);
  }
  p->page->detail = aza_put_format(p->arena, "%zu album%s", releases.count, releases.count == 1 ? "" : "s").at;
  put_releases(p, &releases);
  free(releases.items);
  return true;
}

static bool artist_page(Paging *p, StreamKeptPage *kept) {
  hear_of(p->watch, p->db, "SELECT saved FROM artists WHERE id = ?1");
  p->page->saved = aza_one_int(p->db, 0, "SELECT saved FROM artists WHERE id = ?1", "s", stream_str(p->id)) != 0;
  p->page->detail = kept->detail;
  p->page->artist = kept->artist;
  put_releases(p, &kept->releases);
  return true;
}

static bool show_page(Paging *p, StreamLibrary *lib, const StreamKeptPage *kept) {
  StreamPage *page = p->page;
  AzaQuery *query = of_page(p, "SELECT saved, description FROM shows WHERE id = ?1");
  if (aza_next(query)) {
    page->saved = aza_col_int(query, 0) != 0;
    page->description = aza_put_text(p->arena, aza_col_str(query, 1));
    aza_done(query);
  }
  page->detail = aza_put_format(p->arena, "%zu episode%s", kept->songs.count, kept->songs.count == 1 ? "" : "s").at;
  hear_of(p->watch, p->db, "SELECT ms, played FROM episodes WHERE id = ?1");
  hear_of(p->watch, p->db, "SELECT " STREAM_SONG " FROM tracks t WHERE t.id = ?1");
  size_t most = kept->songs.count < kept->episode_count ? kept->songs.count : kept->episode_count;
  StreamEpisode *episodes = AZA_PUTS(p->arena, StreamEpisode, most + 1);
  for (size_t i = 0; i < most; i++) {
    StreamId id = kept->songs.items[i];
    AzaQuery *song = SQL_ASK(p->db, "SELECT " STREAM_SONG " FROM tracks t WHERE t.id = ?1", v_id(id));
    if (!aza_next(song)) continue;
    StreamEpisode *episode = &episodes[page->episode_count++];
    episode->track = stream_row_held(lib->tracks, song);
    aza_done(song);
    aza_snap_also(page, episode->track);
    episode->released = kept->episodes[i].released;
    episode->description = kept->episodes[i].description;
    AzaQuery *left = SQL_ASK(p->db, "SELECT ms, played FROM episodes WHERE id = ?1", v_id(id));
    if (!aza_next(left)) continue;
    episode->resume_ms = (uint32_t)aza_col_int(left, 0);
    episode->played = aza_col_int(left, 1) != 0;
    aza_done(left);
  }
  page->episodes = episodes;
  return true;
}

static void hear_of_tile(Paging *p) {
  static const char *const tables[] = {[STREAM_ALBUM] = "albums", [STREAM_ARTIST] = "artists", [STREAM_PLAYLIST] = "lists", [STREAM_SHOW] = "shows"};
  const char *table = aza_starts(stream_str(p->id), AZA_STR("stream:playlist:")) ? "playlists" : tables[stream_kind_of(p->id)];
  if (!p->watch || !table) return;
  char sql[2048];
  snprintf(sql, sizeof sql, "SELECT %s FROM %s a WHERE a.id = ?1", stream_covers(table), table);
  hear_of(p->watch, p->db, sql);
}

static bool is_pinned(Paging *p) {
  hear_of(p->watch, p->db, "SELECT item, hash FROM pins ORDER BY position, id");
  Homing h = {.db = p->db, .arena = p->arena};
  StreamIds ids = {0};
  bool pinned = false;
  read_pins(&h, &ids);
  for (size_t i = 0; i < ids.count; i++) pinned = pinned || ids.items[i] == p->id;
  free(ids.items);
  return pinned;
}

StreamPage *stream_read_page(AzaDb *db, StreamLibrary *lib, StreamId id, uint32_t off, AzaArena **arena, AzaWatch *watch) {
  StreamPage *page = aza_snap_with_arena(sizeof *page, arena);
  Paging p = {.db = db, .arena = *arena, .watch = watch, .id = id, .page = page};
  hear_of_tile(&p);
  AzaQuery *query = of_page(&p, "SELECT json FROM pages WHERE id = ?1");
  AzaStr json = AZA_NONE;
  if (aza_next(query)) {
    json = aza_put_str(p.arena, aza_col_str(query, 0));
    aza_done(query);
  }
  bool known = stream_db_item(db, p.arena, id, &page->item) && page->item.kind != STREAM_TRACK;
  if (known) {
    StreamKeptPage kept;
    bool has_kept = stream_read_kept(p.arena, json, &kept);
    add_up(&p, off);
    page->pinned = is_pinned(&p);
    page->detail = stream_songs_detail(p.arena, 0, page->songs, p.ms);
    page->yours = aza_starts(stream_str(id), AZA_STR("stream:playlist:"));
    switch (page->item.kind) {
      case STREAM_ALBUM: known = album_page(&p); break;
      case STREAM_PLAYLIST: known = playlist_page(&p); break;
      case STREAM_ARTIST: known = page->item.source == STREAM_LOCAL ? local_artist_page(&p) : has_kept && artist_page(&p, &kept); break;
      default: known = has_kept && show_page(&p, lib, &kept); break;
    }
    stream_free_kept(&kept);
  }
  if (known) return page;
  aza_snap_drop(page);
  return NULL;
}

static bool same_artist(const StreamArtist *a, const StreamArtist *b) {
  if (!a || !b) return a == b;
  if (a->monthly_listeners != b->monthly_listeners || a->followers != b->followers || a->world_rank != b->world_rank || a->city_count != b->city_count) return false;
  for (uint32_t i = 0; i < a->city_count; i++) {
    if (a->cities[i].listeners != b->cities[i].listeners || !same_text(a->cities[i].city, b->cities[i].city) || !same_text(a->cities[i].country, b->cities[i].country)) return false;
  }
  return same_text(a->biography, b->biography) && same_text(a->header, b->header);
}

static bool same_parts(const StreamPage *a, const StreamPage *b) {
  if (a->release_count != b->release_count || a->episode_count != b->episode_count || a->copy_count != b->copy_count) return false;
  for (uint32_t i = 0; i < a->release_count; i++) {
    const StreamRelease *x = &a->releases[i];
    const StreamRelease *y = &b->releases[i];
    if (x->kind != y->kind || !same_text(x->date, y->date) || !same_item(&x->item, &y->item)) return false;
  }
  for (uint32_t i = 0; i < a->episode_count; i++) {
    const StreamEpisode *x = &a->episodes[i];
    const StreamEpisode *y = &b->episodes[i];
    if (x->resume_ms != y->resume_ms || x->played != y->played || !same_text(x->released, y->released) || !same_text(x->description, y->description) || !same_track(x->track, y->track)) {
      return false;
    }
  }
  for (uint32_t i = 0; i < a->copy_count; i++) {
    const StreamCopy *x = &a->copies[i];
    const StreamCopy *y = &b->copies[i];
    if (x->service != y->service || x->on != y->on || x->syncing != y->syncing || x->id != y->id || x->found != y->found || x->total != y->total || !same_text(x->problem, y->problem)) {
      return false;
    }
  }
  return true;
}

bool stream_same_page(const StreamPage *a, const StreamPage *b) {
  return same_item(&a->item, &b->item) && same_text(a->detail, b->detail) && same_text(a->description, b->description) && a->songs == b->songs &&
         a->can_download == b->can_download && a->downloaded == b->downloaded && a->coming == b->coming && a->current == b->current && same_text(a->quality, b->quality) &&
         a->by.id == b->by.id && same_text(a->by.name, b->by.name) && a->saved == b->saved && a->pinned == b->pinned && a->yours == b->yours && same_artist(a->artist, b->artist) &&
         same_parts(a, b);
}
