#include "model.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

StreamError stream_error_of(const AzaError *error) {
  switch (error->problem) {
    case AZA_OK: return STREAM_OK;
    case AZA_MISSING: return STREAM_NOT_FOUND;
    default: return STREAM_FAILED;
  }
}

// ---- ids ------------------------------------------------------------------------------------------

// Every text there is, by its number: pages of them, never moved, so that reading one takes no lock.
enum { PAGE = 1 << 12, PAGES = 1 << 14 };
static _Atomic(AzaStr *) pages[PAGES];

// And their numbers, by the hash of the text. Looking one up takes no lock either: a table only ever gains
// numbers, and a larger one takes its place whole. The one before is kept, since somebody may be in it; all of
// them together are no larger than the last.
typedef struct {
  size_t room;  // a power of two
  _Atomic uint32_t places[];
} Numbers;
static _Atomic(Numbers *) numbers;

static struct {
  pthread_mutex_t lock;  // to add one
  uint64_t count;        // numbers given out, 0 among them
  AzaArena texts;
} ids = {.lock = PTHREAD_MUTEX_INITIALIZER, .count = 1};

AzaStr stream_str(StreamId id) {
  if (id == 0 || id >= (uint64_t)PAGE * PAGES) return AZA_STR("");
  const AzaStr *page = atomic_load_explicit(&pages[id / PAGE], memory_order_acquire);
  return page ? page[id % PAGE] : AZA_STR("");
}

const char *stream_text(StreamId id) {
  return stream_str(id).at;
}

// Its place in the table, or the free one where it goes.
static size_t place_of(Numbers *table, AzaStr text, uint32_t *id) {
  size_t at = aza_hash(text) & (table->room - 1);
  for (;; at = (at + 1) & (table->room - 1)) {
    *id = atomic_load_explicit(&table->places[at], memory_order_acquire);
    if (!*id || aza_same(stream_str(*id), text)) return at;
  }
}

static Numbers *widen(Numbers *before) {
  size_t room = before ? before->room * 2 : 1 << 12;
  Numbers *table = aza_alloc(sizeof(Numbers) + room * sizeof(uint32_t));
  table->room = room;
  uint32_t none;
  for (uint64_t id = 1; id < ids.count; id++) table->places[place_of(table, stream_str(id), &none)] = (uint32_t)id;
  atomic_store_explicit(&numbers, table, memory_order_release);
  return table;
}

static uint32_t give_number(AzaStr text) {
  uint64_t id = ids.count;
  if (id >= (uint64_t)PAGE * PAGES) {
    aza_log("too many ids");
    abort();
  }
  AzaStr *page = atomic_load_explicit(&pages[id / PAGE], memory_order_relaxed);
  if (!page) {
    page = AZA_ARRAY(AzaStr, PAGE);
    atomic_store_explicit(&pages[id / PAGE], page, memory_order_release);
  }
  page[id % PAGE] = aza_put_str(&ids.texts, text);
  ids.count++;
  return (uint32_t)id;
}

StreamId stream_id_str(AzaStr text) {
  if (text.length == 0) return 0;
  uint32_t id = 0;
  Numbers *table = atomic_load_explicit(&numbers, memory_order_acquire);
  if (table) place_of(table, text, &id);
  if (id) return id;
  pthread_mutex_lock(&ids.lock);
  table = atomic_load_explicit(&numbers, memory_order_relaxed);
  if (!table || ids.count * 2 >= table->room) table = widen(table);
  size_t at = place_of(table, text, &id);
  if (!id) {
    id = give_number(text);
    atomic_store_explicit(&table->places[at], id, memory_order_release);
  }
  pthread_mutex_unlock(&ids.lock);
  return id;
}

StreamId stream_id(const char *text) {
  return stream_id_str(aza_str(text));
}

StreamId stream_id_format(const char *format, ...) {
  AzaBuf buf = {0};
  va_list args;
  va_start(args, format);
  aza_add_vformat(&buf, format, args);
  va_end(args);
  StreamId id = stream_id_str(aza_all(&buf));
  aza_free(&buf);
  return id;
}

