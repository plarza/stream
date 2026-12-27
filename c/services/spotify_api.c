#include "spotify.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <time.h>

#define CLIENT_VERSION "1.2.52.442"
#define AGENT "Spotify/124200290 OSX/0 (librespot-0.8.0)"
#define PROTOBUF "application/x-protobuf"

// The longest a server of these may say nothing.
enum { QUIET_MS = 1 << 14 };

// ---- asking -----------------------------------------------------------------------------------------------------

// "spotify.com" of "a.b.spotify.com:443": what is allowed is counted for all of it together.
static void domain_of(const char *url, char domain[static 64]) {
  AzaStr host = aza_str(url);
  ptrdiff_t at = aza_find(host, AZA_STR("://"));
  if (at >= 0) host = aza_from(host, (size_t)at + 3);
  size_t length = 0;
  while (length < host.length && !strchr("/:?#", host.at[length])) length++;
  size_t from = length;
  for (int dots = 0; from > 0; from--) {
    if (host.at[from - 1] == '.' && ++dots == 2) break;
  }
  size_t size = length - from < 63 ? length - from : 63;
  memcpy(domain, host.at + from, size);
  domain[size] = 0;
}

// Spotify says 30 seconds; how many calls in them is a guess. A server in trouble isn't asked without end.
static bool within_rate(StreamSpotify *spotify, const char *url) {
  enum { INTERVAL_MS = 30000, CALLS = 300, EACH_MS = INTERVAL_MS / CALLS, RATES = 16 };
  char domain[64];
  domain_of(url, domain);
  uint64_t now = aza_ticks_ms();
  pthread_mutex_lock(&spotify->rate_lock);
  StreamRate *rate = &spotify->rates[0];
  for (int i = 0; i < RATES; i++) {
    StreamRate *one = &spotify->rates[i];
    if (strcmp(one->domain, domain) == 0) {
      rate = one;
      break;
    }
    if (one->free_at < rate->free_at) rate = one;
  }
  if (strcmp(rate->domain, domain) != 0) {
    *rate = (StreamRate){0};
    strlcpy(rate->domain, domain, sizeof rate->domain);
  }
  bool within = rate->free_at <= now + EACH_MS * (CALLS - 1);
  if (within) rate->free_at = (rate->free_at > now ? rate->free_at : now) + EACH_MS;
  pthread_mutex_unlock(&spotify->rate_lock);
  return within;
}

static bool digits(AzaStr *text, size_t count, int64_t *n) {
  bool good = aza_uint(aza_upto(*text, count), (uint64_t *)n) && text->length >= count;
  *text = aza_from(*text, count);
  return good;
}

static bool mark(AzaStr *text, const char *any) {
  if (text->length == 0 || !strchr(any, text->at[0]) || !text->at[0]) return false;
  *text = aza_from(*text, 1);
  return true;
}

// "2026-01-02T03:04:05.123Z" in Unix ms.
static bool read_time(AzaStr text, int64_t *ms) {
  int64_t year;
  int64_t month;
  int64_t day;
  int64_t hour;
  int64_t minute;
  int64_t second;
  int64_t days;
  if (!digits(&text, 4, &year) || !mark(&text, "-") || !digits(&text, 2, &month) || !mark(&text, "-") || !digits(&text, 2, &day)) return false;
  if (!mark(&text, "T") || !digits(&text, 2, &hour) || !mark(&text, ":") || !digits(&text, 2, &minute) || !mark(&text, ":") || !digits(&text, 2, &second)) return false;
  int64_t thousandths = 0;
  if (mark(&text, ".,")) {
    int64_t worth = 100;
    if (!text.length) return false;
    for (; text.length && text.at[0] >= '0' && text.at[0] <= '9'; text = aza_from(text, 1), worth /= 10) thousandths += (text.at[0] - '0') * worth;
  }
  int64_t away = 0;
  if (!mark(&text, "Z")) {
    int64_t sign = text.length && text.at[0] == '-' ? -1 : 1;
    int64_t off_hour;
    int64_t off_minute = 0;
    if (!mark(&text, "+-") || !digits(&text, 2, &off_hour)) return false;
    mark(&text, ":");
    if (text.length && !digits(&text, 2, &off_minute)) return false;
    away = sign * (off_hour * 60 + off_minute);
  }
  if (text.length || hour > 23 || minute > 59 || second > 60 || !stream_day(year, month, day, &days)) return false;
  *ms = ((days * 1440 + hour * 60 + minute - away) * 60 + second) * 1000 + thousandths;
  return true;
}

