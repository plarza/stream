#include "fake.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

// ---- what there is --------------------------------------------------------------------------------

void world_add(World *w, StreamTexts *list, const char *format, ...) {
  AzaBuf text = {0};
  va_list args;
  va_start(args, format);
  aza_add_vformat(&text, format, args);
  va_end(args);
  pthread_mutex_lock(&w->lock);
  AZA_PUSH(list, aza_all(&text));
  pthread_mutex_unlock(&w->lock);
}

void world_song(World *w, const char *id, const char *title, const char *artist, uint32_t ms, const char *isrc) {
  char page[128];
  size_t length = 0;
  for (const char *c = artist; *c && length < sizeof page - 1; c++) {
    if (*c != ' ') page[length++] = (char)(*c >= 'A' && *c <= 'Z' ? *c + 32 : *c);
  }
  page[length] = 0;
  world_add(w, &w->spotify,
            "{\"uri\":\"spotify:track:%s\",\"id\":\"%s\",\"name\":\"%s\",\"duration_ms\":%u,\"track_number\":1,\"disc_number\":1,"
            "\"artists\":[{\"uri\":\"spotify:artist:%s\",\"name\":\"%s\"}],\"album\":{\"uri\":\"spotify:album:%salbum\",\"name\":\"%s - Single\",\"images\":[]},"
            "\"external_ids\":{\"isrc\":\"%s\"}}",
            id, id, title, ms, page, artist, id, title, isrc);
}

void world_upload(World *w, uint64_t n, const char *title, const char *user, uint32_t ms, const char *isrc, bool encrypted, const char *extra) {
  char meta[256] = "null";
  if (isrc) snprintf(meta, sizeof meta, "{\"isrc\":\"%s\",\"artist\":\"%s\"}", isrc, user);
  const char *base = w->url;
  char plain[512] = "";
  if (!encrypted) {
    snprintf(plain, sizeof plain, ",{\"url\":\"%s/sc-api/media/%llu/hls\",\"format\":{\"protocol\":\"hls\",\"mime_type\":\"audio/mp4; codecs=\\\"mp4a.40.2\\\"\"},\"quality\":\"sq\"}", base, n);
  }
  world_add(w, &w->soundcloud,
            "{\"kind\":\"track\",\"id\":%llu,\"title\":\"%s\",\"full_duration\":%u,\"duration\":%u,\"user\":{\"id\":%llu,\"username\":\"%s\",\"avatar_url\":null},"
            "\"artwork_url\":null,\"publisher_metadata\":%s%s,\"media\":{\"transcodings\":[{\"url\":\"%s/sc-api/media/%llu/drm\",\"format\":{\"protocol\":"
            "\"ctr-encrypted-hls\",\"mime_type\":\"audio/mp4; codecs=\\\"mp4a.40.2\\\"\"},\"quality\":\"sq\"}%s]}}",
            n, title, ms, ms, 900 + n, user, meta, extra, base, n, plain);
}

static void set_songs(FakeList *list, const char *songs) {
  AzaStr rest = aza_str(songs);
  list->songs.count = 0;
  while (rest.at) {
    AzaStr song = aza_split(&rest, AZA_STR(" "));
    if (song.length) AZA_PUSH(&list->songs, aza_str(aza_text(song)));
  }
}

FakeList *world_list(World *w, bool spotify, const char *id, const char *name, const char *songs) {
  FakeList list = {0};
  snprintf(list.id, sizeof list.id, "%s", id);
  snprintf(list.name, sizeof list.name, "%s", name);
  set_songs(&list, songs);
  pthread_mutex_lock(&w->lock);
  if (spotify) AZA_PUSH(&w->spotify_lists, list);
  else AZA_PUSH(&w->soundcloud_lists, list);
  pthread_mutex_unlock(&w->lock);
  return NULL;
}

char *world_list_text(World *w, bool spotify, size_t at) {
  AzaBuf text = {0};
  pthread_mutex_lock(&w->lock);
  size_t count = spotify ? w->spotify_lists.count : w->soundcloud_lists.count;
  if (at < count) {
    const FakeList *list = spotify ? &w->spotify_lists.items[at] : &w->soundcloud_lists.items[at];
    aza_add_format(&text, "%s:", list->name);
    for (size_t i = 0; i < list->songs.count; i++) aza_add_format(&text, " %s", list->songs.items[i].at);
  }
  pthread_mutex_unlock(&w->lock);
  return text.at;
}

