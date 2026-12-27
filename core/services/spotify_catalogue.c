#include "spotify.h"

#include <stdlib.h>

// ---- reading what they say ---------------------------------------------------------------------------------------------

static bool read_gid(const StreamProto *p, uint8_t gid[static 16]) {
  if (p->bytes.length != 16) return false;
  memcpy(gid, p->bytes.at, 16);
  return true;
}

// A message whose first field is an id, as an album or episode is where it's only mentioned.
static bool gid_in(AzaStr message, uint8_t gid[static 16]) {
  bool found = false;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1)) found = read_gid(&p, gid);
  }
  return found && !p.broken;
}

typedef struct {
  int32_t year;
  int32_t month;
  int32_t day;
  int64_t ms;  // Unix
} Date;

// Some have a year only, or a year and a month: the first of it then.
static bool read_date(AzaStr message, Date *date) {
  int32_t hour = 0;
  int32_t minute = 0;
  int64_t days;
  *date = (Date){.month = 1, .day = 1};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    int32_t n = stream_proto_signed(&p);
    if (p.tag == STREAM_NUMBER(1)) date->year = n;
    if (p.tag == STREAM_NUMBER(2)) date->month = n;
    if (p.tag == STREAM_NUMBER(3)) date->day = n;
    if (p.tag == STREAM_NUMBER(4)) hour = n;
    if (p.tag == STREAM_NUMBER(5)) minute = n;
  }
  if (p.broken || hour < 0 || hour > 23 || minute < 0 || minute > 59 || !stream_day(date->year, date->month, date->day, &days)) return false;
  date->ms = ((days * 24 + hour) * 60 + minute) * 60000;
  return true;
}

// The widest picture of a group, by its address.
static const char *read_art(AzaArena *arena, AzaStr group) {
  AzaStr best = AZA_NONE;
  int32_t widest = INT32_MIN;
  StreamProto p = stream_proto(group);
  while (stream_proto_next(&p)) {
    if (p.tag != STREAM_BYTES(1)) continue;
    AzaStr file = AZA_STR("");
    int32_t width = 0;
    StreamProto in = stream_proto(p.bytes);
    while (stream_proto_next(&in)) {
      if (in.tag == STREAM_BYTES(1)) file = in.bytes;
      if (in.tag == STREAM_NUMBER(3)) width = stream_proto_signed(&in);
    }
    if (in.broken || width < widest) continue;
    best = file;
    widest = width;
  }
  if (!best.at) return NULL;
  StreamFileId id = stream_file_id(best);
  AzaBuf url = {0};
  aza_add_text(&url, "https://i.scdn.co/image/");
  aza_add_hex(&url, aza_bytes(id.bytes, sizeof id.bytes));
  const char *text = aza_put_text(arena, aza_all(&url));
  aza_free(&url);
  return text;
}

static StreamId id_of(StreamUriKind kind, const uint8_t gid[static 16]) {
  StreamUri uri = {.kind = kind};
  memcpy(uri.id, gid, sizeof uri.id);
  char text[64];
  stream_uri_text(&uri, text);
  return stream_id(text);
}

static void read_album(AzaArena *arena, AzaStr message, StreamStreamed *row) {
  uint8_t gid[16];
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1) && read_gid(&p, gid)) row->album_id = id_of(STREAM_URI_ALBUM, gid);
    if (p.tag == STREAM_BYTES(2)) row->album = stream_proto_text(arena, &p);
    if (p.tag == STREAM_BYTES(17)) row->art = read_art(arena, p.bytes);
  }
}

static StreamCredit read_credit(AzaArena *arena, AzaStr message) {
  StreamCredit credit = {.name = ""};
  uint8_t gid[16];
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1) && read_gid(&p, gid)) credit.id = id_of(STREAM_URI_ARTIST, gid);
    if (p.tag == STREAM_BYTES(2)) credit.name = stream_proto_text(arena, &p);
  }
  return credit;
}

static const char *read_isrc(AzaArena *arena, AzaStr message) {
  AzaStr kind = AZA_STR("");
  AzaStr id = AZA_STR("");
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1)) kind = p.bytes;
    if (p.tag == STREAM_BYTES(2)) id = p.bytes;
  }
  bool good = !p.broken && aza_same(kind, AZA_STR("isrc")) && aza_is_utf8(id);
  return good ? stream_upper(arena, id) : NULL;
}

static uint32_t not_below_0(int32_t n) {
  return n > 0 ? (uint32_t)n : 0;
}

