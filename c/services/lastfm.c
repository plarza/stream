#include "inside.h"

#include <CommonCrypto/CommonDigest.h>

typedef struct {
  const char *name;
  AzaStr value;
} Pair;
typedef struct {
  AzaArena arena;
  AZA_LIST(Pair) pairs;
} Pairs;

static void add(Pairs *pairs, const char *name, AzaStr value) {
  AZA_PUSH(&pairs->pairs, ((Pair){name, value.at ? value : AZA_STR("")}));
}

static void add_number(Pairs *pairs, const char *name, int64_t n) {
  add(pairs, name, aza_put_format(&pairs->arena, "%lld", n));
}

static int by_name(const void *a, const void *b) {
  return strcmp(((const Pair *)a)->name, ((const Pair *)b)->name);
}

// Last.fm's signature: every name and value in the order of the names, then the secret, in MD5.
static AzaStr sign(Pairs *pairs, const char *secret) {
  AzaBuf all = {0};
  for (size_t i = 0; i < pairs->pairs.count; i++) {
    aza_add_text(&all, pairs->pairs.items[i].name);
    aza_add(&all, pairs->pairs.items[i].value);
  }
  aza_add_text(&all, secret);
  uint8_t digest[CC_MD5_DIGEST_LENGTH];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  CC_MD5(all.at, (CC_LONG)all.length, digest);
#pragma clang diagnostic pop
  aza_clear(&all);
  aza_add_hex(&all, aza_bytes(digest, sizeof digest));
  AzaStr signature = aza_put_str(&pairs->arena, aza_all(&all));
  aza_free(&all);
  return signature;
}

// And lets go of `pairs`.
static const AzaJson *call(AzaHttp *http, const StreamLastFm *lastfm, AzaArena *arena, const char *method, Pairs *pairs, bool post, AzaCancel *cancel, AzaError *error) {
  add(pairs, "method", aza_str(method));
  add(pairs, "api_key", aza_str(lastfm->key));
  qsort(pairs->pairs.items, pairs->pairs.count, sizeof(Pair), by_name);
  add(pairs, "api_sig", sign(pairs, lastfm->secret));
  add(pairs, "format", AZA_STR("json"));
  AzaBuf form = {0};
  for (size_t i = 0; i < pairs->pairs.count; i++) aza_add_pair(&form, pairs->pairs.items[i].name, pairs->pairs.items[i].value);
  free(pairs->pairs.items);
  aza_arena_free(&pairs->arena);
  const char *address = lastfm->address ? lastfm->address : "https://ws.audioscrobbler.com/2.0/";
  AzaHeader headers[] = {{"Content-Type", "application/x-www-form-urlencoded"}};
  AzaAsk ask = {.url = address, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  if (post) {
    ask.headers = headers;
    ask.header_count = 1;
    ask.body = aza_all(&form);
  } else {
    ask.url = aza_put_format(arena, "%s?%s", address, form.at).at;
  }
  AzaAnswer answer;
  const AzaJson *v = NULL;
  if (aza_http(http, &ask, &answer, error)) v = aza_json_read(arena, aza_all(&answer.body), error);
  aza_answer_free(&answer);
  aza_free(&form);
  const AzaJson *code = aza_json_get(v, "error");
  int64_t number = aza_json_int(code, 0);
  if (!v || !aza_json_is(code, AZA_NUMBER) || (number == 0 && !aza_same(code->text, AZA_STR("0")))) return v;
  if (error && error->problem == AZA_OK) error->status = (int)number;
  aza_fail(error, AZA_REFUSED, "Last.fm error %lld: %.*s", number, AZA_ARG(aza_json_str(aza_json_get(v, "message"))));
  return NULL;
}

bool stream_lastfm_begin(AzaHttp *http, const StreamLastFm *lastfm, AzaBuf *token, AzaBuf *url, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  Pairs pairs = {0};
  const AzaJson *v = call(http, lastfm, &arena, "auth.getToken", &pairs, false, cancel, error);
  AzaStr given = aza_json_str(aza_json_get(v, "token"));
  if (given.at) {
    aza_add(token, given);
    aza_add_format(url, "https://www.last.fm/api/auth/?api_key=%s&token=%.*s", lastfm->key, AZA_ARG(given));
  }
  bool good = given.at || aza_fail(error, AZA_FAILED, "no token");
  aza_arena_free(&arena);
  return good;
}

bool stream_lastfm_finish(AzaHttp *http, const StreamLastFm *lastfm, const char *token, AzaBuf *session, AzaBuf *name, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  Pairs pairs = {0};
  add(&pairs, "token", aza_str(token));
  const AzaJson *v = call(http, lastfm, &arena, "auth.getSession", &pairs, false, cancel, error);
  AzaStr key = aza_json_str_at(v, "session.key");
  if (key.at) {
    aza_add(session, key);
    aza_add(name, aza_json_str_at(v, "session.name"));
  }
  bool good = key.at || aza_fail(error, AZA_FAILED, "not approved yet");
  aza_arena_free(&arena);
  return good;
}

static bool post(AzaHttp *http, const StreamLastFm *lastfm, const char *method, Pairs *pairs, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  bool good = call(http, lastfm, &arena, method, pairs, true, cancel, error);
  aza_arena_free(&arena);
  return good;
}

bool stream_lastfm_now_playing(AzaHttp *http, const StreamLastFm *lastfm, const char *session, const StreamScrobble *song, AzaCancel *cancel, AzaError *error) {
  Pairs pairs = {0};
  add(&pairs, "sk", aza_str(session));
  add(&pairs, "artist", aza_str(song->artist));
  add(&pairs, "track", aza_str(song->track));
  add(&pairs, "album", aza_str(song->album));
  add_number(&pairs, "duration", song->seconds);
  return post(http, lastfm, "track.updateNowPlaying", &pairs, cancel, error);
}

bool stream_lastfm_scrobble(AzaHttp *http, const StreamLastFm *lastfm, const char *session, const StreamScrobble *songs, size_t count, AzaCancel *cancel, AzaError *error) {
  enum { AT_ONCE = 50 };
  Pairs pairs = {0};
  add(&pairs, "sk", aza_str(session));
  for (size_t i = 0; i < count && i < AT_ONCE; i++) {
    const StreamScrobble *song = &songs[i];
    add(&pairs, aza_put_format(&pairs.arena, "artist[%zu]", i).at, aza_str(song->artist));
    add(&pairs, aza_put_format(&pairs.arena, "track[%zu]", i).at, aza_str(song->track));
    add(&pairs, aza_put_format(&pairs.arena, "album[%zu]", i).at, aza_str(song->album));
    add_number(&pairs, aza_put_format(&pairs.arena, "timestamp[%zu]", i).at, song->at);
    add_number(&pairs, aza_put_format(&pairs.arena, "duration[%zu]", i).at, song->seconds);
  }
  return post(http, lastfm, "track.scrobble", &pairs, cancel, error);
}