int64_t stream_retry_after(const AzaAnswer *answer) {
  enum { LONGEST_MS = 10000 };
  int64_t wait = -1;
  int64_t then;
  const char *next = aza_header(answer, "x-ratelimit-next");
  const char *reset = aza_header(answer, "fastly-ratelimit-reset");
  const char *after = aza_header(answer, "retry-after");
  if (next) {
    if (read_time(aza_str(next), &then)) wait = then - aza_now_ms();
  } else if (reset) {
    if (aza_int(aza_str(reset), &then) && then > 0) wait = then - aza_now_ms();
  } else if (after) {
    if (aza_int(aza_str(after), &then) && then >= 0 && then <= LONGEST_MS) wait = then * 1000;
  }
  return wait <= LONGEST_MS ? wait : -1;
}

bool stream_spotify_http(StreamSpotify *spotify, AzaAsk *ask, AzaAnswer *answer, AzaError *error) {
  enum { MOST = 8 };
  AzaHeader headers[MOST + 1];
  size_t count = ask->header_count < MOST ? ask->header_count : MOST;
  if (count) memcpy(headers, ask->headers, count * sizeof *headers);
  headers[count] = (AzaHeader){"User-Agent", AGENT};
  AzaAsk named = *ask;
  named.headers = headers;
  named.header_count = count + 1;
  if (!named.quiet_ms) named.quiet_ms = QUIET_MS;
  for (;;) {
    *answer = (AzaAnswer){.length = -1};
    if (!within_rate(spotify, ask->url)) return aza_fail(error, AZA_REFUSED, "too many requests to Spotify at once");
    if (!aza_http(spotify->http, &named, answer, error)) return false;
    if (answer->status >= 200 && answer->status < 300) return true;
    int64_t wait = answer->status == 429 ? stream_retry_after(answer) : -1;
    if (wait < 0) break;
    aza_answer_free(answer);
    if (!aza_sleep(ask->cancel, (uint32_t)(wait * spotify->servers.second / 1000))) return aza_fail(error, AZA_CANCELLED, "cancelled");
  }
  if (error && error->problem == AZA_OK) error->status = answer->status;
  return aza_fail(error, AZA_REFUSED, "Spotify's servers answered %d", answer->status);
}

// ---- where its servers are ------------------------------------------------------------------------------------------

static bool read_place(AzaStr text, StreamPlace *place) {
  size_t colon = text.length;
  while (colon > 0 && text.at[colon - 1] != ':') colon--;
  uint64_t port;
  if (colon == 0 || !aza_uint(aza_from(text, colon), &port) || port > UINT16_MAX) return false;
  AzaStr host = aza_upto(text, colon - 1);
  if (host.length >= sizeof place->host) return false;
  *place = (StreamPlace){.port = (uint16_t)port};
  if (host.length) memcpy(place->host, host.at, host.length);
  return true;
}

static bool add_places(StreamPlaces *places, const AzaJson *list) {
  if (!aza_json_is(list, AZA_LISTED)) return false;
  AZA_EACH(item, list) {
    if (!aza_json_is(item, AZA_STRING)) return false;
  }
  AZA_EACH(item, list) {
    StreamPlace place;
    if (read_place(aza_json_str(item), &place)) AZA_PUSH(places, place);
  }
  return true;
}