bool stream_track_read(AzaArena *arena, AzaStr message, StreamStreamed *row) {
  *row = (StreamStreamed){.title = "", .artist = "", .album = ""};
  uint8_t gid[16];
  AZA_LIST(StreamCredit) credits = {0};
  AzaBuf artist = {0};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    switch (p.tag) {
      case STREAM_BYTES(1):
        if (read_gid(&p, gid)) row->id = id_of(STREAM_URI_TRACK, gid);
        break;
      case STREAM_BYTES(2): row->title = stream_proto_text(arena, &p); break;
      case STREAM_BYTES(3): read_album(arena, p.bytes, row); break;
      case STREAM_BYTES(4): AZA_PUSH(&credits, read_credit(arena, p.bytes)); break;
      case STREAM_NUMBER(5): row->track_number = not_below_0(stream_proto_signed(&p)); break;
      case STREAM_NUMBER(6): row->disc_number = not_below_0(stream_proto_signed(&p)); break;
      case STREAM_NUMBER(7): row->duration_ms = not_below_0(stream_proto_signed(&p)); break;
      case STREAM_BYTES(10):
        if (!row->isrc) row->isrc = read_isrc(arena, p.bytes);
        break;
      default: break;
    }
  }
  StreamCredit *kept = AZA_PUTS(arena, StreamCredit, credits.count);
  for (size_t i = 0; i < credits.count; i++) {
    if (i) aza_add_text(&artist, ", ");
    aza_add_text(&artist, credits.items[i].name);
    if (credits.items[i].id) kept[row->artist_count++] = credits.items[i];
  }
  row->artist = aza_put_text(arena, aza_all(&artist));
  row->artist_id = credits.count ? credits.items[0].id : 0;
  row->artists = row->artist_count ? kept : NULL;
  free(credits.items);
  aza_free(&artist);
  return !p.broken && row->id;
}

// ---- what of a song can be played, and whether it may be here ----------------------------------------------------------------

static void read_file(AzaStr message, StreamPlayable *item) {
  AzaStr id = AZA_STR("");
  int64_t format = -1;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1)) id = p.bytes;
    if (p.tag == STREAM_NUMBER(2)) format = stream_proto_int(&p);
  }
  // What Spotify's own list of formats has besides these: they count as files, and nothing here plays them.
  bool known = (format >= 0 && format <= 9) || format == 16 || (format >= 18 && format <= 20) || format == 22;
  if (p.broken || !known) return;
  item->file_count++;
  if (format >= STREAM_FORMATS) return;
  item->has[format] = true;
  item->files[format] = stream_file_id(id);
}

static bool has_country(AzaStr countries, const char *country) {
  if (strlen(country) != 2) return false;
  for (size_t i = 0; i + 2 <= countries.length; i += 2) {
    if (memcmp(countries.at + i, country, 2) == 0) return true;
  }
  return false;
}

// Whether it says anything about this customer; if so, whether they may.
static bool read_restriction(AzaStr message, const StreamCustomer *who, bool *may) {
  bool theirs = false;
  AzaStr only = AZA_NONE;
  AzaStr except = AZA_NONE;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(5) && aza_same(p.bytes, aza_str(who->catalogue))) theirs = true;
    if (p.tag != STREAM_BYTES(2) && p.tag != STREAM_BYTES(3)) continue;
    only = p.tag == STREAM_BYTES(2) ? p.bytes : AZA_NONE;
    except = p.tag == STREAM_BYTES(3) ? p.bytes : AZA_NONE;
  }
  if (!theirs || (!only.at && !except.at)) return false;
  *may = only.at ? has_country(only, who->country) : !has_country(except, who->country);
  return true;
}

static bool out_already(AzaStr availability, int64_t now) {
  AzaStr start = AZA_STR("");
  StreamProto p = stream_proto(availability);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(2)) start = p.bytes;
  }
  Date date;
  return !p.broken && read_date(start, &date) && now >= date.ms;
}

