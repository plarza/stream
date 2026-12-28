#include "tests/test.h"

#include <dirent.h>
#include <math.h>
#include <sys/resource.h>

#include "tests/services/world.h"
#include "tests/services/told.h"

// The sound part's, where that isn't built along.
__attribute__((weak)) StreamGain stream_gain_spotify(float db, float peak) {
  return (StreamGain){.factor = powf(10, db / 20), .limited = peak > 2};
}

// ---- a device ------------------------------------------------------------------------------------------------------

typedef struct {
  World *world;
  AzaHttp *http;
  char folder[64];
  char cache[80];
  StreamSpotifyServers servers;
  char urls[5][96];
  StreamConnect connect;
  AzaArena arena;
} Device;

static void device_places(Device *d) {
  strlcpy(d->folder, "/tmp/stream-services-XXXXXX", sizeof d->folder);
  CHECK(mkdtemp(d->folder));
  snprintf(d->cache, sizeof d->cache, "%s/spotify-audio", d->folder);
  static const char *const PATHS[] = {"/resolve", "/client-token", "/login5", "/partner"};
  for (int i = 0; i < 4; i++) snprintf(d->urls[i], sizeof d->urls[i], "%s%s", d->world->base, PATHS[i]);
}

static Device device_open(void) {
  Device d = {.world = world_open(0, 0), .http = aza_http_new("Stream/2.0")};
  device_places(&d);
  return d;
}

static void device_connects(Device *d, uint64_t most, uint32_t second) {
  if (d->connect.end) d->connect.end(d->connect.context);
  d->servers = (StreamSpotifyServers){
      .resolver = d->urls[0], .client_token = d->urls[1], .login5 = d->urls[2], .partner = d->urls[3], .scheme = "http", .last_point = "127.0.0.1:9", .last_api = "127.0.0.1:9",
      .server_key = WORLD_PUBLIC, .second = second,
  };
  d->connect = stream_librespot_at(d->http, d->cache, most, &d->servers);
}

static void device_close(Device *d) {
  if (d->connect.end) d->connect.end(d->connect.context);
  world_close(d->world);
  aza_http_free(d->http);
  aza_arena_free(&d->arena);
  aza_remove_tree(d->folder);
}

static StreamSession *sign_in(Device *d) {
  StreamSession *session = NULL;
  AzaBuf saved = {0};
  AzaError error = {0};
  CHECK_INT(d->connect.connect(d->connect.context, &(StreamLogin){.token = "good"}, "a-device", &session, &saved, NULL, &error), STREAM_WELCOME);
  CHECK_STR(aza_str(error.message), "");
  CHECK_STR(aza_all(&saved), "{\"username\":\"aiden\",\"auth_type\":1,\"auth_data\":\"AXNhdmVkAGJsb2I=\"}");
  aza_free(&saved);
  if (!session) exit(1);
  return session;
}

static uint8_t *song_bytes(uint32_t number, uint32_t format) {
  uint8_t *bytes = aza_alloc(WORLD_AUDIO);
  world_audio(number, format, bytes);
  return bytes;
}

// ---- signing in -------------------------------------------------------------------------------------------------------

static StreamRefusal try_login(Device *d, StreamLogin login, const char *says) {
  StreamSession *session = NULL;
  AzaBuf saved = {0};
  AzaError error = {0};
  StreamRefusal came = d->connect.connect(d->connect.context, &login, "a-device", &session, &saved, NULL, &error);
  CHECK((came == STREAM_WELCOME) == (session != NULL));
  CHECK((came == STREAM_WELCOME) == (saved.length > 0));
  if (says) CHECK_STR(aza_str(error.message), says);
  if (session) session->drop(session);
  aza_free(&saved);
  return came;
}