static bool resolve(StreamSpotify *spotify, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  AzaStr url = aza_put_format(&arena, "%s/?type=accesspoint&type=dealer&type=spclient", spotify->servers.resolver);
  AzaAsk ask = {.url = url.at, .cancel = cancel};
  AzaAnswer answer;
  AzaError why = {0};
  spotify->access_points.count = 0;
  spotify->api_servers.count = 0;
  bool good = stream_spotify_http(spotify, &ask, &answer, &why);
  const AzaJson *v = good ? aza_json_read(&arena, aza_all(&answer.body), &why) : NULL;
  bool all = v && aza_json_is(aza_json_get(v, "dealer"), AZA_LISTED) && add_places(&spotify->access_points, aza_json_get(v, "accesspoint")) &&
             add_places(&spotify->api_servers, aza_json_get(v, "spclient"));
  aza_answer_free(&answer);
  aza_arena_free(&arena);
  if (why.problem == AZA_CANCELLED) return aza_failed_with(error, why);
  if (all && spotify->access_points.count && spotify->api_servers.count) return true;
  // These fail while those above are up, so they're only for when nothing else is known.
  aza_log("Spotify's servers couldn't all be looked up (%d)", why.status);
  StreamPlace place;
  if (read_place(aza_str(spotify->servers.last_point), &place)) AZA_PUSH(&spotify->access_points, place);
  if (read_place(aza_str(spotify->servers.last_api), &place)) AZA_PUSH(&spotify->api_servers, place);
  return (spotify->access_points.count && spotify->api_servers.count) || aza_fail(error, AZA_NO_NETWORK, "Spotify's servers can't be looked up");
}

// The next of them, best first, each once until all are looked up again.
static bool next_place(StreamSpotify *spotify, StreamPlaces *places, StreamPlace *place, AzaCancel *cancel, AzaError *error) {
  if (!stream_turn_take(spotify->resolving, cancel, error)) return false;
  bool none = spotify->access_points.count == 0 || spotify->api_servers.count == 0;
  bool good = !none || resolve(spotify, cancel, error);
  if (good) {
    *place = places->items[0];
    places->count--;
    memmove(places->items, places->items + 1, places->count * sizeof *places->items);
  }
  stream_turn_give(spotify->resolving);
  return good;
}

bool stream_spotify_access_point(StreamSpotify *spotify, StreamPlace *place, AzaCancel *cancel, AzaError *error) {
  if (!spotify->servers.access_point) return next_place(spotify, &spotify->access_points, place, cancel, error);
  return read_place(aza_str(spotify->servers.access_point), place) || aza_fail(error, AZA_FAILED, "not an address");
}

static bool api_server(StreamSpotify *spotify, StreamPlace *place, AzaCancel *cancel, AzaError *error) {
  pthread_mutex_lock(&spotify->lock);
  *place = spotify->api_server;
  pthread_mutex_unlock(&spotify->lock);
  if (place->host[0]) return true;
  if (!next_place(spotify, &spotify->api_servers, place, cancel, error)) return false;
  pthread_mutex_lock(&spotify->lock);
  spotify->api_server = *place;
  pthread_mutex_unlock(&spotify->lock);
  return true;
}

// Unless another request has gone on to the next one already.
static void leave_api_server(StreamSpotify *spotify, const StreamPlace *place) {
  pthread_mutex_lock(&spotify->lock);
  StreamPlace *now = &spotify->api_server;
  if (strcmp(now->host, place->host) == 0 && now->port == place->port) *now = (StreamPlace){0};
  pthread_mutex_unlock(&spotify->lock);
}

// ---- tokens ------------------------------------------------------------------------------------------------------------

static bool fresh(const StreamToken *token) {
  return token->text && token->until >= aza_now_ms();
}

// Good for so many seconds, less ten.
static void keep_token(StreamToken *token, AzaStr text, int32_t seconds, int32_t otherwise) {
  int64_t good_for = seconds < 0 ? otherwise : seconds;
  free(token->text);
  token->text = aza_text(text);
  token->until = aza_now_ms() + (good_for > 10 ? good_for - 10 : 0) * 1000;
}

static AzaStr post(StreamSpotify *spotify, AzaArena *arena, const char *url, AzaStr body, const char *client_token, AzaCancel *cancel, AzaError *error) {
  AzaHeader headers[] = {{"Accept", PROTOBUF}, {"Content-Type", PROTOBUF}, {"client-token", client_token}};
  AzaAsk ask = {.url = url, .headers = headers, .header_count = client_token ? 3 : 2, .body = body, .cancel = cancel};
  AzaAnswer answer;
  bool good = stream_spotify_http(spotify, &ask, &answer, error);
  AzaStr came = good ? aza_put_str(arena, aza_all(&answer.body)) : AZA_NONE;
  aza_answer_free(&answer);
  return came;
}

static AzaStr system_version(char version[static 32]) {
  size_t size = 32;
  if (sysctlbyname("kern.osproductversion", version, &size, NULL, 0) != 0) strlcpy(version, "0", 32);
  return aza_str(version);
}