size_t world_requests(World *w, const char *part) {
  size_t count = 0;
  pthread_mutex_lock(&w->lock);
  for (size_t i = 0; i < w->requests.count; i++) count += strstr(w->requests.items[i].at, part) != NULL;
  pthread_mutex_unlock(&w->lock);
  return count;
}

void world_offline(World *w, bool offline) {
  pthread_mutex_lock(&w->lock);
  w->offline = offline;
  pthread_mutex_unlock(&w->lock);
}

// ---- a request ------------------------------------------------------------------------------------

typedef struct {
  World *w;
  AzaArena arena;
  const char *method;
  AzaStr path;
  AzaStr parts[8];
  size_t count;
  AzaStr query;
  AzaStr body;
  const char *auth;
  int status;
  const char *kind;
  AzaBuf out;
} Request;

// A field of a query or a form; "" when it isn't there.
static const char *field(Request *r, AzaStr pairs, const char *name) {
  while (pairs.at) {
    AzaStr value = aza_split(&pairs, AZA_STR("&"));
    AzaStr key = aza_split(&value, AZA_STR("="));
    AzaBuf plain = {0};
    aza_from_url(&plain, stream_replace(&r->arena, key, AZA_STR("+"), AZA_STR(" ")));
    bool same = aza_same(aza_all(&plain), aza_str(name));
    aza_clear(&plain);
    if (same && value.at) {
      aza_from_url(&plain, stream_replace(&r->arena, value, AZA_STR("+"), AZA_STR(" ")));
      const char *text = aza_put_text(&r->arena, aza_all(&plain));
      aza_free(&plain);
      return text;
    }
    aza_free(&plain);
  }
  return "";
}

static const AzaJson *as_json(Request *r, AzaStr json) {
  return aza_json_read(&r->arena, json, NULL);
}

static AzaStr text_at(const AzaJson *value, const char *path) {
  AzaStr text = aza_json_str_at(value, path);
  return text.at ? text : AZA_STR("");
}

// Whether a name has one of the words asked for.
static bool words_in(Request *r, const char *query, AzaStr name) {
  AzaStr asked = stream_lowered(&r->arena, aza_str(query));
  AzaStr rest = stream_lowered(&r->arena, name);
  AzaBuf word = {0};
  bool found = false;
  for (bool more = true; more && !found;) {
    more = rest.length > 0;
    uint32_t c = more ? aza_take_char(&rest) : ' ';
    if (aza_is_alphanumeric(c)) {
      aza_add_char(&word, c);
      continue;
    }
    found = word.length > 2 && aza_find(asked, aza_all(&word)) >= 0;
    aza_clear(&word);
  }
  aza_free(&word);
  return found;
}

static void add_joined(AzaBuf *out, size_t *count, AzaStr one) {
  if ((*count)++) aza_add_byte(out, ',');
  aza_add(out, one);
}

static void add_all(AzaBuf *out, const StreamTexts *list) {
  size_t count = 0;
  for (size_t i = 0; i < list->count; i++) add_joined(out, &count, list->items[i]);
}

static void add_named(Request *r, const StreamTexts *list, const char *query, const char *name) {
  size_t count = 0;
  for (size_t i = 0; i < list->count && count < 10; i++) {
    if (words_in(r, query, text_at(as_json(r, list->items[i]), name))) add_joined(&r->out, &count, list->items[i]);
  }
}

static bool is(const Request *r, const char *method, const char *pattern) {
  if (method && strcmp(r->method, method) != 0) return false;
  AzaStr rest = aza_str(pattern);
  size_t i = 0;
  while (rest.at) {
    AzaStr part = aza_split(&rest, AZA_STR("/"));
    if (i == r->count || (!aza_same(part, AZA_STR("*")) && !aza_same(part, r->parts[i]))) return false;
    i++;
  }
  return i == r->count;
}

static void answer(Request *r, int status) {
  r->status = status;
  aza_clear(&r->out);
  aza_add_text(&r->out, "{}");
}

static FakeList *find_list(Request *r, bool spotify, AzaStr id) {
  size_t count = spotify ? r->w->spotify_lists.count : r->w->soundcloud_lists.count;
  FakeList *items = spotify ? r->w->spotify_lists.items : r->w->soundcloud_lists.items;
  for (size_t i = 0; i < count; i++) {
    if (aza_same(aza_str(items[i].id), id)) return &items[i];
  }
  return NULL;
}