bool stream_playable_read(AzaArena *arena, StreamUriKind kind, AzaStr message, const StreamCustomer *who, StreamPlayable *item) {
  bool song = kind == STREAM_URI_TRACK;
  uint32_t files = 12;
  uint32_t explicit_field = song ? 9 : 70;
  uint32_t restrictions = song ? 11 : 75;
  uint32_t availabilities = song ? 19 : 82;
  *item = (StreamPlayable){0};
  bool has_gid = false;
  bool restricted = false;
  bool may = true;
  size_t dates = 0;
  bool out = false;
  bool too_early = false;
  AZA_LIST(StreamUri) others = {0};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1)) has_gid = read_gid(&p, item->gid);
    if (p.tag == STREAM_NUMBER(7)) item->duration = stream_proto_signed(&p);
    if (p.tag == STREAM_NUMBER(explicit_field)) item->explicit_words = p.number != 0;
    if (p.tag == STREAM_BYTES(files)) read_file(p.bytes, item);
    // The first that is about them decides.
    if (p.tag == STREAM_BYTES(restrictions) && !restricted) restricted = read_restriction(p.bytes, who, &may);
    if (p.tag == STREAM_BYTES(availabilities)) {
      dates++;
      out = out || out_already(p.bytes, who->now);
    }
    if (song && p.tag == STREAM_NUMBER(17)) too_early = who->now < (int64_t)p.number;
    StreamUri other;
    if (song && p.tag == STREAM_BYTES(13) && gid_in(p.bytes, other.id)) AZA_PUSH(&others, other);
  }
  item->available = may && !too_early && (dates == 0 || out);
  item->others = aza_put(arena, aza_times(others.count, 16));
  for (size_t i = 0; i < others.count; i++) memcpy(item->others[i], others.items[i].id, 16);
  item->other_count = others.count;
  free(others.items);
  return !p.broken && has_gid;
}

// ---- podcasts and playlists ------------------------------------------------------------------------------------------------------

bool stream_show_read(AzaArena *arena, AzaStr message, StreamShowRead *show) {
  *show = (StreamShowRead){.name = "", .description = "", .publisher = ""};
  uint8_t gid[16];
  bool has_gid = false;
  AZA_LIST(StreamUri) episodes = {0};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    StreamUri episode;
    if (p.tag == STREAM_BYTES(1)) has_gid = read_gid(&p, gid);
    if (p.tag == STREAM_BYTES(2)) show->name = stream_proto_text(arena, &p);
    if (p.tag == STREAM_BYTES(64)) show->description = stream_proto_text(arena, &p);
    if (p.tag == STREAM_BYTES(66)) show->publisher = stream_proto_text(arena, &p);
    if (p.tag == STREAM_BYTES(69)) show->art = read_art(arena, p.bytes);
    if (p.tag == STREAM_BYTES(70) && gid_in(p.bytes, episode.id)) AZA_PUSH(&episodes, episode);
  }
  show->episodes = aza_put(arena, aza_times(episodes.count, 16));
  for (size_t i = 0; i < episodes.count; i++) memcpy(show->episodes[i], episodes.items[i].id, 16);
  show->episode_count = episodes.count;
  free(episodes.items);
  return !p.broken && has_gid;
}

bool stream_episode_read(AzaArena *arena, AzaStr message, StreamEpisodeRow *row, int64_t *published) {
  *row = (StreamEpisodeRow){.row = {.title = "", .artist = "", .album = ""}, .released = "", .description = ""};
  uint8_t gid[16];
  AzaStr date = AZA_STR("");
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(1) && read_gid(&p, gid)) row->row.id = id_of(STREAM_URI_EPISODE, gid);
    if (p.tag == STREAM_BYTES(2)) row->row.title = stream_proto_text(arena, &p);
    if (p.tag == STREAM_NUMBER(7)) row->row.duration_ms = not_below_0(stream_proto_signed(&p));
    if (p.tag == STREAM_BYTES(64)) row->description = stream_proto_text(arena, &p);
    if (p.tag == STREAM_BYTES(66)) date = p.bytes;
    if (p.tag == STREAM_BYTES(68)) row->row.art = read_art(arena, p.bytes);
  }
  Date day;
  if (p.broken || !row->row.id || !read_date(date, &day)) return false;
  row->released = aza_put_format(arena, "%04d-%02d-%02d", day.year, day.month, day.day).at;
  *published = day.ms;
  return true;
}

static void read_items(AzaStr message, StreamUris *items) {
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag != STREAM_BYTES(3)) continue;
    AzaStr text = AZA_NONE;
    StreamProto in = stream_proto(p.bytes);
    while (stream_proto_next(&in)) {
      if (in.tag == STREAM_BYTES(1)) text = in.bytes;
    }
    StreamUri uri;
    if (stream_uri_read(text, &uri)) AZA_PUSH(items, uri);
  }
}