AzaStr stream_id_kind(AzaStr id) {
  aza_split(&id, AZA_STR(":"));
  AzaStr kind = aza_split(&id, AZA_STR(":"));
  return kind.at ? kind : AZA_STR("");
}

AzaStr stream_id_rest(AzaStr id) {
  aza_split(&id, AZA_STR(":"));
  aza_split(&id, AZA_STR(":"));
  return id.at ? id : AZA_STR("");
}

StreamKind stream_kind_of(StreamId id) {
  AzaStr kind = stream_id_kind(stream_str(id));
  if (aza_same(kind, AZA_STR("album"))) return STREAM_ALBUM;
  if (aza_same(kind, AZA_STR("artist"))) return STREAM_ARTIST;
  if (aza_same(kind, AZA_STR("playlist"))) return STREAM_PLAYLIST;
  if (aza_same(kind, AZA_STR("show"))) return STREAM_SHOW;
  return STREAM_TRACK;
}

StreamSource stream_source_of(StreamId id) {
  AzaStr text = stream_str(id);
  if (aza_starts(text, AZA_STR("spotify:"))) return STREAM_SPOTIFY;
  if (aza_starts(text, AZA_STR("soundcloud:"))) return STREAM_SOUNDCLOUD;
  return STREAM_LOCAL;
}

// ---- snapshots ------------------------------------------------------------------------------------

const void *stream_keep(const void *snapshot) {
  return aza_snap_hold(snapshot);
}

void stream_release(const void *snapshot) {
  aza_snap_drop(snapshot);
}

// ---- songs ----------------------------------------------------------------------------------------

bool stream_is_episode(const StreamTrack *track) {
  return aza_starts(stream_str(track->id), AZA_STR("spotify:episode:"));
}

StreamItem stream_item_of(const StreamTrack *track) {
  return (StreamItem){
      .id = track->id,
      .kind = STREAM_TRACK,
      .source = track->source,
      .downloaded = track->downloaded,
      .title = track->title,
      .subtitle = track->artist,
      .art = track->art,
  };
}

StreamItem stream_put_item(AzaArena *arena, const StreamItem *item) {
  StreamItem copy = *item;
  copy.title = aza_put_text(arena, aza_str(item->title));
  copy.subtitle = aza_put_text(arena, aza_str(item->subtitle));
  copy.art = aza_put_text(arena, aza_str(item->art));
  return copy;
}

static const StreamCredit *put_credits(AzaArena *arena, const StreamCredit *credits, uint32_t count) {
  if (count == 0) return NULL;
  StreamCredit *copy = AZA_PUTS(arena, StreamCredit, count);
  for (uint32_t i = 0; i < count; i++) {
    copy[i].id = credits[i].id;
    copy[i].name = aza_put_text(arena, aza_str(credits[i].name));
  }
  return copy;
}

StreamTrack stream_put_track(AzaArena *arena, const StreamTrack *track) {
  StreamTrack copy = *track;
  copy.title = aza_put_text(arena, aza_str(track->title));
  copy.artist = aza_put_text(arena, aza_str(track->artist));
  copy.album = aza_put_text(arena, aza_str(track->album));
  copy.art = aza_put_text(arena, aza_str(track->art));
  copy.quality = aza_put_text(arena, aza_str(track->quality));
  copy.artists = put_credits(arena, track->artists, track->artist_count);
  return copy;
}

static char *lay(char **at, const char *text) {
  if (!text) return NULL;
  size_t size = strlen(text) + 1;
  char *copy = memcpy(*at, text, size);
  *at += size;
  return copy;
}

static size_t size_of(const char *text) {
  return text ? strlen(text) + 1 : 0;
}

// In one piece, since a list may have a hundred thousand of them.
const StreamTrack *stream_track_copy(const StreamTrack *track) {
  size_t credits = track->artist_count * sizeof(StreamCredit);
  size_t texts = size_of(track->title) + size_of(track->artist) + size_of(track->album) + size_of(track->art) + size_of(track->quality);
  for (uint32_t i = 0; i < track->artist_count; i++) texts += size_of(track->artists[i].name);
  StreamTrack *copy = aza_snap_new(sizeof(StreamTrack) + credits + texts, NULL);
  *copy = *track;
  StreamCredit *artists = (StreamCredit *)(copy + 1);
  char *at = (char *)artists + credits;
  copy->title = lay(&at, track->title);
  copy->artist = lay(&at, track->artist);
  copy->album = lay(&at, track->album);
  copy->art = lay(&at, track->art);
  copy->quality = lay(&at, track->quality);
  copy->artists = credits ? artists : NULL;
  for (uint32_t i = 0; i < track->artist_count; i++) {
    artists[i].id = track->artists[i].id;
    artists[i].name = lay(&at, track->artists[i].name);
  }
  return copy;
}