// The song with this field, or none.
static AzaStr find_text(Request *r, const StreamTexts *list, const char *path, AzaStr value) {
  for (size_t i = 0; i < list->count; i++) {
    const AzaJson *found = aza_json_path(as_json(r, list->items[i]), path);
    if (found && aza_same(found->text, value)) return list->items[i];
  }
  return AZA_NONE;
}

static void put_found(Request *r, AzaStr found) {
  if (found.at) aza_add(&r->out, found);
  else answer(r, 404);
}

// ---- Spotify --------------------------------------------------------------------------------------

static void search_spotify(Request *r) {
  World *w = r->w;
  const char *query = field(r, r->query, "q");
  const char *types = field(r, r->query, "type");
  size_t count = 0;
  aza_add_text(&r->out, "{\"tracks\":{\"items\":[");
  for (size_t i = 0; i < w->spotify.count && count < 10; i++) {
    const AzaJson *song = as_json(r, w->spotify.items[i]);
    bool found = words_in(r, query, text_at(song, "name")) || words_in(r, query, text_at(song, "artists.0.name"));
    if (strncmp(query, "isrc:", 5) == 0) found = aza_same(text_at(song, "external_ids.isrc"), aza_str(query + 5));
    if (found) add_joined(&r->out, &count, w->spotify.items[i]);
  }
  aza_add_text(&r->out, "],\"next\":null}");
  if (strstr(types, "artist")) aza_add_text(&r->out, ",\"artists\":{\"items\":["), add_named(r, &w->spotify_artists, query, "name"), aza_add_text(&r->out, "]}");
  if (strstr(types, "playlist")) aza_add_text(&r->out, ",\"playlists\":{\"items\":["), add_named(r, &w->spotify_found, query, "name"), aza_add_text(&r->out, "]}");
  if (strstr(types, "show")) aza_add_text(&r->out, ",\"shows\":{\"items\":["), add_named(r, &w->spotify_shows, query, "name"), aza_add_text(&r->out, "]}");
  aza_add_text(&r->out, "}");
}

static void change_list(Request *r, FakeList *list) {
  const AzaJson *body = as_json(r, r->body);
  if (!list) return answer(r, 404);
  if (r->count == 3) {
    snprintf(list->name, sizeof list->name, "%s", text_at(body, "name").at);
    return answer(r, 200);
  }
  if (strcmp(r->method, "PUT") == 0) list->songs.count = 0;
  AZA_EACH(uri, aza_json_get(body, "uris")) AZA_PUSH(&list->songs, aza_str(aza_text(aza_json_str(uri))));
  aza_add_text(&r->out, "{\"snapshot_id\":\"s\"}");
}

static void list_items(Request *r, const FakeList *list) {
  size_t count = 0;
  if (!list) return answer(r, 404);
  aza_add_text(&r->out, "{\"items\":[");
  for (size_t i = 0; i < list->songs.count; i++) {
    AzaStr song = find_text(r, &r->w->spotify, "uri", list->songs.items[i]);
    if (song.at) add_joined(&r->out, &count, aza_put_format(&r->arena, "{\"item\":%s}", song.at));
  }
  aza_add_text(&r->out, "],\"next\":null}");
}