static void logins(void) {
  Device d = device_open();
  device_connects(&d, 1 << 24, 1000);
  const char *again = "Spotify didn't accept the playback sign-in. Sign in again to approve playback.";
  const char *paid = "Playback needs Spotify Premium.";
  CHECK_INT(try_login(&d, (StreamLogin){.token = "good"}, ""), STREAM_WELCOME);
  CHECK_INT(world_asked(d.world, "AP login"), 2);
  CHECK_INT(try_login(&d, (StreamLogin){.saved = "{\"username\":\"aiden\",\"auth_type\":1,\"auth_data\":\"AXNhdmVkAGJsb2I=\"}"}, ""), STREAM_WELCOME);
  CHECK_INT(world_asked(d.world, "AP login"), 3);
  CHECK_INT(try_login(&d, (StreamLogin){.saved = "{\"username\":\"aiden\",\"auth_type\":1,\"encoded_auth_blob\":\"AXNhdmVkAGJsb2I=\",\"more\":1}"}, ""), STREAM_WELCOME);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "bad"}, again), STREAM_REFUSED_LOGIN);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "invalid"}, again), STREAM_REFUSED_LOGIN);
  CHECK_INT(try_login(&d, (StreamLogin){.saved = "not json"}, again), STREAM_REFUSED_LOGIN);
  CHECK_INT(try_login(&d, (StreamLogin){.saved = "{\"auth_type\":9,\"auth_data\":\"\"}"}, again), STREAM_REFUSED_LOGIN);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "unpaid"}, paid), STREAM_REFUSED_PREMIUM);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "free"}, paid), STREAM_REFUSED_PREMIUM);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "abroad"}, "Couldn't reach Spotify's streaming servers (Permission denied { Login failed with reason: Travel restriction })."),
            STREAM_UNREACHABLE);
  // Sent on, or cut off: the next access point.
  d.world->try_another = 1;
  d.world->lost_login = 1;
  CHECK_INT(try_login(&d, (StreamLogin){.token = "good"}, ""), STREAM_WELCOME);
  d.world->try_another = 6;
  CHECK_INT(try_login(&d, (StreamLogin){.token = "good"}, "Spotify's streaming servers turned the app away. Try again in a minute."), STREAM_UNREACHABLE);
  CHECK_INT(d.world->try_another, 0);
  // Somebody else's key.
  uint8_t other[STREAM_RSA];
  memcpy(other, WORLD_PUBLIC, sizeof other);
  other[200] ^= 1;
  d.servers.server_key = other;
  StreamConnect stranger = stream_librespot_at(d.http, d.cache, 1 << 24, &d.servers);
  StreamSession *session;
  AzaBuf saved = {0};
  AzaError error = {0};
  CHECK_INT(stranger.connect(stranger.context, &(StreamLogin){.token = "good"}, "a-device", &session, &saved, NULL, &error), STREAM_UNREACHABLE);
  CHECK_STR(aza_str(error.message), "Couldn't reach Spotify's streaming servers (server key verification failed).");
  CHECK_INT(error.problem, AZA_NO_NETWORK);
  stranger.end(stranger.context);
  d.world->offline = true;
  world_forget(d.world);
  CHECK_INT(try_login(&d, (StreamLogin){.token = "good"}, "Couldn't reach Spotify's streaming servers (Connection refused)."), STREAM_UNREACHABLE);
  device_close(&d);
}

typedef struct {
  AzaCancel *cancel;
  uint32_t after;
} Later;

static void cancel_after(void *context) {
  Later *later = context;
  aza_sleep(NULL, later->after);
  aza_cancel(later->cancel);
}

static void cancelled_login(void) {
  // Somebody who listens and never says a word.
  uint16_t port = 0;
  int silent = world_listen(&port);
  char point[32];
  snprintf(point, sizeof point, "127.0.0.1:%u", port);
  AzaHttp *http = aza_http_new("Stream/2.0");
  char folder[] = "/tmp/stream-services-XXXXXX";
  CHECK(mkdtemp(folder));
  StreamConnect connect = stream_librespot(http, folder, 1 << 20, point);
  Later later = {aza_cancel_new(NULL), 50};
  AzaThread *thread = aza_thread_new("cancel", AZA_QUICK, cancel_after, &later);
  StreamSession *session;
  AzaBuf saved = {0};
  AzaError error = {0};
  uint64_t since = aza_ticks_ms();
  CHECK_INT(connect.connect(connect.context, &(StreamLogin){.token = "good"}, "a-device", &session, &saved, later.cancel, &error), STREAM_UNREACHABLE);
  CHECK_INT(error.problem, AZA_CANCELLED);
  CHECK(aza_ticks_ms() - since < 2000);
  aza_thread_join(thread);
  aza_cancel_drop(later.cancel);
  connect.end(connect.context);
  aza_http_free(http);
  aza_remove_tree(folder);
  close(silent);
}

