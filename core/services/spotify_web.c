#include "spotify_signin.h"

#include <stdatomic.h>
#include <stdlib.h>

struct StreamWeb {
  _Atomic uint32_t holds;
  AzaHttp *http;
  char *accounts;
  char *api;
  char *client;
  StreamTurn *turn;  // of the tokens
  StreamTokens tokens;
  void (*keep)(void *context, AzaStr tokens);
  void *context;
};

StreamWeb *stream_web_new(AzaHttp *http, const StreamSpotifyPlaces *places, const char *client, AzaStr tokens, void (*keep)(void *context, AzaStr tokens), void *context) {
  StreamWeb *web = AZA_NEW(StreamWeb);
  web->holds = 1;
  web->http = http;
  web->accounts = aza_text(aza_str(places->accounts));
  web->api = aza_text(aza_str(places->api));
  web->client = aza_text(aza_str(client));
  web->turn = stream_turn_new();
  stream_tokens_read(tokens, &web->tokens);
  web->keep = keep;
  web->context = context;
  return web;
}

StreamWeb *stream_web_hold(StreamWeb *web) {
  if (web) atomic_fetch_add(&web->holds, 1);
  return web;
}

void stream_web_drop(StreamWeb *web) {
  if (!web || atomic_fetch_sub(&web->holds, 1) != 1) return;
  aza_signal_free(web->turn);
  stream_tokens_free(&web->tokens);
  free(web->accounts);
  free(web->api);
  free(web->client);
  free(web);
}

// `refused`: the token that was just turned away, or NULL.
static const char *token_of(StreamWeb *web, AzaArena *arena, const char *refused, AzaCancel *cancel, AzaError *error) {
  if (!stream_turn_take(web->turn, cancel, error)) return NULL;
  if (refused && web->tokens.access && strcmp(refused, web->tokens.access) == 0) web->tokens.expires_at = 0;
  bool good = stream_tokens_fresh(&web->tokens);
  if (!good) {
    StreamSpotifyPlaces places = {.accounts = web->accounts, .api = web->api};
    good = stream_tokens_renew(web->http, &places, web->client, &web->tokens, cancel, error);
    if (good && web->keep) {
      AzaBuf json = {0};
      stream_tokens_write(&json, &web->tokens);
      web->keep(web->context, aza_all(&json));
      aza_free(&json);
    }
  }
  const char *token = good ? aza_put_text(arena, aza_str(web->tokens.access)) : NULL;
  stream_turn_give(web->turn);
  return token;
}

static uint32_t wait_after(const AzaAnswer *answer) {
  uint64_t seconds;
  const char *after = aza_header(answer, "retry-after");
  if (!after || !aza_uint(aza_str(after), &seconds)) seconds = 2;
  return (uint32_t)(seconds < 10 ? seconds : 10) * 1000;
}

static bool refused(int status, size_t bytes, AzaError *error) {
  aza_log("Spotify refused a request (%d, %zu bytes)", status, bytes);
  if (error && error->problem == AZA_OK) error->status = status;
  // Said to people, so in their words.
  if (status == 404) return aza_fail(error, AZA_REFUSED, "Spotify doesn't have this anymore");
  if (status == 403) return aza_fail(error, AZA_REFUSED, "Spotify won't share this with the app");
  return aza_fail(error, AZA_REFUSED, "Spotify couldn't answer (%d)", status);
}