StreamTrack stream_track_of(const StreamStreamed *row) {
  StreamSource source = stream_source_of(row->id);
  return (StreamTrack){
      .id = row->id,
      .source = source,
      .track_number = (uint16_t)row->track_number,
      .disc_number = (uint16_t)row->disc_number,
      .duration_ms = row->duration_ms,
      .title = row->title,
      .artist = row->artist,
      .artist_id = row->artist_id,
      .artists = row->artists,
      .artist_count = row->artist_count,
      .album = row->album,
      .album_id = row->album_id,
      .art = row->art,
      .quality = source == STREAM_SOUNDCLOUD ? "AAC 160" : "OGG 320",
  };
}

// ---- as JSON --------------------------------------------------------------------------------------

static const char *const KINDS[] = {"Track", "Album", "Artist", "Playlist", "Show"};
static const char *const SOURCES[] = {"Local", "Spotify", "SoundCloud"};
static const char *const RELEASES[] = {"Album", "Single", "Ep", "Compilation"};
static const char *const SYNCS[] = {"Unsynced", "Line", "Word"};

static bool read_name(const AzaJson *json, const char *const *names, size_t count, uint8_t *out) {
  AzaStr name = aza_json_str(json);
  for (size_t i = 0; i < count; i++) {
    if (!name.at || !aza_same(name, aza_str(names[i]))) continue;
    *out = (uint8_t)i;
    return true;
  }
  return false;
}

static const char *read_text(AzaArena *arena, const AzaJson *json, const char *key) {
  return aza_put_text(arena, aza_json_str(aza_json_get(json, key)));
}

static const char *read_or(AzaArena *arena, const AzaJson *json, const char *key) {
  const char *text = read_text(arena, json, key);
  return text ? text : "";
}

static uint32_t read_u32(const AzaJson *json, const char *key) {
  int64_t n = aza_json_int(aza_json_get(json, key), 0);
  return n < 0 ? 0 : n > UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

static uint64_t read_u64(const AzaJson *json, const char *key) {
  uint64_t n = 0;
  const AzaJson *value = aza_json_get(json, key);
  if (aza_json_is(value, AZA_NUMBER)) aza_uint(value->text, &n);
  return n;
}

static void write_id(AzaJsonOut *out, StreamId id) {
  if (id) aza_json_put_str(out, stream_str(id));
  else aza_json_put_null(out);
}

static void field(AzaJsonOut *out, const char *key, const char *text) {
  aza_json_key(out, key);
  aza_json_put_text(out, text);
}

static void number(AzaJsonOut *out, const char *key, uint64_t n) {
  aza_json_key(out, key);
  aza_json_put_uint(out, n);
}

static void yes(AzaJsonOut *out, const char *key, bool b) {
  aza_json_key(out, key);
  aza_json_put_bool(out, b);
}

static void id_field(AzaJsonOut *out, const char *key, StreamId id) {
  aza_json_key(out, key);
  write_id(out, id);
}

void stream_write_item(AzaJsonOut *out, const StreamItem *item) {
  aza_json_open(out);
  aza_json_key(out, "id");
  aza_json_put_str(out, stream_str(item->id));
  field(out, "kind", KINDS[item->kind]);
  field(out, "source", SOURCES[item->source]);
  field(out, "title", item->title);
  field(out, "subtitle", item->subtitle);
  field(out, "art", item->art);
  yes(out, "downloaded", item->downloaded);
  aza_json_close(out);
}

bool stream_read_item(AzaArena *arena, const AzaJson *json, StreamItem *item) {
  *item = (StreamItem){0};
  item->id = stream_id_str(aza_json_str(aza_json_get(json, "id")));
  uint8_t kind;
  uint8_t source;
  if (!item->id) return false;
  if (!read_name(aza_json_get(json, "kind"), KINDS, 5, &kind)) return false;
  if (!read_name(aza_json_get(json, "source"), SOURCES, 3, &source)) return false;
  item->kind = kind;
  item->source = source;
  item->title = read_text(arena, json, "title");
  item->subtitle = read_text(arena, json, "subtitle");
  item->art = read_text(arena, json, "art");
  item->downloaded = aza_json_true(aza_json_get(json, "downloaded"));
  return item->title && item->subtitle;
}

void stream_write_track(AzaJsonOut *out, const StreamTrack *track) {
  aza_json_open(out);
  aza_json_key(out, "id");
  aza_json_put_str(out, stream_str(track->id));
  field(out, "source", SOURCES[track->source]);
  field(out, "title", track->title);
  field(out, "artist", track->artist);
  id_field(out, "artist_id", track->artist_id);
  aza_json_key(out, "artists");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < track->artist_count; i++) {
    aza_json_open(out);
    aza_json_key(out, "id");
    aza_json_put_str(out, stream_str(track->artists[i].id));
    field(out, "name", track->artists[i].name);
    aza_json_close(out);
  }
  aza_json_close_list(out);
  field(out, "album", track->album);
  id_field(out, "album_id", track->album_id);
  field(out, "art", track->art);
  number(out, "duration_ms", track->duration_ms);
  number(out, "track_number", track->track_number);
  number(out, "disc_number", track->disc_number);
  yes(out, "downloaded", track->downloaded);
  field(out, "quality", track->quality);
  yes(out, "remote", track->remote);
  aza_json_close(out);
}