// ---- songs ----------------------------------------------------------------------------------------------------------------

static bool read_whole(StreamBytes *bytes, const uint8_t *want, size_t length, AzaError *error) {
  uint8_t *got = aza_alloc(length + 1);
  size_t at = 0;
  uint64_t state = length;
  while (at <= length) {
    size_t some = 1 + world_dice(&state) % 50000;
    ptrdiff_t n = bytes->read(bytes, got + at, some < length + 1 - at ? some : length + 1 - at, error);
    if (n <= 0) break;
    at += (size_t)n;
  }
  bool same = at == length && memcmp(got, want, length) == 0;
  free(got);
  return same;
}

static void songs(void) {
  Device d = device_open();
  device_connects(&d, 1 << 24, 1000);
  StreamSession *s = sign_in(&d);
  uint8_t *want = song_bytes(1, 2);
  const size_t length = WORLD_AUDIO - WORLD_HEADER;
  AzaError error = {0};
  StreamOpened opened;
  CHECK(s->open(s, world_id("track", 1), true, &opened, NULL, &error));
  CHECK_STR(aza_str(error.message), "");
  CHECK_STR(aza_str(opened.extension), "ogg");
  CHECK(fabsf(opened.gain.factor - 0.473151f) < 1e-4);
  CHECK_INT(opened.bytes->length(opened.bytes), length);
  // As a decoder does: a little, the end, and back; then anywhere.
  uint8_t some[4096];
  CHECK(opened.bytes->read(opened.bytes, some, 27, &error) == 27 && memcmp(some, "OggS", 4) == 0);
  uint64_t state = 1;
  for (int i = 0; i < 64; i++) {
    uint64_t at = i == 0 ? length - 100 : world_dice(&state) % length;
    CHECK(opened.bytes->seek(opened.bytes, at));
    ptrdiff_t n = opened.bytes->read(opened.bytes, some, sizeof some, &error);
    CHECK(n > 0 && memcmp(some, want + WORLD_HEADER + at, (size_t)n) == 0);
  }
  CHECK(opened.bytes->seek(opened.bytes, length + 5));
  CHECK_INT(opened.bytes->read(opened.bytes, some, 16, &error), 0);
  CHECK(opened.bytes->seek(opened.bytes, 0));
  CHECK(read_whole(opened.bytes, want + WORLD_HEADER, length, &error));
  opened.bytes->close(opened.bytes);
  // It's kept: the second time nothing of it is fetched, though its key is.
  aza_sleep(NULL, 100);
  world_forget(d.world);
  CHECK(s->open(s, world_id("track", 1), false, &opened, NULL, &error));
  CHECK(opened.gain.factor == 1);
  CHECK(read_whole(opened.bytes, want + WORLD_HEADER, length, &error));
  opened.bytes->close(opened.bytes);
  CHECK_INT(world_asked(d.world, "cdn "), 0);
  CHECK_INT(world_asked(d.world, "AP key"), 1);
  // Another release of it, since the first of them is for another country and the second isn't out.
  CHECK(s->open(s, world_id("track", 2), false, &opened, NULL, &error));
  uint8_t *other = song_bytes(5, 2);
  CHECK(read_whole(opened.bytes, other + WORLD_HEADER, length, &error));
  opened.bytes->close(opened.bytes);
  free(other);
  // A podcast has no key, and no page of Spotify's before it.
  CHECK(s->open(s, world_id("episode", 1000), true, &opened, NULL, &error));
  CHECK_STR(aza_str(opened.extension), "mp3");
  CHECK(opened.gain.factor == 1);
  uint8_t *podcast = song_bytes(1000, 6);
  CHECK(read_whole(opened.bytes, podcast, WORLD_AUDIO, &error));
  opened.bytes->close(opened.bytes);
  free(podcast);
  static const struct {
    const char *kind;
    uint32_t number;
    const char *says;
  } REFUSED[] = {{"track", 3, "this song is unavailable on Spotify"}, {"track", 4, "this song is unavailable on Spotify"}, {"track", 9999, "Spotify's servers answered 404"},
                 {"album", 1, "this can't be played"}};
  for (size_t i = 0; i < 4; i++) {
    AzaError why = {0};
    CHECK(!s->open(s, world_id(REFUSED[i].kind, REFUSED[i].number), false, &opened, NULL, &why));
    CHECK_STR(aza_str(why.message), REFUSED[i].says);
    CHECK(why.problem != AZA_NO_NETWORK);
  }
  free(want);
  s->drop(s);
  device_close(&d);
}