static void route_spotify(Request *r) {
  World *w = r->w;
  if (is(r, "GET", "spotify/me")) return aza_add_text(&r->out, "{\"id\":\"aiden\",\"display_name\":\"aiden\",\"product\":\"premium\"}");
  if (is(r, "GET", "spotify/me/following")) {
    aza_add_text(&r->out, "{\"artists\":{\"items\":[");
    add_all(&r->out, &w->spotify_followed);
    return aza_add_text(&r->out, "],\"next\":null}}");
  }
  if (is(r, "GET", "spotify/me/albums")) {
    size_t count = 0;
    aza_add_text(&r->out, "{\"items\":[");
    for (size_t i = 0; i < w->spotify_saved.count; i++) add_joined(&r->out, &count, aza_put_format(&r->arena, "{\"album\":%s}", w->spotify_saved.items[i].at));
    return aza_add_text(&r->out, "],\"next\":null}");
  }
  if (is(r, NULL, "spotify/me/library")) {
    const char *uri = field(r, r->query, "uris");
    if (strstr(uri, "refused")) return answer(r, 403);
    AZA_PUSH(&w->saved, aza_str(aza_text(aza_put_format(&r->arena, "%s %s", r->method, uri))));
    return answer(r, 200);
  }
  if (is(r, "GET", "spotify/me/*")) return aza_add_text(&r->out, "{\"items\":[],\"next\":null}");
  if (is(r, "GET", "spotify/albums/*")) return put_found(r, find_text(r, &w->spotify_albums, "uri", aza_put_format(&r->arena, "spotify:album:%s", r->parts[2].at)));
  if (is(r, "GET", "spotify/shows/*")) return put_found(r, find_text(r, &w->spotify_shows, "uri", aza_put_format(&r->arena, "spotify:show:%s", r->parts[2].at)));
  if (is(r, "GET", "spotify/shows/*/episodes")) {
    aza_add_text(&r->out, "{\"items\":[");
    add_all(&r->out, &w->episodes);
    return aza_add_text(&r->out, "],\"next\":null}");
  }
  if (is(r, "GET", "spotify/search")) return search_spotify(r);
  if (is(r, "GET", "spotify/tracks/*")) return put_found(r, find_text(r, &w->spotify, "id", r->parts[2]));
  if (is(r, "POST", "spotify/me/playlists")) {
    FakeList list = {0};
    snprintf(list.id, sizeof list.id, "pl%zu", w->spotify_lists.count + 1);
    snprintf(list.name, sizeof list.name, "%s", text_at(as_json(r, r->body), "name").at);
    AZA_PUSH(&w->spotify_lists, list);
    return aza_add_format(&r->out, "{\"id\":\"%s\",\"uri\":\"spotify:playlist:%s\"}", list.id, list.id);
  }
  FakeList *list = r->count > 2 ? find_list(r, true, r->parts[2]) : NULL;
  if (is(r, "PUT", "spotify/playlists/*") || is(r, "PUT", "spotify/playlists/*/items") || is(r, "POST", "spotify/playlists/*/items")) return change_list(r, list);
  if (is(r, "GET", "spotify/playlists/*/items")) return list_items(r, list);
  if (is(r, "GET", "spotify/playlists/*") && list && !aza_same(r->parts[2], aza_str(w->closed))) {
    return aza_add_format(&r->out, "{\"uri\":\"spotify:playlist:%s\",\"name\":\"%s\",\"snapshot_id\":\"s%zu\",\"owner\":{\"display_name\":\"someone\"},\"images\":[]}", list->id, list->name,
                          list->songs.count);
  }
  answer(r, 404);
}

// ---- SoundCloud -----------------------------------------------------------------------------------

typedef struct {
  AzaStr json;
  int64_t heard;
} Ranked;

static int most_heard(const void *a, const void *b) {
  int64_t x = ((const Ranked *)a)->heard;
  int64_t y = ((const Ranked *)b)->heard;
  return x == y ? 0 : x > y ? -1 : 1;
}

// soundcloud.com's own search: songs and accounts together, the most heard first.
static void search_cloud(Request *r, bool everything) {
  World *w = r->w;
  const char *query = field(r, r->query, "q");
  AZA_LIST(Ranked) found = {0};
  for (size_t i = 0; i < w->soundcloud.count; i++) {
    const AzaJson *song = as_json(r, w->soundcloud.items[i]);
    if (words_in(r, query, text_at(song, "title"))) AZA_PUSH(&found, ((Ranked){w->soundcloud.items[i], aza_json_int(aza_json_get(song, "playback_count"), 0)}));
  }
  for (size_t i = 0; everything && i < w->soundcloud_users.count; i++) {
    const AzaJson *user = as_json(r, w->soundcloud_users.items[i]);
    if (words_in(r, query, text_at(user, "username"))) AZA_PUSH(&found, ((Ranked){w->soundcloud_users.items[i], aza_json_int(aza_json_get(user, "followers_count"), 0)}));
  }
  if (everything && found.count) mergesort(found.items, found.count, sizeof *found.items, most_heard);
  size_t count = 0;
  aza_add_text(&r->out, "{\"collection\":[");
  for (size_t i = 0; i < found.count; i++) add_joined(&r->out, &count, found.items[i].json);
  aza_add_text(&r->out, "],\"next_href\":null}");
  free(found.items);
}