bool stream_playlist_read(AzaArena *arena, AzaStr message, const char **name, StreamUris *items) {
  *name = "";
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(5)) read_items(p.bytes, items);
    if (p.tag != STREAM_BYTES(3)) continue;
    StreamProto in = stream_proto(p.bytes);
    while (stream_proto_next(&in)) {
      if (in.tag == STREAM_BYTES(1)) *name = stream_proto_text(arena, &in);
    }
  }
  return !p.broken;
}

// ---- asking ------------------------------------------------------------------------------------------------------------------------

static bool last_in(AzaStr message, uint32_t field, AzaStr *found) {
  *found = AZA_NONE;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(field)) *found = p.bytes;
  }
  return !p.broken && found->at;
}

bool stream_metadata_read(AzaStr response, AzaStr *message) {
  AzaStr kind;
  AzaStr entity;
  AzaStr any;
  if (!last_in(response, 2, &kind) || !last_in(kind, 3, &entity) || !last_in(entity, 3, &any)) return false;
  // One without any fields leaves no value.
  if (!last_in(any, 2, message)) *message = AZA_STR("");
  return true;
}

bool stream_metadata(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uri, AzaStr *message, AzaCancel *cancel, AzaError *error) {
  static const uint8_t EXTENSIONS[] = {[STREAM_URI_ARTIST] = 8, [STREAM_URI_ALBUM] = 9, [STREAM_URI_TRACK] = 10, [STREAM_URI_SHOW] = 11, [STREAM_URI_EPISODE] = 12, [STREAM_URI_PLAYLIST] = 0};
  uint8_t extension = EXTENSIONS[uri->kind];
  if (!extension) return aza_fail(error, AZA_FAILED, "Spotify can't describe this");
  char text[64];
  stream_uri_text(uri, text);
  AzaBuf query = {0};
  stream_put_number(&query, 1, extension);
  AzaBuf entity = {0};
  stream_put_bytes(&entity, 1, aza_str(text));
  stream_put_message(&entity, 2, &query);
  AzaBuf request = {0};
  stream_put_message(&request, 2, &entity);
  AzaStr answer;
  bool good = stream_spotify_api(spotify, arena, STREAM_AS_PROTO, "/extended-metadata/v0/extended-metadata", aza_all(&request), &answer, cancel, error);
  aza_free(&request);
  return good && (stream_metadata_read(answer, message) || aza_fail(error, AZA_MALFORMED, "Spotify didn't describe this"));
}

bool stream_spotify_playable(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uri, StreamPlayable *item, AzaCancel *cancel, AzaError *error) {
  if (uri->kind != STREAM_URI_TRACK && uri->kind != STREAM_URI_EPISODE) return aza_fail(error, AZA_FAILED, "this can't be played");
  AzaStr message;
  if (!stream_metadata(spotify, arena, uri, &message, cancel, error)) return false;
  char country[sizeof spotify->country];
  char catalogue[sizeof spotify->catalogue];
  pthread_mutex_lock(&spotify->lock);
  memcpy(country, spotify->country, sizeof country);
  memcpy(catalogue, spotify->catalogue, sizeof catalogue);
  bool filters = spotify->filters_explicit;
  pthread_mutex_unlock(&spotify->lock);
  StreamCustomer who = {.country = country, .catalogue = catalogue, .now = aza_now_ms()};
  if (!stream_playable_read(arena, uri->kind, message, &who, item)) return aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
  if (item->duration <= 0) return aza_fail(error, AZA_FAILED, "Item has invalid duration: %d", item->duration);
  if (item->explicit_words && filters) return aza_fail(error, AZA_FAILED, "Explicit content filtered");
  // The key goes by the id it was asked with.
  memcpy(item->gid, uri->id, sizeof item->gid);
  return true;
}

// Each found into an arena of its own, as they come at the same time.
typedef struct {
  StreamSpotify *spotify;
  const StreamUri *uris;
  AzaCancel *cancel;
  AzaArena *arenas;
  AzaStr *messages;  // none for one that couldn't be found
} Found;

static void find_one(void *context, size_t place) {
  Found *found = context;
  if (aza_cancelled(found->cancel)) return;
  AzaStr message;
  if (stream_metadata(found->spotify, &found->arenas[place], &found->uris[place], &message, found->cancel, NULL)) found->messages[place] = message;
}

static Found find_all(StreamSpotify *spotify, const StreamUri *uris, size_t count, AzaCancel *cancel) {
  Found found = {.spotify = spotify, .uris = uris, .cancel = cancel};
  found.arenas = AZA_ARRAY(AzaArena, count);
  found.messages = AZA_ARRAY(AzaStr, count);
  stream_each(count, 16, find_one, &found);
  return found;
}