static void put_client(AzaBuf *message, const char *device) {
  char version[32];
  AzaBuf mac = {0};
  stream_put_bytes(&mac, 1, system_version(version));
  stream_put_bytes(&mac, 2, AZA_STR("iMac21,1"));
  stream_put_bytes(&mac, 3, AZA_STR("aarch64"));
  AzaBuf platform = {0};
  stream_put_message(&platform, 3, &mac);
  AzaBuf connectivity = {0};
  stream_put_message(&connectivity, 1, &platform);
  if (device[0]) stream_put_bytes(&connectivity, 2, aza_str(device));
  AzaBuf client = {0};
  stream_put_bytes(&client, 1, AZA_STR(CLIENT_VERSION));
  stream_put_bytes(&client, 2, aza_str(stream_playback_client));
  stream_put_message(&client, 3, &connectivity);
  stream_put_number(message, 1, 1);
  stream_put_message(message, 2, &client);
}

typedef struct {
  uint32_t kind;
  AzaStr token;
  int32_t refresh_after;
  AzaStr state;
  bool challenged;
  int32_t length;
  AzaStr prefix;  // in hex
} ClientAnswer;
enum { GRANTED = 1, CHALLENGED = 2 };

static bool read_hashcash(AzaStr message, uint32_t length, uint32_t prefix, ClientAnswer *answer) {
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == length) answer->length = stream_proto_int(&p);
    if (p.tag == prefix) answer->prefix = p.bytes;
  }
  return !p.broken;
}

static bool read_challenge(AzaStr message, ClientAnswer *answer) {
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(4) && !read_hashcash(p.bytes, STREAM_NUMBER(1), STREAM_BYTES(2), answer)) return false;
  }
  return !p.broken;
}

static bool read_client_answer(AzaStr message, ClientAnswer *answer) {
  *answer = (ClientAnswer){.token = AZA_STR(""), .state = AZA_STR(""), .prefix = AZA_STR("")};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_NUMBER(1)) answer->kind = (uint32_t)p.number;
    if (p.tag != STREAM_BYTES(2) && p.tag != STREAM_BYTES(3)) continue;
    bool granted = p.tag == STREAM_BYTES(2);
    StreamProto in = stream_proto(p.bytes);
    while (stream_proto_next(&in)) {
      if (granted && in.tag == STREAM_BYTES(1)) answer->token = in.bytes;
      if (granted && in.tag == STREAM_NUMBER(3)) answer->refresh_after = stream_proto_int(&in);
      if (!granted && in.tag == STREAM_BYTES(1)) answer->state = in.bytes;
      if (!granted && in.tag == STREAM_BYTES(2) && !answer->challenged) {
        answer->challenged = true;
        if (!read_challenge(in.bytes, answer)) return false;
      }
    }
    if (in.broken) return false;
  }
  return !p.broken;
}

// The suffix in capitals, or false.
static bool solve_in_hex(const ClientAnswer *challenge, char hex[static 33], AzaCancel *cancel, AzaError *error) {
  AzaBuf prefix = {0};
  size_t length = challenge->prefix.length / 2;
  if (!aza_from_hex(challenge->prefix, aza_add_space(&prefix, length), length)) {
    aza_free(&prefix);
    return aza_fail(error, AZA_MALFORMED, "Spotify's challenge makes no sense");
  }
  uint8_t suffix[16];
  StreamSolved solved = stream_hashcash(AZA_STR(""), aza_all(&prefix), challenge->length, suffix, cancel);
  aza_free(&prefix);
  if (solved == STREAM_UNWANTED) return aza_fail(error, AZA_CANCELLED, "cancelled");
  for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02X", suffix[i]);
  return solved == STREAM_SOLVED;
}

static void put_solution(AzaBuf *message, AzaStr state, const char *hex) {
  AzaBuf hashcash = {0};
  stream_put_bytes(&hashcash, 1, aza_str(hex));
  AzaBuf answer = {0};
  stream_put_number(&answer, 1, 3);
  stream_put_message(&answer, 4, &hashcash);
  AzaBuf answers = {0};
  if (state.length) stream_put_bytes(&answers, 1, state);
  stream_put_message(&answers, 2, &answer);
  stream_put_number(message, 1, 2);
  stream_put_message(message, 3, &answers);
}