static void rough_ways(void) {
  Device d = device_open();
  device_connects(&d, 1 << 24, 1000);
  StreamSession *s = sign_in(&d);
  const size_t length = WORLD_AUDIO - WORLD_HEADER;
  StreamOpened opened;
  // Turned down, and then not.
  d.world->refused_keys = 1;
  AzaError error = {0};
  CHECK(!s->open(s, world_id("track", 110), false, &opened, NULL, &error));
  CHECK_INT(error.problem, AZA_REFUSED);
  CHECK_STR(aza_str(error.message), "Spotify turned down the audio key");
  // Broken off, busy, out of date: it goes on where it was.
  d.world->broken = 2;
  d.world->busy_429 = 2;
  d.world->unwell_503 = 4;
  d.world->slow_ms = 20;
  error = (AzaError){0};
  if (!s->open(s, world_id("track", 113), false, &opened, NULL, &error)) abort();
  d.world->expired = 2;
  uint8_t *want = song_bytes(113, 2);
  CHECK(read_whole(opened.bytes, want + WORLD_HEADER, length, &error));
  CHECK_STR(aza_str(error.message), "");
  opened.bytes->close(opened.bytes);
  free(want);
  CHECK_INT(d.world->broken + d.world->busy_429 + d.world->expired + d.world->unwell_503, 0);
  // Slow: whoever cancels isn't kept waiting.
  d.world->slow_ms = 200;
  Later later = {aza_cancel_new(NULL), 300};
  if (!s->open(s, world_id("track", 111), false, &opened, later.cancel, &error)) abort();
  CHECK(opened.bytes->seek(opened.bytes, length - 10));
  AzaThread *thread = aza_thread_new("cancel", AZA_QUICK, cancel_after, &later);
  uint8_t some[16];
  uint64_t since = aza_ticks_ms();
  ptrdiff_t n;
  while ((n = opened.bytes->read(opened.bytes, some, 16, &error)) > 0) opened.bytes->seek(opened.bytes, world_dice(&since) % length);
  CHECK_INT(n, -1);
  CHECK_INT(error.problem, AZA_CANCELLED);
  aza_thread_join(thread);
  since = aza_ticks_ms();
  opened.bytes->close(opened.bytes);
  CHECK(aza_ticks_ms() - since < 1000);
  aza_cancel_drop(later.cancel);
  d.world->slow_ms = 0;
  // Once the line is gone, it's the way there that is.
  CHECK(s->is_live(s));
  world_hang_up(d.world);
  for (int i = 0; i < 200 && s->is_live(s); i++) aza_sleep(NULL, 10);
  CHECK(!s->is_live(s));
  error = (AzaError){0};
  CHECK(!s->open(s, world_id("track", 112), false, &opened, NULL, &error));
  CHECK_INT(error.problem, AZA_NO_NETWORK);
  CHECK_STR(aza_str(error.message), "lost the connection to Spotify");
  s->drop(s);
  device_close(&d);
}

static void until_here(StreamSession *s, uint32_t number) {
  for (int i = 0; i < 1600 && !s->here(s, world_id("track", number)); i++) aza_sleep(NULL, 5);
  CHECK(s->here(s, world_id("track", number)));
}