bool stream_read_track(AzaArena *arena, const AzaJson *json, StreamTrack *track) {
  *track = (StreamTrack){0};
  uint8_t source;
  track->id = stream_id_str(aza_json_str(aza_json_get(json, "id")));
  track->title = read_text(arena, json, "title");
  track->artist = read_text(arena, json, "artist");
  if (!track->id || !track->title || !track->artist) return false;
  if (!read_name(aza_json_get(json, "source"), SOURCES, 3, &source)) return false;
  track->source = source;
  track->artist_id = stream_id_str(aza_json_str(aza_json_get(json, "artist_id")));
  const AzaJson *artists = aza_json_get(json, "artists");
  if (aza_json_is(artists, AZA_LISTED) && artists->count) {
    StreamCredit *credits = AZA_PUTS(arena, StreamCredit, artists->count);
    AZA_EACH(artist, artists) {
      credits[track->artist_count].id = stream_id_str(aza_json_str(aza_json_get(artist, "id")));
      credits[track->artist_count++].name = read_or(arena, artist, "name");
    }
    track->artists = credits;
  }
  track->album = read_or(arena, json, "album");
  track->album_id = stream_id_str(aza_json_str(aza_json_get(json, "album_id")));
  track->art = read_text(arena, json, "art");
  track->duration_ms = read_u32(json, "duration_ms");
  track->track_number = (uint16_t)read_u32(json, "track_number");
  track->disc_number = (uint16_t)read_u32(json, "disc_number");
  track->downloaded = aza_json_true(aza_json_get(json, "downloaded"));
  track->quality = read_or(arena, json, "quality");
  track->remote = aza_json_true(aza_json_get(json, "remote"));
  return true;
}

void stream_write_release(AzaJsonOut *out, const StreamRelease *release) {
  aza_json_open(out);
  aza_json_key(out, "item");
  stream_write_item(out, &release->item);
  field(out, "kind", RELEASES[release->kind]);
  field(out, "date", release->date);
  aza_json_close(out);
}

bool stream_read_release(AzaArena *arena, const AzaJson *json, StreamRelease *release) {
  uint8_t kind;
  if (!stream_read_item(arena, aza_json_get(json, "item"), &release->item)) return false;
  if (!read_name(aza_json_get(json, "kind"), RELEASES, 4, &kind)) return false;
  release->kind = kind;
  release->date = read_or(arena, json, "date");
  return true;
}