static bool ask_client_token(StreamSpotify *spotify, AzaArena *arena, AzaCancel *cancel, AzaError *error) {
  enum { TRIES = 3 };
  AzaBuf request = {0};
  put_client(&request, spotify->device);
  AzaStr message = post(spotify, arena, spotify->servers.client_token, aza_all(&request), NULL, cancel, error);
  for (int count = 1; message.at; count++) {
    ClientAnswer answer;
    if (!read_client_answer(message, &answer)) {
      aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
      break;
    }
    if (answer.kind == GRANTED) {
      keep_token(&spotify->client, answer.token, answer.refresh_after, 7200);
      aza_free(&request);
      return true;
    }
    if (answer.kind != CHALLENGED || !answer.challenged) {
      aza_fail(error, AZA_FAILED, "Spotify named this client nothing");
      break;
    }
    char hex[33];
    AzaError why = {0};
    message = AZA_NONE;
    if (solve_in_hex(&answer, hex, cancel, &why)) {
      AzaBuf solution = {0};
      put_solution(&solution, answer.state, hex);
      message = post(spotify, arena, spotify->servers.client_token, aza_all(&solution), NULL, cancel, &why);
      aza_free(&solution);
      if (message.at) continue;
    }
    if (why.problem == AZA_CANCELLED || why.problem == AZA_MALFORMED) {
      aza_failed_with(error, why);
      break;
    }
    if (count >= TRIES) {
      aza_fail(error, AZA_FAILED, "Unable to solve any of %d hash cash challenges", TRIES);
      break;
    }
    message = post(spotify, arena, spotify->servers.client_token, aza_all(&request), NULL, cancel, error);
  }
  aza_free(&request);
  return false;
}

bool stream_spotify_client_token(StreamSpotify *spotify, AzaArena *arena, const char **token, AzaCancel *cancel, AzaError *error) {
  if (!stream_turn_take(spotify->naming, cancel, error)) return false;
  bool good = fresh(&spotify->client) || ask_client_token(spotify, arena, cancel, error);
  if (good) *token = aza_put_text(arena, aza_str(spotify->client.text));
  stream_turn_give(spotify->naming);
  return good;
}

typedef struct {
  bool ok;
  AzaStr token;
  int32_t good_for;
  uint32_t error;  // where `has_error`
  bool has_error;
  bool has_challenges;
  AzaStr challenges;
  AzaStr context;
} LoginAnswer;

static bool read_login_answer(AzaStr message, LoginAnswer *answer) {
  *answer = (LoginAnswer){.token = AZA_STR(""), .context = AZA_STR("")};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(5)) answer->context = p.bytes;
    if (p.tag != STREAM_BYTES(1) && p.tag != STREAM_NUMBER(2) && p.tag != STREAM_BYTES(3)) continue;
    // One of the three, the last if there are several.
    answer->ok = p.tag == STREAM_BYTES(1);
    answer->has_error = p.tag == STREAM_NUMBER(2);
    answer->has_challenges = p.tag == STREAM_BYTES(3);
    answer->error = (uint32_t)p.number;
    answer->challenges = p.bytes;
    if (!answer->ok) continue;
    StreamProto in = stream_proto(p.bytes);
    while (stream_proto_next(&in)) {
      if (in.tag == STREAM_BYTES(2)) answer->token = in.bytes;
      if (in.tag == STREAM_NUMBER(4)) answer->good_for = stream_proto_int(&in);
    }
    if (in.broken) return false;
  }
  return !p.broken;
}