static void ahead_and_kept(void) {
  Device d = device_open();
  // Room for two songs.
  device_connects(&d, 2 * WORLD_AUDIO, 1000);
  StreamSession *s = sign_in(&d);
  StreamOpened opened;
  AzaError error = {0};
  s->prepare(s, world_id("track", 120));
  until_here(s, 120);
  world_forget(d.world);
  CHECK(s->open(s, world_id("track", 120), false, &opened, NULL, &error));
  CHECK_INT(world_asked(d.world, "extended-metadata"), 0);
  uint8_t *want = song_bytes(120, 2);
  CHECK(read_whole(opened.bytes, want + WORLD_HEADER, WORLD_AUDIO - WORLD_HEADER, &error));
  opened.bytes->close(opened.bytes);
  // One that is only expected keeps out of the way of the next, and either is there when it's played.
  world_forget(d.world);
  s->prepare(s, world_id("track", 125));
  s->expect(s, world_id("track", 126));
  until_here(s, 125);
  until_here(s, 126);
  world_forget(d.world);
  CHECK(s->open(s, world_id("track", 126), false, &opened, NULL, &error));
  CHECK_INT(world_asked(d.world, "extended-metadata"), 0);
  opened.bytes->close(opened.bytes);
  // With 60 ms for every answer, as from another continent: what was expected is there at once, what wasn't takes them all.
  d.world->slow_ms = 60;
  uint64_t since = aza_ticks_ms();
  CHECK(s->open(s, world_id("track", 127), false, &opened, NULL, &error));
  uint64_t cold = aza_ticks_ms() - since;
  opened.bytes->close(opened.bytes);
  s->expect(s, world_id("track", 128));
  until_here(s, 128);
  since = aza_ticks_ms();
  CHECK(s->open(s, world_id("track", 128), false, &opened, NULL, &error));
  uint64_t warm = aza_ticks_ms() - since;
  opened.bytes->close(opened.bytes);
  d.world->slow_ms = 0;
  printf("     a song opens in %llu ms, one that was expected in %llu\n", cold, warm);
  CHECK(warm < cold);
  // As a file: a plain Ogg one, without Spotify's page.
  char to[128];
  snprintf(to, sizeof to, "%s/song.ogg", d.folder);
  float db = 0;
  float peak = 0;
  for (uint32_t number = 120; number < 124; number++) {
    CHECK(s->save(s, world_id("track", number), to, NULL, NULL, &db, &peak, NULL, &error));
    CHECK(db == -6.5f && peak == 0.9f);
  }
  AzaBuf file = {0};
  CHECK(aza_read_file(&file, to, &error));
  free(want);
  want = song_bytes(123, 2);
  CHECK(file.length == WORLD_AUDIO - WORLD_HEADER && memcmp(file.at, want + WORLD_HEADER, file.length) == 0);
  aza_free(&file);
  free(want);
  error = (AzaError){0};
  CHECK(!s->save(s, world_id("episode", 1000), to, NULL, NULL, &db, &peak, NULL, &error));
  CHECK_STR(aza_str(error.message), "no Vorbis audio for this song");
  // One that is never opened is let go of with the session.
  s->prepare(s, world_id("track", 130));
  s->prepare(s, world_id("track", 131));
  s->drop(s);
  // The two played last are there, and nothing else.
  StreamSongCache *cache = stream_song_cache_new(d.cache, 2 * WORLD_AUDIO, NULL);
  static const uint32_t THERE[] = {123, 122, 120, 121};
  int there = 0;
  for (int i = 0; i < 4; i++) {
    StreamFileId id = {{0xf1, 2}};
    aza_put_be32(id.bytes + 16, THERE[i]);
    int opened_file = stream_song_cache_open(cache, &id);
    if (opened_file >= 0) close(opened_file);
    if (opened_file >= 0) there++;
    if (i > 1) CHECK(opened_file < 0);
  }
  CHECK(there >= 1);
  stream_song_cache_free(cache);
  device_close(&d);
}

