// SoundCloud through its own web player's API, as soundcloud.com uses it.
//
// No developer app: the web player's public client id is read out of soundcloud.com's scripts, and found again
// when SoundCloud turns it over. That's enough to search and to play; his playlists need him signed in.
//
// Audio is HLS: AAC in fragmented MP4, or MP3, in segments that joined are one file. Songs it only has encrypted
// aren't fetched: the caller looks for them elsewhere.
#include "inside.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>

static const char CLIENT_KEY[] = "soundcloud.client_id";
// soundcloud.com's own clients say this; its API turns away who doesn't.
static const char BROWSER[] = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/26.0 Safari/605.1.15";
enum { AUDIO_CACHE = 1 << 30, ANSWER_MS = 15000 };

struct StreamCloud {
  AzaHttp *http;
  StreamKept kept;
  char *web;
  char *api;
  char *folder;
  StreamTurn *finding;  // the client id: whoever needs it waits for one look
  pthread_mutex_t lock;
  char *client;  // or NULL
  char *token;   // or NULL
};

StreamCloud *stream_cloud_new(AzaHttp *http, const StreamKept *kept, const char *web, const char *api, const char *audio_folder) {
  StreamCloud *cloud = AZA_NEW(StreamCloud);
  cloud->http = http;
  cloud->kept = *kept;
  cloud->web = aza_text(aza_str(web ? web : "https://soundcloud.com"));
  cloud->api = aza_text(aza_str(api ? api : "https://api-v2.soundcloud.com"));
  cloud->folder = aza_text(aza_str(audio_folder));
  cloud->finding = stream_turn_new();
  pthread_mutex_init(&cloud->lock, NULL);
  cloud->client = kept->get ? kept->get(kept->context, CLIENT_KEY) : NULL;
  if (cloud->client && !cloud->client[0]) {
    free(cloud->client);
    cloud->client = NULL;
  }
  return cloud;
}

void stream_cloud_free(StreamCloud *cloud) {
  if (!cloud) return;
  aza_signal_free(cloud->finding);
  pthread_mutex_destroy(&cloud->lock);
  free(cloud->web);
  free(cloud->api);
  free(cloud->folder);
  free(cloud->client);
  free(cloud->token);
  free(cloud);
}

static void replace(StreamCloud *cloud, char **field, AzaStr with) {
  char *text = aza_text(with);
  pthread_mutex_lock(&cloud->lock);
  char *before = *field;
  *field = text;
  pthread_mutex_unlock(&cloud->lock);
  free(before);
}

static const char *look(StreamCloud *cloud, AzaArena *arena, char *const *field) {
  pthread_mutex_lock(&cloud->lock);
  const char *text = aza_put_text(arena, aza_str(*field));
  pthread_mutex_unlock(&cloud->lock);
  return text;
}

void stream_cloud_set_token(StreamCloud *cloud, const char *token) {
  replace(cloud, &cloud->token, aza_str(token));
}

bool stream_cloud_signed_in(StreamCloud *cloud) {
  pthread_mutex_lock(&cloud->lock);
  bool in = cloud->token;
  pthread_mutex_unlock(&cloud->lock);
  return in;
}

// ---- the web player's client id -------------------------------------------------------------------------------------------