// Each solution goes to `solutions`, which are all sent again with the next try.
static bool solve_all(const LoginAnswer *answer, AzaBuf *solutions, AzaCancel *cancel, AzaError *error) {
  StreamProto p = stream_proto(answer->challenges);
  while (stream_proto_next(&p)) {
    if (p.tag != STREAM_BYTES(1)) continue;
    StreamProto in = stream_proto(p.bytes);
    ClientAnswer cash = {.prefix = AZA_STR("")};
    bool has_cash = false;
    bool has_code = false;
    while (stream_proto_next(&in)) {
      if (in.tag == STREAM_BYTES(2)) has_code = true;
      if (in.tag == STREAM_BYTES(1)) has_cash = read_hashcash(in.bytes, STREAM_NUMBER(2), STREAM_BYTES(1), &cash);
    }
    if (has_code) return aza_fail(error, AZA_FAILED, "Code challenge is not supported");
    if (!has_cash) continue;
    uint8_t suffix[16];
    const uint64_t SECOND = 1000000000;
    uint64_t since = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    StreamSolved solved = stream_hashcash(answer->context, cash.prefix, cash.length, suffix, cancel);
    uint64_t took = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - since;
    if (solved == STREAM_UNWANTED) return aza_fail(error, AZA_CANCELLED, "cancelled");
    if (solved == STREAM_UNSOLVED) return aza_fail(error, AZA_FAILED, "5 seconds expired");
    AzaBuf duration = {0};
    if (took / SECOND) stream_put_number(&duration, 1, took / SECOND);
    if (took % SECOND) stream_put_number(&duration, 2, took % SECOND);
    AzaBuf solution = {0};
    stream_put_bytes(&solution, 1, aza_bytes(suffix, sizeof suffix));
    stream_put_message(&solution, 2, &duration);
    AzaBuf either = {0};
    stream_put_message(&either, 1, &solution);
    stream_put_message(solutions, 1, &either);
  }
  return !p.broken || aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
}

static void put_access(StreamSpotify *spotify, AzaBuf *message, AzaStr context, const AzaBuf *solutions) {
  AzaBuf client = {0};
  stream_put_bytes(&client, 1, aza_str(stream_playback_client));
  if (spotify->device[0]) stream_put_bytes(&client, 2, aza_str(spotify->device));
  stream_put_message(message, 1, &client);
  if (context.length) stream_put_bytes(message, 2, context);
  if (solutions->length) stream_put_bytes(message, 3, aza_all(solutions));
  AzaBuf saved = {0};
  if (spotify->username[0]) stream_put_bytes(&saved, 1, aza_str(spotify->username));
  stream_put_bytes(&saved, 2, aza_all(&spotify->credentials));
  stream_put_message(message, 100, &saved);
}

static const char *login_error(uint32_t error) {
  static const char *const NAMES[] = {"UNKNOWN_ERROR",      "INVALID_CREDENTIALS", "BAD_REQUEST",         "UNSUPPORTED_LOGIN_PROTOCOL", "TIMEOUT",
                                      "UNKNOWN_IDENTIFIER", "TOO_MANY_ATTEMPTS",   "INVALID_PHONENUMBER", "TRY_AGAIN_LATER"};
  return error < sizeof NAMES / sizeof *NAMES ? NAMES[error] : NAMES[0];
}

static bool ask_access_token(StreamSpotify *spotify, AzaArena *arena, AzaCancel *cancel, AzaError *error) {
  enum { TRIES = 3, TIMEOUT = 4, TOO_MANY = 6 };
  if (!spotify->credentials.length) return aza_fail(error, AZA_FAILED, "Tried to acquire token without stored credentials");
  AzaBuf solutions = {0};
  AzaStr context = AZA_STR("");
  bool good = false;
  for (int count = 1;; count++) {
    const char *name;
    if (!stream_spotify_client_token(spotify, arena, &name, cancel, error)) break;
    AzaBuf request = {0};
    put_access(spotify, &request, context, &solutions);
    AzaStr message = post(spotify, arena, spotify->servers.login5, aza_all(&request), name, cancel, error);
    aza_free(&request);
    if (!message.at) break;
    LoginAnswer answer;
    if (!read_login_answer(message, &answer)) {
      aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
      break;
    }
    if (answer.ok) {
      keep_token(&spotify->access, answer.token, answer.good_for, 3600);
      good = true;
      break;
    }
    if (answer.has_error) {
      if (answer.error != TIMEOUT && answer.error != TOO_MANY) {
        aza_fail(error, AZA_REFUSED, "Login request was denied: %s", login_error(answer.error));
        break;
      }
      if (!aza_sleep(cancel, 3 * spotify->servers.second)) {
        aza_fail(error, AZA_CANCELLED, "cancelled");
        break;
      }
    }
    if (answer.has_challenges) {
      if (!solve_all(&answer, &solutions, cancel, error)) break;
      context = answer.context;
    }
    if (count >= TRIES) {
      aza_fail(error, AZA_FAILED, "Couldn't successfully authenticate after %d times", TRIES);
      break;
    }
  }
  aza_free(&solutions);
  return good;
}