static void let_go(Found *found, size_t count) {
  for (size_t i = 0; i < count; i++) aza_arena_free(&found->arenas[i]);
  free(found->arenas);
  free(found->messages);
}

void stream_spotify_songs(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uris, size_t count, StreamStreamedList *songs, AzaCancel *cancel) {
  Found found = find_all(spotify, uris, count, cancel);
  *songs = (StreamStreamedList){0};
  for (size_t i = 0; i < count; i++) {
    StreamStreamed row;
    if (found.messages[i].at && stream_track_read(arena, found.messages[i], &row)) AZA_PUSH(songs, row);
  }
  let_go(&found, count);
  STREAM_KEEP(arena, songs);
}

typedef struct {
  StreamEpisodeRow row;
  int64_t published;
} Published;

static int newest_first(const void *a, const void *b) {
  int64_t x = ((const Published *)a)->published;
  int64_t y = ((const Published *)b)->published;
  return (x < y) - (x > y);
}

static void read_episodes(StreamSpotify *spotify, AzaArena *arena, const StreamShowRead *read, StreamShow *show, AzaCancel *cancel) {
  enum { ASKED = 200, SHOWN = 50 };
  size_t count = read->episode_count < ASKED ? read->episode_count : ASKED;
  StreamUri *uris = AZA_ARRAY(StreamUri, count);
  for (size_t i = 0; i < count; i++) {
    uris[i].kind = STREAM_URI_EPISODE;
    memcpy(uris[i].id, read->episodes[i], 16);
  }
  Found found = find_all(spotify, uris, count, cancel);
  AZA_LIST(Published) all = {0};
  for (size_t i = 0; i < count; i++) {
    Published one;
    if (found.messages[i].at && stream_episode_read(arena, found.messages[i], &one.row, &one.published)) AZA_PUSH(&all, one);
  }
  let_go(&found, count);
  free(uris);
  if (all.count) mergesort(all.items, all.count, sizeof *all.items, newest_first);
  for (size_t i = 0; i < all.count && i < SHOWN; i++) {
    StreamEpisodeRow row = all.items[i].row;
    row.row.artist = show->item.title;
    row.row.album = show->item.title;
    row.row.album_id = show->item.id;
    if (!row.row.art) row.row.art = show->item.art;
    AZA_PUSH(&show->episodes, row);
  }
  free(all.items);
  STREAM_KEEP(arena, &show->episodes);
}

static bool not_wanted(AzaCancel *cancel, AzaError *error) {
  return aza_cancelled(cancel) && !aza_fail(error, AZA_CANCELLED, "cancelled");
}

bool stream_spotify_show(StreamSpotify *spotify, AzaArena *arena, StreamId id, StreamShow *show, AzaCancel *cancel, AzaError *error) {
  *show = (StreamShow){0};
  StreamUri uri;
  if (!stream_uri_read(stream_str(id), &uri) || uri.kind != STREAM_URI_SHOW) return aza_fail(error, AZA_FAILED, "not a podcast of Spotify's");
  AzaStr message;
  StreamShowRead read;
  if (!stream_metadata(spotify, arena, &uri, &message, cancel, error)) return false;
  if (!stream_show_read(arena, message, &read)) return aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
  show->item = (StreamItem){.id = id, .kind = STREAM_SHOW, .source = STREAM_SPOTIFY, .title = read.name, .subtitle = read.publisher, .art = read.art};
  show->description = read.description;
  read_episodes(spotify, arena, &read, show, cancel);
  return !not_wanted(cancel, error);
}

static size_t only_songs(StreamUris *uris, size_t most) {
  size_t count = 0;
  for (size_t i = 0; i < uris->count && count < most; i++) {
    if (uris->items[i].kind == STREAM_URI_TRACK) uris->items[count++] = uris->items[i];
  }
  return count;
}