const AzaJson *stream_web_send(StreamWeb *web, AzaArena *arena, const char *method, const char *path, AzaStr body, AzaCancel *cancel, AzaError *error) {
  enum { TRIES = 3 };
  const char *url = stream_url_at(arena, web->api, path);
  bool reads = strcmp(method, "GET") == 0;
  const char *turned_away = NULL;
  for (int attempt = 0;; attempt++) {
    const char *token = token_of(web, arena, turned_away, cancel, error);
    if (!token) return NULL;
    AzaHeader headers[] = {{"Authorization", aza_put_format(arena, "Bearer %s", token).at}, {"Content-Type", "application/json"}};
    AzaAsk ask = {.method = method, .url = url, .headers = headers, .header_count = body.at ? 2 : 1, .body = body.at || reads ? body : AZA_STR(""), .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
    AzaAnswer answer;
    if (!aza_http(web->http, &ask, &answer, error)) {
      aza_answer_free(&answer);
      return NULL;
    }
    int status = answer.status;
    if (status == 429 && attempt < TRIES - 1) {
      uint32_t wait = wait_after(&answer);
      aza_answer_free(&answer);
      if (aza_sleep(cancel, wait)) continue;
      aza_fail(error, AZA_CANCELLED, "cancelled");
      return NULL;
    }
    if (status == 401 && attempt == 0) {
      turned_away = token;
      aza_answer_free(&answer);
      continue;
    }
    const AzaJson *v = NULL;
    if (status >= 200 && status < 300) v = stream_json_answer(arena, aza_all(&answer.body), error);
    else refused(status, answer.body.length, error);
    aza_answer_free(&answer);
    return v;
  }
}

const AzaJson *stream_web_get(StreamWeb *web, AzaArena *arena, const char *path, AzaCancel *cancel, AzaError *error) {
  return stream_web_send(web, arena, "GET", path, AZA_NONE, cancel, error);
}

bool stream_web_upto(StreamWeb *web, AzaArena *arena, const char *path, size_t most, StreamJsonList *items, AzaCancel *cancel, AzaError *error) {
  enum { MOST_PAGES = 1 << 10 };
  *items = (StreamJsonList){0};
  bool good = true;
  for (int pages = 0; path && items->count < most && pages < MOST_PAGES; pages++) {
    const AzaJson *page = stream_web_get(web, arena, path, cancel, error);
    if (!page) {
      good = false;
      items->count = 0;
      break;
    }
    // Some come in an object with their name: {"artists": {"items": …}}.
    if (!aza_json_get(page, "items") && page->kind == AZA_OBJECT && page->first) page = page->first;
    const AzaJson *list = aza_json_get(page, "items");
    if (aza_json_is(list, AZA_LISTED)) {
      AZA_EACH(item, list) AZA_PUSH(items, item);
    }
    path = aza_json_str(aza_json_get(page, "next")).at;
  }
  STREAM_KEEP(arena, items);
  return good;
}

bool stream_web_all(StreamWeb *web, AzaArena *arena, const char *path, StreamJsonList *items, AzaCancel *cancel, AzaError *error) {
  return stream_web_upto(web, arena, path, STREAM_ALL, items, cancel, error);
}

// ---- what its answers say ----------------------------------------------------------------------------------------------------------

// The one nearest 640 pixels: big enough for Now Playing, small enough to stay light.
const char *stream_web_image(AzaArena *arena, const AzaJson *v) {
  const AzaJson *images = aza_json_get(v, "images");
  if (!aza_json_is(images, AZA_LISTED)) return NULL;
  AzaStr best = AZA_NONE;
  int64_t least = INT64_MAX;
  AZA_EACH(image, images) {
    AzaStr url = aza_json_str(aza_json_get(image, "url"));
    int64_t off = llabs((int64_t)(stream_json_uint(aza_json_get(image, "width"), 640) & INT64_MAX) - 640);
    if (!url.at || off >= least) continue;
    best = url;
    least = off;
  }
  return aza_put_text(arena, best);
}

static const StreamCredit *credits(AzaArena *arena, const AzaJson *artists, uint32_t *count) {
  *count = 0;
  if (!aza_json_is(artists, AZA_LISTED) || !artists->count) return NULL;
  StreamCredit *all = AZA_PUTS(arena, StreamCredit, artists->count);
  AZA_EACH(artist, artists) {
    StreamId id = stream_json_id(aza_json_get(artist, "uri"));
    const char *name = stream_json_maybe(arena, aza_json_get(artist, "name"));
    if (id && name) all[(*count)++] = (StreamCredit){id, name};
  }
  return *count ? all : NULL;
}

bool stream_web_track(AzaArena *arena, const AzaJson *v, const AzaJson *album, StreamStreamed *row) {
  *row = (StreamStreamed){0};
  AzaStr id = aza_json_str(aza_json_get(v, "uri"));
  if (!aza_starts(id, AZA_STR("spotify:track:"))) return false;
  const AzaJson *its = aza_json_get(v, "album");
  if (aza_json_is(its, AZA_OBJECT)) album = its;
  const AzaJson *artists = aza_json_get(v, "artists");
  AzaStr isrc = aza_json_str_at(v, "external_ids.isrc");
  row->id = stream_id_str(id);
  row->title = stream_json_text(arena, aza_json_get(v, "name"));
  row->artist = stream_joined(arena, artists, "name");
  row->artist_id = stream_json_id(aza_json_get(aza_json_at(artists, 0), "uri"));
  row->artists = credits(arena, artists, &row->artist_count);
  row->album = stream_json_text(arena, aza_json_get(album, "name"));
  row->album_id = stream_json_id(aza_json_get(album, "uri"));
  row->art = stream_web_image(arena, album);
  row->duration_ms = (uint32_t)stream_json_uint(aza_json_get(v, "duration_ms"), 0);
  row->track_number = (uint32_t)stream_json_uint(aza_json_get(v, "track_number"), 0);
  row->disc_number = (uint32_t)stream_json_uint(aza_json_get(v, "disc_number"), 1);
  row->isrc = isrc.length ? stream_upper(arena, isrc) : NULL;
  return true;
}

static bool item_of(AzaArena *arena, const AzaJson *v, StreamKind kind, const char *subtitle, StreamItem *item) {
  *item = (StreamItem){0};
  AzaStr id = aza_json_str(aza_json_get(v, "uri"));
  if (!id.at) return false;
  item->id = stream_id_str(id);
  item->kind = kind;
  item->source = STREAM_SPOTIFY;
  item->title = stream_json_text(arena, aza_json_get(v, "name"));
  item->subtitle = subtitle;
  item->art = stream_web_image(arena, v);
  return true;
}

bool stream_web_album(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  return item_of(arena, v, STREAM_ALBUM, stream_joined(arena, aza_json_get(v, "artists"), "name"), item);
}

bool stream_web_artist(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  return item_of(arena, v, STREAM_ARTIST, "Artist", item);
}

bool stream_web_playlist(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  return item_of(arena, v, STREAM_PLAYLIST, stream_json_text(arena, aza_json_path(v, "owner.display_name")), item);
}

bool stream_web_show(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  return item_of(arena, v, STREAM_SHOW, stream_json_text(arena, aza_json_get(v, "publisher")), item);
}

// As a song of its show, so that it plays, queues and goes in History like one, with what only episodes have.
bool stream_web_episode(AzaArena *arena, const AzaJson *v, const StreamItem *show, StreamEpisodeRow *row) {
  *row = (StreamEpisodeRow){0};
  AzaStr id = aza_json_str(aza_json_get(v, "uri"));
  if (!aza_starts(id, AZA_STR("spotify:episode:"))) return false;
  row->row.id = stream_id_str(id);
  row->row.title = stream_json_text(arena, aza_json_get(v, "name"));
  row->row.artist = show->title;
  row->row.album = show->title;
  row->row.album_id = show->id;
  row->row.art = stream_web_image(arena, v);
  if (!row->row.art) row->row.art = show->art;
  row->row.duration_ms = (uint32_t)stream_json_uint(aza_json_get(v, "duration_ms"), 0);
  row->released = stream_json_text(arena, aza_json_get(v, "release_date"));
  row->description = stream_json_text(arena, aza_json_get(v, "description"));
  const AzaJson *left = aza_json_get(v, "resume_point");
  row->has_left = aza_json_is(left, AZA_OBJECT);
  row->left_ms = (uint32_t)stream_json_uint(aza_json_get(left, "resume_position_ms"), 0);
  row->played = aza_json_true(aza_json_get(left, "fully_played"));
  return true;
}

uint32_t stream_web_year(const AzaJson *v) {
  AzaStr date = aza_json_str(aza_json_get(v, "release_date"));
  uint64_t year;
  return date.length >= 4 && aza_uint(aza_upto(date, 4), &year) ? (uint32_t)year : 0;
}

const char *stream_release_subtitle(AzaArena *arena, const char *date, StreamReleaseKind kind) {
  static const char *const NAMES[] = {[STREAM_RELEASE_SINGLE] = "Single", [STREAM_RELEASE_EP] = "EP", [STREAM_RELEASE_COMPILATION] = "Compilation"};
  AzaStr year = aza_upto(aza_str(date), 4);
  if (year.length < 4 || !aza_is_utf8(year)) year = AZA_STR("");
  if (kind == STREAM_RELEASE_ALBUM) return aza_put_text(arena, year);
  if (!year.length) return NAMES[kind];
  return aza_put_format(arena, "%.*s · %s", AZA_ARG(year), NAMES[kind]).at;
}

// Spotify calls EPs singles there; by its own rule a "single" of four songs or more is one.
bool stream_web_release(AzaArena *arena, const AzaJson *v, StreamRelease *release) {
  *release = (StreamRelease){0};
  AzaStr kind = aza_json_str(aza_json_get(v, "album_group"));
  if (!kind.at) kind = aza_json_str(aza_json_get(v, "album_type"));
  if (aza_same(kind, AZA_STR("single"))) release->kind = stream_json_uint(aza_json_get(v, "total_tracks"), 0) >= 4 ? STREAM_RELEASE_EP : STREAM_RELEASE_SINGLE;
  else if (aza_same(kind, AZA_STR("compilation"))) release->kind = STREAM_RELEASE_COMPILATION;
  else if (aza_same(kind, AZA_STR("album"))) release->kind = STREAM_RELEASE_ALBUM;
  else return false;
  if (!stream_web_album(arena, v, &release->item)) return false;
  release->date = stream_json_text(arena, aza_json_get(v, "release_date"));
  release->item.subtitle = stream_release_subtitle(arena, release->date, release->kind);
  return true;
}