static void cloud_tracks(Request *r) {
  AzaStr ids = aza_put_format(&r->arena, ",%s,", field(r, r->query, "ids"));
  size_t count = 0;
  aza_add_text(&r->out, "[");
  for (size_t i = 0; i < r->w->soundcloud.count; i++) {
    AzaStr id = aza_json_get(as_json(r, r->w->soundcloud.items[i]), "id")->text;
    if (aza_find(ids, aza_put_format(&r->arena, ",%s,", id.at)) >= 0) add_joined(&r->out, &count, r->w->soundcloud.items[i]);
  }
  aza_add_text(&r->out, "]");
}

static void write_cloud_list(Request *r, FakeList *list) {
  const AzaJson *body = aza_json_get(as_json(r, r->body), "playlist");
  if (text_at(body, "title").length) snprintf(list->name, sizeof list->name, "%s", text_at(body, "title").at);
  list->songs.count = 0;
  AZA_EACH(song, aza_json_get(body, "tracks")) AZA_PUSH(&list->songs, aza_str(aza_text(song->text)));
}

static void show_cloud_list(Request *r, const FakeList *list, bool songs) {
  aza_add_format(&r->out, "{\"kind\":\"playlist\",\"id\":%s,\"title\":\"%s\",\"track_count\":%zu,\"user\":{\"username\":\"aiden-sc\"}", list->id, list->name, list->songs.count);
  if (songs) {
    aza_add_text(&r->out, ",\"tracks\":[");
    for (size_t i = 0; i < list->songs.count; i++) aza_add_format(&r->out, "%s{\"id\":%s}", i ? "," : "", list->songs.items[i].at);
    aza_add_text(&r->out, "]");
  }
  aza_add_text(&r->out, "}");
}

static void route_cloud(Request *r) {
  World *w = r->w;
  if (strcmp(field(r, r->query, "client_id"), w->client_id) != 0) return answer(r, 401);
  if (is(r, "GET", "sc-api/me")) {
    if (strcmp(r->auth, "OAuth " SOUNDCLOUD_TOKEN) != 0) return answer(r, 401);
    return aza_add_text(&r->out, "{\"id\":7,\"username\":\"aiden-sc\"}");
  }
  if (is(r, "GET", "sc-api/resolve")) {
    // soundcloud.com/<user>/sets/<number>, as these fakes name them.
    const char *slash = strrchr(field(r, r->query, "url"), '/');
    FakeList *list = slash ? find_list(r, false, aza_str(slash + 1)) : NULL;
    return list ? show_cloud_list(r, list, false) : answer(r, 404);
  }
  if (is(r, "GET", "sc-api/search")) return search_cloud(r, true);
  if (is(r, "GET", "sc-api/search/tracks")) return search_cloud(r, false);
  if (is(r, "GET", "sc-api/search/*")) return aza_add_text(&r->out, "{\"collection\":[],\"next_href\":null}");
  if (is(r, "GET", "sc-api/tracks")) return cloud_tracks(r);
  if (is(r, "GET", "sc-api/tracks/*")) return put_found(r, find_text(r, &w->soundcloud, "id", r->parts[2]));
  if (is(r, "GET", "sc-api/media/*/hls")) return aza_add_format(&r->out, "{\"url\":\"%s/cdn/%s/playlist.m3u8?expires=1\"}", w->url, r->parts[2].at);
  if (is(r, "GET", "sc-api/users/7/playlists_without_albums")) {
    aza_add_text(&r->out, "{\"collection\":[");
    for (size_t i = 0; i < w->soundcloud_lists.count; i++) {
      if (i) aza_add_text(&r->out, ",");
      show_cloud_list(r, &w->soundcloud_lists.items[i], false);
    }
    return aza_add_text(&r->out, "],\"next_href\":null}");
  }
  if (is(r, "POST", "sc-api/playlists") && r->auth[0]) {
    FakeList list = {0};
    snprintf(list.id, sizeof list.id, "%zu", 500 + w->soundcloud_lists.count);
    write_cloud_list(r, &list);
    AZA_PUSH(&w->soundcloud_lists, list);
    return aza_add_format(&r->out, "{\"id\":%s}", list.id);
  }
  FakeList *list = r->count > 2 ? find_list(r, false, r->parts[2]) : NULL;
  if (list && is(r, "PUT", "sc-api/playlists/*") && r->auth[0]) {
    write_cloud_list(r, list);
    return answer(r, 200);
  }
  if (list && is(r, "GET", "sc-api/playlists/*")) return show_cloud_list(r, list, true);
  answer(r, 404);
}