bool stream_spotify_playlist(StreamSpotify *spotify, AzaArena *arena, StreamId id, const char **name, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  enum { MOST = 300 };
  *songs = (StreamStreamedList){0};
  StreamUri uri;
  if (!stream_uri_read(stream_str(id), &uri) || uri.kind != STREAM_URI_PLAYLIST) return aza_fail(error, AZA_FAILED, "not a playlist of Spotify's");
  char text[23];
  stream_to_base62(uri.id, text);
  AzaStr path = aza_put_format(arena, "/playlist/v2/playlist/%s", text);
  AzaStr message;
  if (!stream_spotify_api(spotify, arena, STREAM_PLAIN, path.at, AZA_NONE, &message, cancel, error)) return false;
  StreamUris uris = {0};
  bool good = stream_playlist_read(arena, message, name, &uris);
  if (good) stream_spotify_songs(spotify, arena, uris.items, only_songs(&uris, MOST), songs, cancel);
  free(uris.items);
  if (!good) return aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
  return !not_wanted(cancel, error);
}

// ---- what follows on --------------------------------------------------------------------------------------------------------------------

typedef AZA_LIST(StreamId) Ids;

static const AzaJson *either(const AzaJson *v, const char *name, const char *other) {
  const AzaJson *found = aza_json_get(v, name);
  return found ? found : aza_json_get(v, other);
}

static void songs_of_page(const AzaJson *page, Ids *ids) {
  const AzaJson *tracks = aza_json_get(page, "tracks");
  if (!aza_json_is(tracks, AZA_LISTED)) return;
  AZA_EACH(track, tracks) {
    // One without an id is still one: a page that has any isn't a link to them.
    AZA_PUSH(ids, stream_json_id(aza_json_get(track, "uri")));
  }
}

// A page can come as only a link to its songs.
static void follow_link(StreamSpotify *spotify, AzaArena *arena, const AzaJson *page, Ids *ids, AzaCancel *cancel) {
  AzaStr link = aza_json_str(either(page, "pageUrl", "page_url"));
  if (!link.length) return;
  AzaStr root = AZA_STR("hm://context-resolve/v1/");
  while (aza_starts(link, root)) link = aza_from(link, root.length);
  AzaStr path = aza_put_format(arena, "/context-resolve/v1/%.*s", AZA_ARG(link));
  AzaStr answer;
  if (!stream_spotify_api(spotify, arena, STREAM_UNSALTED, path.at, AZA_NONE, &answer, cancel, NULL)) return;
  const AzaJson *pages = aza_json_get(aza_json_read(arena, answer, NULL), "pages");
  if (!aza_json_is(pages, AZA_LISTED)) return;
  AZA_EACH(one, pages) songs_of_page(one, ids);
}

static bool among(const StreamId *ids, size_t count, StreamId id) {
  for (size_t i = 0; i < count; i++) {
    if (ids[i] == id) return true;
  }
  return false;
}

bool stream_spotify_follow_on(StreamSpotify *spotify, AzaArena *arena, StreamId context, const StreamId *recent, size_t count, StreamStreamedList *songs, AzaCancel *cancel,
                              AzaError *error) {
  enum { SONGS = 25 };
  *songs = (StreamStreamedList){0};
  AzaBuf request = {0};
  stream_put_bytes(&request, 1, stream_str(context));
  for (size_t i = 0; i < count; i++) stream_put_bytes(&request, 2, stream_str(recent[i]));
  AzaStr answer;
  bool good = stream_spotify_api(spotify, arena, STREAM_AS_PROTO_UNSALTED, "/context-resolve/v1/autoplay", aza_all(&request), &answer, cancel, error);
  aza_free(&request);
  if (!good) return false;
  if (!answer.length) return aza_fail(error, AZA_MALFORMED, "expected data but received none");
  const AzaJson *v = aza_json_read(arena, answer, error);
  if (!v) return false;
  const AzaJson *pages = aza_json_get(v, "pages");
  StreamUris uris = {0};
  StreamId last = 0;
  size_t found = 0;
  if (aza_json_is(pages, AZA_LISTED)) {
    AZA_EACH(page, pages) {
      Ids ids = {0};
      songs_of_page(page, &ids);
      if (!ids.count) follow_link(spotify, arena, page, &ids, cancel);
      for (size_t i = 0; i < ids.count; i++) {
        StreamId id = ids.items[i];
        StreamUri uri;
        if (!aza_starts(stream_str(id), AZA_STR("spotify:track:")) || among(recent, count, id)) continue;
        found++;
        if (id != last && uris.count < SONGS && stream_uri_read(stream_str(id), &uri)) AZA_PUSH(&uris, uri);
        last = id;
      }
      free(ids.items);
      if (found >= SONGS) break;
    }
  }
  stream_spotify_songs(spotify, arena, uris.items, uris.count, songs, cancel);
  free(uris.items);
  return !not_wanted(cancel, error);
}