static void pings(void) {
  Device d = device_open();
  device_connects(&d, 1 << 24, 8);
  // A second takes 8 ms: a pong every half second.
  StreamSession *s = NULL;
  AzaBuf saved = {0};
  AzaError error = {0};
  for (int i = 0; i < 16 && !s; i++) {
    error = (AzaError){0};
    aza_clear(&saved);
    d.connect.connect(d.connect.context, &(StreamLogin){.token = "good"}, "a-device", &s, &saved, NULL, &error);
  }
  CHECK(s);
  aza_free(&saved);
  if (s) {
    // A key that never comes counts as turned down.
    StreamOpened opened;
    d.world->no_keys = 1;
    CHECK(!s->open(s, world_id("track", 110), false, &opened, NULL, &error));
    CHECK_INT(error.problem, AZA_REFUSED);
    for (int i = 0; i < 400 && !world_asked(d.world, "AP pong 4"); i++) aza_sleep(NULL, 10);
    aza_sleep(NULL, 100);
    CHECK(s->is_live(s));
    d.world->silent_pings = 1;
    for (int i = 0; i < 400 && s->is_live(s); i++) aza_sleep(NULL, 10);
    CHECK(!s->is_live(s));
    s->drop(s);
  }
  device_close(&d);
}

// ---- the same as the Rust core -------------------------------------------------------------------------------------------------

static AzaStr vectors(AzaArena *arena, const char *name) {
  AzaBuf file = {0};
  AzaStr path = aza_put_format(arena, "%.*s/services/%s", (int)(strrchr(__FILE__, '/') - __FILE__), __FILE__, name);
  AzaError error = {0};
  CHECK(aza_read_file(&file, path.at, &error));
  AzaStr text = aza_put_str(arena, aza_all(&file));
  aza_free(&file);
  return text;
}

static void say_song(AzaBuf *told, StreamSession *s, const char *kind, uint32_t number) {
  StreamOpened opened;
  AzaError error = {0};
  if (!s->open(s, world_id(kind, number), true, &opened, NULL, &error)) return aza_add_format(told, "%s %u: %s\n", kind, number, error.message);
  uint64_t length = opened.bytes->length(opened.bytes);
  uint8_t *bytes = aza_alloc(length);
  uint64_t at = 0;
  while (at < length) {
    ptrdiff_t n = opened.bytes->read(opened.bytes, bytes + at, length - at, &error);
    if (n <= 0) break;
    at += (uint64_t)n;
  }
  opened.bytes->close(opened.bytes);
  uint8_t digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(bytes, (CC_LONG)at, digest);
  free(bytes);
  AzaBuf hex = world_hex(aza_bytes(digest, sizeof digest));
  aza_add_format(told, "%s %u: %s %llu %s\n", kind, number, opened.extension, length, hex.at);
  aza_free(&hex);
}

// Everything a session does, once.
static void tour(StreamSession *s, AzaBuf *told) {
  AzaArena arena = {0};
  AzaJsonOut out = {.buf = told};
  say_song(told, s, "track", 1);
  say_song(told, s, "track", 2);
  say_song(told, s, "episode", 1000);
  StreamStreamedList rows;
  StreamId recent[] = {world_id("track", 100)};
  CHECK(s->follow_on(s, &arena, stream_id("spotify:playlist:37i9dQZF1DWSw8liJZcPOI"), recent, 1, &rows, NULL, NULL));
  tell_rows(&out, &rows);
  StreamShow show;
  CHECK(s->show(s, &arena, world_id("show", 50), &show, NULL, NULL));
  aza_add_byte(told, '\n');
  out.more = false;
  tell_item(&out, &show.item);
  aza_json_put_text(&out, show.description);
  for (size_t i = 0; i < show.episodes.count; i++) tell_episode(&out, &show.episodes.items[i]);
  const char *name;
  CHECK(s->playlist(s, &arena, stream_id("spotify:user:me:playlist:37i9dQZF1DWSw8liJZcPOI"), &name, &rows, NULL, NULL));
  aza_add_byte(told, '\n');
  out.more = false;
  aza_json_put_text(&out, name);
  tell_rows(&out, &rows);
  aza_add_byte(told, '\n');
  out.more = false;
  const AzaJson *v = s->ask(s, &arena, &stream_graph_search, AZA_STR("{\"searchTerm\":\"é\",\"limit\":10}"), NULL, NULL);
  aza_json_put(&out, v);
  v = s->lyrics(s, &arena, world_id("track", 1), NULL, NULL);
  aza_json_put(&out, v);
  aza_add_byte(told, '\n');
  aza_arena_free(&arena);
}