bool stream_spotify_access_token(StreamSpotify *spotify, AzaArena *arena, const char **token, AzaCancel *cancel, AzaError *error) {
  if (!stream_turn_take(spotify->entering, cancel, error)) return false;
  bool good = fresh(&spotify->access) || ask_access_token(spotify, arena, cancel, error);
  if (good) *token = aza_put_text(arena, aza_str(spotify->access.text));
  stream_turn_give(spotify->entering);
  return good;
}

// ---- the API servers --------------------------------------------------------------------------------------------------------

static const char *api_url(StreamSpotify *spotify, AzaArena *arena, const StreamPlace *place, StreamAskKind kind, const char *path) {
  AzaBuf url = {0};
  aza_add_format(&url, "%s://%s:%u%s", spotify->servers.scheme, place->host, place->port, path);
  bool salted = kind != STREAM_AS_PROTO_UNSALTED && kind != STREAM_UNSALTED;
  if (salted && !strstr(url.at, "product=0")) {
    char country[sizeof spotify->country];
    pthread_mutex_lock(&spotify->lock);
    memcpy(country, spotify->country, sizeof country);
    pthread_mutex_unlock(&spotify->lock);
    aza_add_format(&url, "%cproduct=0&country=%s", strchr(url.at, '?') ? '&' : '?', country);
  }
  // Against caches.
  if (salted && !strstr(url.at, "salt=")) aza_add_format(&url, "%csalt=%u", strchr(url.at, '?') ? '&' : '?', (uint32_t)aza_random_u64());
  const char *text = stream_clean_url(arena, aza_all(&url));
  aza_free(&url);
  return text;
}

static bool worth_another(const AzaError *why) {
  if (why->problem == AZA_NO_NETWORK) return true;
  if (why->problem != AZA_REFUSED) return false;
  switch (why->status) {
    case 408:
    case 421:
    case 451:
    case 500:
    case 503:
    case 504: return true;
    default: return false;
  }
}

static bool ask_api(StreamSpotify *spotify, AzaArena *arena, StreamAskKind kind, const char *url, AzaStr body, AzaStr *came, bool *asked, AzaCancel *cancel, AzaError *error) {
  const char *access;
  if (!stream_spotify_access_token(spotify, arena, &access, cancel, error)) return false;
  *asked = true;
  AzaHeader headers[4];
  size_t count = 0;
  headers[count++] = (AzaHeader){"Authorization", aza_put_format(arena, "Bearer %s", access).at};
  // These answer without it, as it seems.
  const char *client;
  if (stream_spotify_client_token(spotify, arena, &client, cancel, NULL)) headers[count++] = (AzaHeader){"client-token", client};
  if (kind == STREAM_AS_JSON) headers[count++] = (AzaHeader){"Accept", "application/json"};
  if (body.at) headers[count++] = (AzaHeader){"Content-Type", PROTOBUF};
  AzaAsk ask = {.url = url, .headers = headers, .header_count = count, .body = body, .cancel = cancel};
  AzaAnswer answer;
  bool good = stream_spotify_http(spotify, &ask, &answer, error);
  if (good) *came = aza_put_str(arena, aza_all(&answer.body));
  aza_answer_free(&answer);
  return good;
}

bool stream_spotify_api(StreamSpotify *spotify, AzaArena *arena, StreamAskKind kind, const char *path, AzaStr body, AzaStr *answer, AzaCancel *cancel, AzaError *error) {
  enum { TRIES = 10, TRIES_OF_ONE = 3 };
  for (int tries = 1;; tries++) {
    StreamPlace place;
    if (!api_server(spotify, &place, cancel, error)) return false;
    AzaError why = {0};
    bool asked = false;
    const char *url = api_url(spotify, arena, &place, kind, path);
    if (ask_api(spotify, arena, kind, url, body, answer, &asked, cancel, &why)) return true;
    if (!asked || tries >= TRIES || !worth_another(&why)) return aza_failed_with(error, why);
    if (tries % TRIES_OF_ONE == 0) leave_api_server(spotify, &place);
  }
}