// ---- the rest -------------------------------------------------------------------------------------

static void route(Request *r) {
  World *w = r->w;
  AzaStr first = r->count ? r->parts[0] : AZA_STR("");
  if (aza_same(first, AZA_STR("spotify"))) return route_spotify(r);
  if (aza_same(first, AZA_STR("sc-api"))) return route_cloud(r);
  if (is(r, "GET", "node/v1/challenge")) return aza_add_text(&r->out, "{\"challenge\":\"Y2hhbGxlbmdl\"}");
  if (is(r, "POST", "node/v1/session")) return aza_add_format(&r->out, "{\"token\":\"for %s\"}", text_at(as_json(r, r->body), "certificate").at);
  if (is(r, "GET", "node/v1/files/*")) {
    r->kind = "application/octet-stream";
    if (strcmp(r->auth, "Bearer for bWU=") != 0) return answer(r, 401);
    for (size_t i = 0; i < w->node_files.count; i++) {
      if (aza_same(aza_str(w->node_files.items[i].hash), r->parts[3])) return aza_add(&r->out, aza_all(&w->node_files.items[i].bytes));
    }
    return answer(r, 404);
  }
  if (is(r, NULL, "lastfm")) {
    w->lastfm += field(r, r->body, "sk")[0] != 0;
    return aza_add_text(&r->out, "{\"token\":\"t\",\"session\":{\"key\":\"sk\",\"name\":\"ada\"}}");
  }
  if (is(r, "GET", "deezer/search")) return aza_add_text(&r->out, w->deezer ? w->deezer : "{\"data\":[]}");
  if (is(r, "GET", "itunes/search")) return aza_add_text(&r->out, w->itunes ? w->itunes : "{\"results\":[]}");
  if (is(r, "GET", "pictures/*")) {
    r->kind = "image/jpeg";
    aza_add(&r->out, aza_bytes("\xff\xd8\xff\xe0", 4));
    for (int i = 0; i < 2048; i++) aza_add(&r->out, r->parts[1]);
    return;
  }
  if (is(r, "GET", "lyrics/get")) return put_found(r, aza_str(w->lyrics));
  if (is(r, "GET", "lyrics/search")) return aza_add_text(&r->out, "[]");
  // The page, and the script with the web player's client ID.
  if (is(r, "GET", "sc-web")) {
    r->kind = "text/html";
    return aza_add_format(&r->out, "<html><script crossorigin src=\"%s/sc-web/assets/0-vendor.js\"></script><script crossorigin src=\"%s/sc-web/assets/49-app.js\"></script></html>", w->url,
                          w->url);
  }
  if (is(r, "GET", "sc-web/assets/0-vendor.js")) return aza_add_text(&r->out, "var nothing=1;");
  if (is(r, "GET", "sc-web/assets/49-app.js")) return aza_add_format(&r->out, "x=n({client_id:\"%s\",env:\"production\"})", w->client_id);
  // SoundCloud's CDN: the same short HLS stream for every song.
  if (is(r, "GET", "cdn/*/*")) {
    r->kind = "application/octet-stream";
    if (!aza_read_file(&r->out, aza_put_format(&r->arena, "../tests/library/SoundCloud/%s", r->parts[2].at).at, NULL)) answer(r, 404);
    return;
  }
  answer(r, 404);
}

typedef struct {
  World *w;
  int socket;
} Visit;

static bool receive(int socket, AzaBuf *in) {
  char some[4096];
  ssize_t got = read(socket, some, sizeof some);
  if (got > 0) aza_add(in, aza_bytes(some, (size_t)got));
  return got > 0;
}

static const char *header(Request *r, AzaStr head, const char *name) {
  while (head.at) {
    AzaStr value = aza_split(&head, AZA_STR("\r\n"));
    AzaStr key = aza_split(&value, AZA_STR(":"));
    if (stream_same_ascii(key, aza_str(name))) return aza_put_text(&r->arena, aza_trim(value));
  }
  return "";
}