static int by_text(const void *a, const void *b) {
  return aza_compare(*(const AzaStr *)a, *(const AzaStr *)b);
}

// The world's log in order of the alphabet, as many go at once, without its ports, and of each file only the first range.
static AzaBuf settled(AzaArena *arena, AzaStr log, const char *base) {
  AZA_LIST(AzaStr) lines = {0};
  while (log.length) {
    AzaStr line = aza_split(&log, AZA_STR("\n"));
    if (!line.length || (aza_starts(line, AZA_STR("cdn ")) && !aza_same(line, AZA_STR("cdn bytes=0-65535")))) continue;
    AZA_PUSH(&lines, line);
  }
  if (lines.count) qsort(lines.items, lines.count, sizeof(AzaStr), by_text);
  AzaBuf all = {0};
  for (size_t i = 0; i < lines.count; i++) {
    AzaStr line = lines.items[i];
    ptrdiff_t at = aza_find(line, aza_str(base));
    if (at >= 0) line = aza_put_format(arena, "%.*sBASE%.*s", (int)at, line.at, AZA_ARG(aza_from(line, (size_t)at + strlen(base))));
    aza_add(&all, line);
    aza_add_byte(&all, '\n');
  }
  free(lines.items);
  return all;
}

// `log`: the Rust core on the same tour with the same servers, what it was told and what it asked.
static void as_the_rust(void) {
  Device d = device_open();
  device_connects(&d, 1 << 24, 1000);
  StreamSession *s = sign_in(&d);
  AzaBuf told = {0};
  tour(s, &told);
  s->drop(s);
  AzaArena arena = {0};
  AzaStr theirs = vectors(&arena, "tour.txt");
  AzaStr found = aza_split(&theirs, AZA_STR("--- asked\n"));
  AzaBuf log = settled(&arena, aza_all(&d.world->log), d.world->base);
  AzaStr ours = aza_all(&told);
  int spared = 0;
  for (int i = 0; i < 2; i++) {
    AzaStr a = i ? aza_all(&log) : ours;
    AzaStr b = i ? theirs : found;
    while (a.length || b.length) {
      AzaStr x = aza_split(&a, AZA_STR("\n"));
      AzaStr y = aza_split(&b, AZA_STR("\n"));
      // Other releases of a song are looked for four at a time until one is found: the last of them may not have been asked for.
      for (; i && spared < 3 && !aza_same(x, y) && aza_starts(y, AZA_STR("POST /extended-metadata")); spared++) y = aza_split(&b, AZA_STR("\n"));
      // The Rust client leaves out what kind of body it sends to two of them.
      ptrdiff_t kind = aza_find(x, AZA_STR(" content-type:application/x-protobuf"));
      if (kind >= 0 && (aza_starts(x, AZA_STR("POST /client-token")) || aza_starts(x, AZA_STR("POST /login5"))))
        x = aza_put_format(&arena, "%.*s%.*s", (int)kind, x.at, AZA_ARG(aza_from(x, (size_t)kind + 36)));
      CHECK_STR(x, aza_put_text(&arena, y));
    }
  }
  aza_free(&log);
  aza_free(&told);
  aza_arena_free(&arena);
  device_close(&d);
}

#include "tests/services/vectors.h"
#include "tests/services/web.h"
#include "tests/services/fuzz.h"