// As a browser: a page, a script, a piece of a song.
static bool browse(StreamCloud *cloud, const char *url, bool any_status, AzaAnswer *answer, AzaCancel *cancel, AzaError *error) {
  AzaHeader headers[] = {{"User-Agent", BROWSER}};
  AzaAsk ask = {.url = url, .headers = headers, .header_count = 1, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  return any_status ? aza_http(cloud->http, &ask, answer, error) : aza_http_good(cloud->http, &ask, answer, error);
}

static bool is_letter(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

// `client_id:"…"` in a script.
AzaStr stream_cloud_client_in(AzaStr script) {
  AzaStr name = AZA_STR("client_id:\"");
  for (;;) {
    ptrdiff_t at = aza_find(script, name);
    if (at < 0) return AZA_NONE;
    char before = at > 0 ? script.at[at - 1] : 0;
    script = aza_from(script, (size_t)at + name.length);
    if (before != '{' && before != ',') continue;
    size_t length = 0;
    while (length < script.length && is_letter(script.at[length])) length++;
    if (length >= 16) return aza_upto(script, length);
  }
}

static bool is_script(AzaStr url) {
  if (!aza_starts(url, AZA_STR("http")) || !aza_ends(url, AZA_STR(".js"))) return false;
  return aza_find(url, AZA_STR("sndcdn.com")) >= 0 || aza_find(url, AZA_STR("/assets/")) >= 0;
}

static bool look_in(StreamCloud *cloud, AzaArena *arena, AzaStr url, AzaCancel *cancel) {
  AzaAnswer answer;
  AzaStr id = AZA_NONE;
  if (browse(cloud, stream_clean_url(arena, url), true, &answer, cancel, NULL)) id = stream_cloud_client_in(aza_all(&answer.body));
  if (id.at) {
    replace(cloud, &cloud->client, id);
    if (cloud->kept.set) cloud->kept.set(cloud->kept.context, CLIENT_KEY, aza_put_text(arena, id));
  }
  aza_answer_free(&answer);
  return id.at;
}

// From the last of the page's scripts that has one.
static bool find_client(StreamCloud *cloud, AzaArena *arena, AzaCancel *cancel, AzaError *error) {
  AzaAnswer page;
  bool good = browse(cloud, cloud->web, false, &page, cancel, error);
  AZA_LIST(AzaStr) scripts = {0};
  AzaStr rest = aza_all(&page.body);
  while (good && rest.at) {
    AzaStr piece = aza_split(&rest, AZA_STR("\""));
    if (is_script(piece)) AZA_PUSH(&scripts, piece);
  }
  bool found = false;
  for (size_t i = scripts.count; i-- > 0 && !found && !aza_cancelled(cancel);) found = look_in(cloud, arena, scripts.items[i], cancel);
  free(scripts.items);
  aza_answer_free(&page);
  if (found || !good) return found;
  if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  return aza_fail(error, AZA_FAILED, "SoundCloud can't be reached right now");
}

// `refused`: one that was just turned away, or NULL.
static const char *client_of(StreamCloud *cloud, AzaArena *arena, const char *refused, AzaCancel *cancel, AzaError *error) {
  const char *id = look(cloud, arena, &cloud->client);
  if (id && (!refused || strcmp(id, refused) != 0)) return id;
  if (!stream_turn_take(cloud->finding, cancel, error)) return NULL;
  // Another may have found it meanwhile.
  id = look(cloud, arena, &cloud->client);
  if (!id || (refused && strcmp(id, refused) == 0)) id = find_client(cloud, arena, cancel, error) ? look(cloud, arena, &cloud->client) : NULL;
  stream_turn_give(cloud->finding);
  return id;
}

// ---- its API ------------------------------------------------------------------------------------------------------------------

static bool refused(int status, size_t bytes, AzaError *error) {
  aza_log("SoundCloud refused a request (%d, %zu bytes)", status, bytes);
  if (error && error->problem == AZA_OK) error->status = status;
  switch (status) {
    case 401: return aza_fail(error, AZA_REFUSED, "Sign in to SoundCloud again");
    case 404: return aza_fail(error, AZA_REFUSED, "SoundCloud doesn't have this anymore");
    case 429: return aza_fail(error, AZA_REFUSED, "SoundCloud is busy; try again shortly");
    default: return aza_fail(error, AZA_REFUSED, "SoundCloud couldn't answer (%d)", status);
  }
}

static bool ask_as(StreamCloud *cloud, AzaArena *arena, const char *client, const char *method, const char *path, AzaStr body, AzaAnswer *answer, AzaCancel *cancel,
                   AzaError *error) {
  const char *url = stream_url_at(arena, cloud->api, path);
  AzaBuf pair = {0};
  aza_add_pair(&pair, "client_id", aza_str(client));
  url = aza_put_format(arena, "%s%c%s", url, strchr(url, '?') ? '&' : '?', pair.at).at;
  aza_free(&pair);
  const char *token = look(cloud, arena, &cloud->token);
  AzaHeader headers[6] = {
      {"User-Agent", BROWSER},
      {"Origin", cloud->web},
      {"Referer", aza_put_format(arena, "%s/", cloud->web).at},
      {"Accept", "application/json"},
  };
  size_t count = 4;
  if (token) headers[count++] = (AzaHeader){"Authorization", aza_put_format(arena, "OAuth %s", token).at};
  if (body.at) headers[count++] = (AzaHeader){"Content-Type", "application/json"};
  AzaAsk ask = {.method = method, .url = url, .headers = headers, .header_count = count, .body = body, .quiet_ms = ANSWER_MS, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  return aza_http(cloud->http, &ask, answer, error);
}

const AzaJson *stream_cloud_send(StreamCloud *cloud, AzaArena *arena, const char *method, const char *path, AzaStr body, AzaCancel *cancel, AzaError *error) {
  const char *turned_away = NULL;
  for (;;) {
    const char *client = client_of(cloud, arena, turned_away, cancel, error);
    if (!client) return NULL;
    AzaAnswer answer;
    bool good = ask_as(cloud, arena, client, method, path, body, &answer, cancel, error);
    if (good && (answer.status == 401 || answer.status == 403) && !turned_away) {
      turned_away = client;
      aza_answer_free(&answer);
      continue;
    }
    const AzaJson *v = NULL;
    if (good && answer.status >= 200 && answer.status < 300) v = stream_json_answer(arena, aza_all(&answer.body), error);
    else if (good) refused(answer.status, answer.body.length, error);
    aza_answer_free(&answer);
    return v;
  }
}

const AzaJson *stream_cloud_get(StreamCloud *cloud, AzaArena *arena, const char *path, AzaCancel *cancel, AzaError *error) {
  return stream_cloud_send(cloud, arena, "GET", path, AZA_NONE, cancel, error);
}

bool stream_cloud_upto(StreamCloud *cloud, AzaArena *arena, const char *path, size_t most, StreamJsonList *items, AzaCancel *cancel, AzaError *error) {
  enum { MOST_PAGES = 1 << 10 };
  *items = (StreamJsonList){0};
  bool good = true;
  for (int pages = 0; path && items->count < most && pages < MOST_PAGES; pages++) {
    const AzaJson *page = stream_cloud_get(cloud, arena, path, cancel, error);
    if (!page) {
      good = false;
      items->count = 0;
      break;
    }
    const AzaJson *list = aza_json_get(page, "collection");
    if (aza_json_is(list, AZA_LISTED)) {
      AZA_EACH(item, list) AZA_PUSH(items, item);
    }
    path = aza_json_str(aza_json_get(page, "next_href")).at;
  }
  STREAM_KEEP(arena, items);
  return good;
}

bool stream_cloud_all(StreamCloud *cloud, AzaArena *arena, const char *path, StreamJsonList *items, AzaCancel *cancel, AzaError *error) {
  return stream_cloud_upto(cloud, arena, path, STREAM_ALL, items, cancel, error);
}

// In the order asked for, whatever order they come in.
static void put_in_order(AzaArena *arena, const AzaJson *v, const uint64_t *numbers, size_t count, StreamStreamedList *songs) {
  if (!aza_json_is(v, AZA_LISTED)) return;
  for (size_t i = 0; i < count; i++) {
    bool before = false;
    for (size_t k = 0; k < i; k++) before = before || numbers[k] == numbers[i];
    if (before) continue;
    AZA_EACH(track, v) {
      StreamStreamed row;
      if (numbers[i] && stream_json_uint(aza_json_get(track, "id"), 0) == numbers[i] && stream_cloud_track(arena, track, &row)) AZA_PUSH(songs, row);
    }
  }
}

bool stream_cloud_tracks(StreamCloud *cloud, AzaArena *arena, const uint64_t *numbers, size_t count, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  enum { AT_ONCE = 50 };
  *songs = (StreamStreamedList){0};
  bool good = true;
  for (size_t from = 0; good && from < count; from += AT_ONCE) {
    size_t some = count - from < AT_ONCE ? count - from : AT_ONCE;
    AzaBuf path = {0};
    aza_add_text(&path, "/tracks?ids=");
    for (size_t i = 0; i < some; i++) aza_add_format(&path, i ? "%%2C%llu" : "%llu", numbers[from + i]);
    const AzaJson *v = stream_cloud_get(cloud, arena, path.at, cancel, error);
    aza_free(&path);
    good = v;
    if (good) put_in_order(arena, v, numbers + from, some, songs);
  }
  if (!good) songs->count = 0;
  STREAM_KEEP(arena, songs);
  return good;
}

// ---- audio --------------------------------------------------------------------------------------------------------------------

// The plain stream of a kind, the better one if there are two.
static const char *plain_stream(AzaArena *arena, const AzaJson *list, AzaStr mime) {
  AzaStr best = AZA_NONE;
  bool found = false;
  bool best_is_hq = false;
  if (!aza_json_is(list, AZA_LISTED)) return NULL;
  AZA_EACH(v, list) {
    AzaStr type = aza_json_str_at(v, "format.mime_type");
    if (!aza_same(aza_json_str_at(v, "format.protocol"), AZA_STR("hls")) || !type.at || aza_find(type, mime) < 0 || aza_json_true(aza_json_get(v, "snipped"))) continue;
    bool hq = aza_same(aza_json_str(aza_json_get(v, "quality")), AZA_STR("hq"));
    if (found && best_is_hq && !hq) continue;
    found = true;
    best_is_hq = hq;
    best = aza_json_str(aza_json_get(v, "url"));
  }
  return aza_put_text(arena, best);
}

static AzaStr against(AzaArena *arena, AzaStr base, AzaStr part) {
  if (aza_starts(part, AZA_STR("http"))) return aza_str(stream_clean_url(arena, part));
  AzaStr root = aza_split(&base, AZA_STR("?"));
  size_t slash = root.length;
  while (slash > 0 && root.at[slash - 1] != '/') slash--;
  if (slash == 0) return aza_str(stream_clean_url(arena, part));
  return aza_str(stream_clean_url(arena, aza_put_format(arena, "%.*s%.*s", AZA_ARG(aza_upto(root, slash)), AZA_ARG(part))));
}

// A media playlist's first piece, which says how the others are to be read, and those.
void stream_hls_parts(AzaArena *arena, AzaStr list, AzaStr base, StreamParts *parts) {
  AzaStr first = AZA_NONE;
  AZA_PUSH(parts, first);
  while (list.at) {
    AzaStr line = aza_trim(aza_split(&list, AZA_STR("\n")));
    AzaStr map = AZA_STR("#EXT-X-MAP:");
    if (aza_starts(line, map)) {
      AzaStr rest = aza_from(line, map.length);
      aza_split(&rest, AZA_STR("URI=\""));
      first = rest.at ? against(arena, base, aza_split(&rest, AZA_STR("\""))) : AZA_NONE;
    } else if (line.length && line.at[0] != '#') {
      AZA_PUSH(parts, against(arena, base, line));
    }
  }
  parts->items[0] = first;
}

typedef struct {
  StreamCloud *cloud;
  const StreamParts *parts;
  int file;
  AzaCancel *cancel;  // of all of them, once one fails
  pthread_mutex_t lock;
  AzaBuf *came;  // those that wait for one before them
  bool *here;
  size_t written;
  AzaError problem;
} Join;

static void write_ready(Join *join) {
  for (; join->written < join->parts->count && join->here[join->written]; join->written++) {
    AzaBuf *piece = &join->came[join->written];
    AzaStr left = aza_all(piece);
    while (left.length && join->problem.problem == AZA_OK) {
      ssize_t wrote = write(join->file, left.at, left.length);
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) aza_fail(&join->problem, AZA_FULL, "the song can't be written: %s", strerror(errno));
      else left = aza_from(left, (size_t)wrote);
    }
    aza_free(piece);
  }
}

static void fetch_part(void *context, size_t place) {
  Join *join = context;
  AzaStr url = join->parts->items[place];
  AzaAnswer answer = {0};
  AzaError why = {0};
  bool good = !url.at || browse(join->cloud, url.at, false, &answer, join->cancel, &why);
  // As good as no way to it: these addresses go out of date, and there are new ones each time.
  if (why.problem == AZA_REFUSED) why.problem = AZA_NO_NETWORK;
  pthread_mutex_lock(&join->lock);
  if (good) {
    join->came[place] = answer.body;
    answer.body = (AzaBuf){0};
    join->here[place] = true;
    write_ready(join);
  } else {
    aza_failed_with(&join->problem, why);
  }
  bool failed = join->problem.problem != AZA_OK;
  pthread_mutex_unlock(&join->lock);
  aza_answer_free(&answer);
  if (failed) aza_cancel(join->cancel);
}

static bool join_parts(StreamCloud *cloud, const StreamParts *parts, int file, AzaCancel *cancel, AzaError *error) {
  Join join = {.cloud = cloud, .parts = parts, .file = file, .cancel = aza_cancel_new(cancel), .lock = PTHREAD_MUTEX_INITIALIZER};
  join.came = AZA_ARRAY(AzaBuf, parts->count);
  join.here = AZA_ARRAY(bool, parts->count);
  stream_each(parts->count, 8, fetch_part, &join);
  for (size_t i = 0; i < parts->count; i++) aza_free(&join.came[i]);
  free(join.came);
  free(join.here);
  pthread_mutex_destroy(&join.lock);
  aza_cancel_drop(join.cancel);
  if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  return join.problem.problem == AZA_OK || aza_failed_with(error, join.problem);
}

typedef struct {
  char *path;
  struct timespec changed;
  uint64_t size;
} Stored;

static int oldest_first(const void *a, const void *b) {
  const Stored *x = a;
  const Stored *y = b;
  if (x->changed.tv_sec != y->changed.tv_sec) return x->changed.tv_sec < y->changed.tv_sec ? -1 : 1;
  return (x->changed.tv_nsec > y->changed.tv_nsec) - (x->changed.tv_nsec < y->changed.tv_nsec);
}

// Those not played for longest go, until `most` bytes are left. What is still being fetched stays.
static void trim(const char *folder, uint64_t most) {
  DIR *all = opendir(folder);
  if (!all) return;
  AZA_LIST(Stored) files = {0};
  uint64_t total = 0;
  for (struct dirent *entry = readdir(all); entry; entry = readdir(all)) {
    const char *ending = strrchr(entry->d_name, '.');
    struct stat about;
    if (!ending || ending == entry->d_name || strcmp(ending, ".part") == 0) continue;
    if (fstatat(dirfd(all), entry->d_name, &about, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISREG(about.st_mode)) continue;
    AZA_PUSH(&files, ((Stored){.path = aza_text(aza_str(entry->d_name)), .changed = about.st_mtimespec, .size = (uint64_t)about.st_size}));
    total += (uint64_t)about.st_size;
  }
  if (files.count) qsort(files.items, files.count, sizeof *files.items, oldest_first);
  for (size_t i = 0; i < files.count; i++) {
    if (total > most && unlinkat(dirfd(all), files.items[i].path, 0) == 0) total -= files.items[i].size;
    free(files.items[i].path);
  }
  free(files.items);
  closedir(all);
}

static bool path_for(StreamCloud *cloud, uint64_t number, const char *extension, char path[static 1024]) {
  return snprintf(path, 1024, "%s/%llu.%s", cloud->folder, number, extension) < 1024;
}

static bool fetched_before(StreamCloud *cloud, uint64_t number, char path[static 1024], char extension[static 8]) {
  static const char *const EXTENSIONS[] = {"m4a", "mp3"};
  for (int i = 0; i < 2; i++) {
    if (!path_for(cloud, number, EXTENSIONS[i], path)) return false;
    // Played now: the last to go.
    struct timespec times[] = {{.tv_nsec = UTIME_OMIT}, {.tv_nsec = UTIME_NOW}};
    if (utimensat(AT_FDCWD, path, times, 0) != 0) continue;
    strlcpy(extension, EXTENSIONS[i], 8);
    return true;
  }
  return false;
}

static bool write_song(StreamCloud *cloud, const StreamParts *parts, const char *path, AzaCancel *cancel, AzaError *error) {
  // A name of its own: the same song may be on its way twice.
  AzaBuf part = {0};
  aza_add_format(&part, "%.*s.%08x.part", (int)(strrchr(path, '.') - path), path, (uint32_t)aza_random_u64());
  int file = open(part.at, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
  bool good = file >= 0 || aza_fail(error, AZA_FULL, "the song can't be written: %s", strerror(errno));
  good = good && join_parts(cloud, parts, file, cancel, error);
  if (file >= 0) close(file);
  if (good && rename(part.at, path) != 0) good = aza_fail(error, AZA_FAILED, "the song can't be written: %s", strerror(errno));
  if (!good) unlink(part.at);
  aza_free(&part);
  return good;
}

static bool fetch_song(StreamCloud *cloud, AzaArena *arena, uint64_t number, char path[static 1024], char extension[static 8], bool *encrypted, AzaCancel *cancel, AzaError *error) {
  const AzaJson *track = stream_cloud_get(cloud, arena, aza_put_format(arena, "/tracks/%llu", number).at, cancel, error);
  if (!track) return false;
  const AzaJson *list = aza_json_path(track, "media.transcodings");
  const char *stream = plain_stream(arena, list, AZA_STR("audio/mp4"));
  strlcpy(extension, stream ? "m4a" : "mp3", 8);
  if (!stream) stream = plain_stream(arena, list, AZA_STR("audio/mpeg"));
  *encrypted = !stream;
  if (!stream) return aza_fail(error, AZA_FAILED, "SoundCloud only has this song encrypted");
  if (!path_for(cloud, number, extension, path)) return aza_fail(error, AZA_FAILED, "the folder's name is too long");
  const AzaJson *place = stream_cloud_get(cloud, arena, stream, cancel, error);
  if (!place) return false;
  AzaStr address = aza_json_str(aza_json_get(place, "url"));
  if (!address.at) return aza_fail(error, AZA_FAILED, "no stream address");
  AzaAnswer answer;
  AzaError why = {0};
  StreamParts parts = {0};
  bool good = browse(cloud, stream_clean_url(arena, address), false, &answer, cancel, &why);
  if (why.problem == AZA_REFUSED) why.problem = AZA_NO_NETWORK;
  if (good) stream_hls_parts(arena, aza_all(&answer.body), address, &parts);
  else aza_failed_with(error, why);
  good = good && aza_make_folders(cloud->folder, error);
  if (good) trim(cloud->folder, AUDIO_CACHE);
  good = good && write_song(cloud, &parts, path, cancel, error);
  free(parts.items);
  aza_answer_free(&answer);
  return good;
}

bool stream_cloud_here(StreamCloud *cloud, StreamId id) {
  char path[1024];
  char extension[8];
  uint64_t number = stream_cloud_number(id);
  return number && fetched_before(cloud, number, path, extension);
}

bool stream_cloud_audio(StreamCloud *cloud, StreamId id, char path[1024], char extension[8], bool *encrypted, AzaCancel *cancel, AzaError *error) {
  *encrypted = false;
  uint64_t number = stream_cloud_number(id);
  if (!number) return aza_fail(error, AZA_FAILED, "not a SoundCloud song");
  if (fetched_before(cloud, number, path, extension)) return true;
  AzaArena arena = {0};
  bool good = fetch_song(cloud, &arena, number, path, extension, encrypted, cancel, error);
  aza_arena_free(&arena);
  return good;
}

// ---- what its answers say ------------------------------------------------------------------------------------------------------

uint64_t stream_cloud_number(StreamId id) {
  AzaStr text = stream_str(id);
  if (!aza_starts(text, AZA_STR("soundcloud:"))) return 0;
  size_t colon = text.length;
  while (colon > 0 && text.at[colon - 1] != ':') colon--;
  uint64_t number;
  return aza_uint(aza_from(text, colon), &number) ? number : 0;
}

// Larger than the 100 pixels it lists by itself.
static const char *larger(AzaArena *arena, AzaStr url) {
  if (!url.at) return NULL;
  AzaBuf all = {0};
  while (url.at) {
    aza_add(&all, aza_split(&url, AZA_STR("-large.")));
    if (url.at) aza_add_text(&all, "-t500x500.");
  }
  const char *text = aza_put_text(arena, aza_all(&all));
  aza_free(&all);
  return text;
}

static const char *art_of(AzaArena *arena, const AzaJson *v) {
  AzaStr url = aza_json_str(aza_json_get(v, "artwork_url"));
  return larger(arena, url.at ? url : aza_json_str_at(v, "user.avatar_url"));
}

static bool number_of(const AzaJson *v, const char *path, uint64_t *number) {
  const AzaJson *id = aza_json_path(v, path);
  *number = stream_json_uint(id, 0);
  return aza_json_is(id, AZA_NUMBER) && aza_uint(id->text, number);
}

// What its publisher says names the real artist and album; otherwise it's whoever uploaded it.
bool stream_cloud_track(AzaArena *arena, const AzaJson *v, StreamStreamed *row) {
  *row = (StreamStreamed){0};
  uint64_t number;
  uint64_t user;
  AzaStr title = aza_json_str(aza_json_get(v, "title"));
  if (!title.at || !number_of(v, "id", &number)) return false;
  const AzaJson *publisher = aza_json_get(v, "publisher_metadata");
  AzaStr artist = aza_json_str(aza_json_get(publisher, "artist"));
  if (!artist.length) artist = aza_json_str_at(v, "user.username");
  AzaStr isrc = aza_json_str(aza_json_get(publisher, "isrc"));
  row->id = stream_id_format("soundcloud:track:%llu", number);
  row->title = aza_put_text(arena, title);
  row->artist = artist.at ? aza_put_text(arena, artist) : "";
  if (number_of(v, "user.id", &user)) {
    row->artist_id = stream_id_format("soundcloud:artist:%llu", user);
    StreamCredit *credit = AZA_PUT(arena, StreamCredit);
    *credit = (StreamCredit){row->artist_id, row->artist};
    row->artists = credit;
    row->artist_count = 1;
  }
  row->album = stream_json_text(arena, aza_json_get(publisher, "album_title"));
  row->art = art_of(arena, v);
  row->duration_ms = (uint32_t)stream_json_uint(aza_json_get(v, "full_duration"), stream_json_uint(aza_json_get(v, "duration"), 0));
  row->isrc = isrc.length ? stream_upper(arena, isrc) : NULL;
  return true;
}

bool stream_cloud_playlist(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  *item = (StreamItem){0};
  uint64_t number;
  AzaStr title = aza_json_str(aza_json_get(v, "title"));
  if (!title.at || !number_of(v, "id", &number)) return false;
  *item = (StreamItem){
      .id = stream_id_format("soundcloud:playlist:%llu", number),
      .kind = STREAM_PLAYLIST,
      .source = STREAM_SOUNDCLOUD,
      .title = aza_put_text(arena, title),
      .subtitle = stream_json_text(arena, aza_json_path(v, "user.username")),
      .art = art_of(arena, v),
  };
  if (!item->art) item->art = larger(arena, aza_json_str_at(v, "tracks.0.artwork_url"));
  return true;
}

bool stream_cloud_user(AzaArena *arena, const AzaJson *v, StreamItem *item) {
  *item = (StreamItem){0};
  uint64_t number;
  AzaStr name = aza_json_str(aza_json_get(v, "username"));
  if (!name.at || !number_of(v, "id", &number)) return false;
  *item = (StreamItem){
      .id = stream_id_format("soundcloud:artist:%llu", number),
      .kind = STREAM_ARTIST,
      .source = STREAM_SOUNDCLOUD,
      .title = aza_put_text(arena, name),
      .subtitle = "Artist",
      .art = larger(arena, aza_json_str(aza_json_get(v, "avatar_url"))),
  };
  return true;
}