static void send_all(int socket, AzaStr bytes) {
  while (bytes.length) {
    ssize_t sent = write(socket, bytes.at, bytes.length);
    if (sent <= 0) return;
    bytes = aza_from(bytes, (size_t)sent);
  }
}

static void respond(Request *r, int socket, const char *range) {
  AzaStr out = aza_all(&r->out);
  unsigned long long from;
  unsigned long long to;
  if (r->status == 200 && sscanf(range, "bytes=%llu-%llu", &from, &to) == 2) {
    out = aza_upto(aza_from(out, (size_t)from), (size_t)(to - from + 1));
    r->status = 206;
  }
  AzaBuf head = {0};
  aza_add_format(&head, "HTTP/1.1 %d X\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", r->status, r->kind, out.length);
  aza_add(&head, out);
  send_all(socket, aza_all(&head));
  aza_free(&head);
}

static void serve_one(World *w, int socket) {
  AzaBuf in = {0};
  ptrdiff_t end = -1;
  while (end < 0 && receive(socket, &in)) end = aza_find(aza_all(&in), AZA_STR("\r\n\r\n"));
  if (end >= 0) {
    Request r = {.w = w, .status = 200, .kind = "application/json"};
    AzaStr head = aza_put_str(&r.arena, aza_upto(aza_all(&in), (size_t)end));
    AzaStr line = aza_split(&head, AZA_STR("\r\n"));
    uint64_t length = 0;
    aza_uint(aza_str(header(&r, head, "content-length")), &length);
    while (in.length < (size_t)end + 4 + length && receive(socket, &in)) {
    }
    r.body = aza_put_str(&r.arena, aza_from(aza_all(&in), (size_t)end + 4));
    r.method = aza_put_text(&r.arena, aza_split(&line, AZA_STR(" ")));
    AzaStr target = aza_split(&line, AZA_STR(" "));
    r.query = target;
    r.path = aza_put_str(&r.arena, aza_split(&r.query, AZA_STR("?")));
    AzaStr rest = r.path;
    while (rest.at && r.count < 8) {
      AzaStr part = aza_split(&rest, AZA_STR("/"));
      if (part.length) r.parts[r.count++] = aza_put_str(&r.arena, part);
    }
    r.auth = header(&r, head, "authorization");
    pthread_mutex_lock(&w->lock);
    bool offline = w->offline;
    if (!offline) {
      AZA_PUSH(&w->requests, aza_str(aza_text(aza_put_format(&r.arena, "%s %s", r.method, r.path.at))));
      route(&r);
    }
    pthread_mutex_unlock(&w->lock);
    if (!offline) respond(&r, socket, header(&r, head, "range"));
    aza_free(&r.out);
    aza_arena_free(&r.arena);
  }
  aza_free(&in);
  close(socket);
}

static void *visit(void *context) {
  Visit its = *(Visit *)context;
  free(context);
  serve_one(its.w, its.socket);
  return NULL;
}

typedef struct {
  World *w;
  int listener;
} Door;

static void start_detached(void *(*work)(void *context), void *context) {
  pthread_t thread;
  if (pthread_create(&thread, NULL, work, context) == 0) pthread_detach(thread);
}

static void *let_in(void *context) {
  Door door = *(Door *)context;
  free(context);
  for (;;) {
    int socket = accept(door.listener, NULL, NULL);
    if (socket < 0) continue;
    Visit *its = AZA_NEW(Visit);
    *its = (Visit){.w = door.w, .socket = socket};
    start_detached(visit, its);
  }
  return NULL;
}

World *world_new(void) {
  signal(SIGPIPE, SIG_IGN);
  World *w = AZA_NEW(World);
  pthread_mutex_init(&w->lock, NULL);
  snprintf(w->client_id, sizeof w->client_id, "webplayerclientid0001");
  struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t size = sizeof at;
  int listener = socket(AF_INET, SOCK_STREAM, 0);
  bind(listener, (struct sockaddr *)&at, sizeof at);
  listen(listener, 128);
  getsockname(listener, (struct sockaddr *)&at, &size);
  w->port = ntohs(at.sin_port);
  snprintf(w->url, sizeof w->url, "http://127.0.0.1:%d", w->port);
  Door *door = AZA_NEW(Door);
  *door = (Door){.w = w, .listener = listener};
  start_detached(let_in, door);
  return w;
}