// For the Rust core to go on its tour: `services serve <port> <port>`, until it's told to stop.
static int serve(uint16_t http, uint16_t point) {
  World *w = world_open(http, point);
  printf("ready\n");
  fflush(stdout);
  char line[16];
  if (fgets(line, sizeof line, stdin)) {
    AzaArena arena = {0};
    AzaBuf log = settled(&arena, aza_all(&w->log), w->base);
    fwrite(log.at, 1, log.length, stdout);
    aza_free(&log);
    aza_arena_free(&arena);
  }
  world_close(w);
  return 0;
}

static double seconds(void) {
  return (double)clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1e9;
}

static void say_times(const char *who, double opening, double whole) {
  struct rusage used;
  getrusage(RUSAGE_SELF, &used);
  double cpu = (double)(used.ru_utime.tv_sec + used.ru_stime.tv_sec) + (double)(used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1e6;
  printf("%s: %.1f ms until a song can be read, %.1f ms until it's whole, %.0f ms of CPU in all, %ld MB\n", who, opening * 1000, whole * 1000, cpu * 1000, used.ru_maxrss >> 20);
}

// 24 songs from a world of another process, as `services-oracle time` asks for them.
static int time_songs(uint16_t port) {
  const uint32_t SONGS = 24;
  World away = {.http_port = port};
  snprintf(away.base, sizeof away.base, "http://127.0.0.1:%u", port);
  Device d = {.world = &away, .http = aza_http_new("Stream/2.0")};
  device_places(&d);
  device_connects(&d, 1 << 30, 1000);
  StreamSession *s = sign_in(&d);
  double opening = 0;
  double whole = 0;
  uint8_t *bytes = aza_alloc(WORLD_AUDIO);
  for (uint32_t i = 0; i < SONGS; i++) {
    StreamOpened opened;
    AzaError error = {0};
    double since = seconds();
    if (!s->open(s, world_id("track", 300 + i), true, &opened, NULL, &error)) abort();
    opening += seconds() - since;
    while (opened.bytes->read(opened.bytes, bytes, 1 << 15, &error) > 0) {
    }
    whole += seconds() - since;
    opened.bytes->close(opened.bytes);
  }
  s->drop(s);
  say_times("C", opening / SONGS, whole / SONGS);
  aza_remove_tree(d.folder);
  return 0;
}

// One of them, or all: `services songs`. `vectors`: those that the Rust core wrote answers for.
static bool chosen(const char *test, int count, char **words) {
  static const char *const VECTORS[] = {"primitives", "ids_and_credentials", "found_in_protobuf", "cdn_addresses", "found_in_json", "lyrics_of_all_kinds"};
  if (count < 2 || strcmp(words[1], test) == 0) return true;
  for (size_t i = 0; i < sizeof VECTORS / sizeof *VECTORS; i++) {
    if (strcmp(words[1], "vectors") == 0 && strcmp(VECTORS[i], test) == 0) return true;
  }
  return false;
}

#define RUN_CHOSEN(test) \
  if (chosen(#test, count, words)) RUN(test)

int main(int count, char **words) {
  if (count == 3 && strcmp(words[1], "time") == 0) return time_songs((uint16_t)atoi(words[2]));
  if (count == 4 && strcmp(words[1], "serve") == 0) return serve((uint16_t)atoi(words[2]), (uint16_t)atoi(words[3]));
  RUN_CHOSEN(primitives);
  RUN_CHOSEN(ids_and_credentials);
  RUN_CHOSEN(found_in_protobuf);
  RUN_CHOSEN(cdn_addresses);
  RUN_CHOSEN(found_in_json);
  RUN_CHOSEN(lyrics_of_all_kinds);
  RUN_CHOSEN(logins);
  RUN_CHOSEN(cancelled_login);
  RUN_CHOSEN(songs);
  RUN_CHOSEN(rough_ways);
  RUN_CHOSEN(ahead_and_kept);
  RUN_CHOSEN(pings);
  RUN_CHOSEN(as_the_rust);
  RUN_CHOSEN(web_api);
  RUN_CHOSEN(approval);
  RUN_CHOSEN(soundcloud);
  RUN_CHOSEN(last_fm);
  RUN_CHOSEN(lrclib);
  RUN_CHOSEN(old_node);
  RUN_CHOSEN(any_bytes);
  return DONE();
}