void stream_write_artist(AzaJsonOut *out, const StreamArtist *artist) {
  aza_json_open(out);
  field(out, "biography", artist->biography);
  field(out, "header", artist->header);
  number(out, "monthly_listeners", artist->monthly_listeners);
  number(out, "followers", artist->followers);
  aza_json_key(out, "world_rank");
  if (artist->world_rank) aza_json_put_uint(out, artist->world_rank);
  else aza_json_put_null(out);
  aza_json_key(out, "top_cities");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < artist->city_count; i++) {
    aza_json_open(out);
    field(out, "city", artist->cities[i].city);
    field(out, "country", artist->cities[i].country);
    number(out, "listeners", artist->cities[i].listeners);
    aza_json_close(out);
  }
  aza_json_close_list(out);
  aza_json_close(out);
}

bool stream_read_artist(AzaArena *arena, const AzaJson *json, StreamArtist *artist) {
  if (!aza_json_is(json, AZA_OBJECT)) return false;
  *artist = (StreamArtist){
      .biography = read_text(arena, json, "biography"),
      .header = read_text(arena, json, "header"),
      .monthly_listeners = read_u64(json, "monthly_listeners"),
      .followers = read_u64(json, "followers"),
      .world_rank = read_u32(json, "world_rank"),
  };
  const AzaJson *cities = aza_json_get(json, "top_cities");
  if (!aza_json_is(cities, AZA_LISTED) || !cities->count) return true;
  StreamCity *all = AZA_PUTS(arena, StreamCity, cities->count);
  AZA_EACH(city, cities) {
    all[artist->city_count++] = (StreamCity){
        .city = read_or(arena, city, "city"),
        .country = read_or(arena, city, "country"),
        .listeners = read_u64(city, "listeners"),
    };
  }
  artist->cities = all;
  return true;
}

void stream_write_lyrics(AzaJsonOut *out, const StreamLyrics *lyrics) {
  aza_json_open(out);
  field(out, "sync", SYNCS[lyrics->sync]);
  aza_json_key(out, "lines");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < lyrics->line_count; i++) {
    const StreamLyricLine *line = &lyrics->lines[i];
    aza_json_open(out);
    aza_json_key(out, "start_ms");
    if (line->start_ms >= 0) aza_json_put_int(out, line->start_ms);
    else aza_json_put_null(out);
    field(out, "text", line->text);
    aza_json_key(out, "words");
    aza_json_open_list(out);
    for (uint32_t k = 0; k < line->word_count; k++) {
      aza_json_open(out);
      number(out, "start_ms", line->words[k].start_ms);
      field(out, "text", line->words[k].text);
      aza_json_close(out);
    }
    aza_json_close_list(out);
    aza_json_close(out);
  }
  aza_json_close_list(out);
  field(out, "source", lyrics->source);
  aza_json_close(out);
}

static void read_words(AzaArena *arena, const AzaJson *json, StreamLyricLine *line) {
  if (!aza_json_is(json, AZA_LISTED) || !json->count) return;
  StreamLyricWord *words = AZA_PUTS(arena, StreamLyricWord, json->count);
  AZA_EACH(word, json) {
    words[line->word_count].start_ms = read_u32(word, "start_ms");
    words[line->word_count++].text = read_or(arena, word, "text");
  }
  line->words = words;
}

bool stream_read_lyrics(AzaArena *arena, const AzaJson *json, StreamLyrics *lyrics) {
  *lyrics = (StreamLyrics){.state = STREAM_LYRICS_FOUND};
  uint8_t sync;
  const AzaJson *lines = aza_json_get(json, "lines");
  if (!read_name(aza_json_get(json, "sync"), SYNCS, 3, &sync) || !aza_json_is(lines, AZA_LISTED)) return false;
  lyrics->sync = sync;
  lyrics->source = read_or(arena, json, "source");
  StreamLyricLine *all = AZA_PUTS(arena, StreamLyricLine, lines->count);
  AZA_EACH(json_line, lines) {
    StreamLyricLine *line = &all[lyrics->line_count++];
    line->start_ms = aza_json_int(aza_json_get(json_line, "start_ms"), -1);
    line->text = read_or(arena, json_line, "text");
    read_words(arena, aza_json_get(json_line, "words"), line);
  }
  lyrics->lines = all;
  return true;
}
