#include "spotify.h"

#include <stdlib.h>

const char *const stream_playback_client = "65b708073fc0480ea92a077233ca87bd";
const StreamGraphQuery stream_graph_search = {"searchDesktop", "eef7cc54888d91bdd6802623477873caa3948ae173a0c34fd86827b267e94c03"};
const StreamGraphQuery stream_graph_artist = {"queryArtistOverview", "4bc52527bb77a5f8bbb9afe491e9aa725698d29ab73bff58d49169ee29800167"};

static const uint8_t SERVER_KEY[STREAM_RSA] = {
    0xac, 0xe0, 0x46, 0x0b, 0xff, 0xc2, 0x30, 0xaf, 0xf4, 0x6b, 0xfe, 0xc3, 0xbf, 0xbf, 0x86, 0x3d,
    0xa1, 0x91, 0xc6, 0xcc, 0x33, 0x6c, 0x93, 0xa1, 0x4f, 0xb3, 0xb0, 0x16, 0x12, 0xac, 0xac, 0x6a,
    0xf1, 0x80, 0xe7, 0xf6, 0x14, 0xd9, 0x42, 0x9d, 0xbe, 0x2e, 0x34, 0x66, 0x43, 0xe3, 0x62, 0xd2,
    0x32, 0x7a, 0x1a, 0x0d, 0x92, 0x3b, 0xae, 0xdd, 0x14, 0x02, 0xb1, 0x81, 0x55, 0x05, 0x61, 0x04,
    0xd5, 0x2c, 0x96, 0xa4, 0x4c, 0x1e, 0xcc, 0x02, 0x4a, 0xd4, 0xb2, 0x0c, 0x00, 0x1f, 0x17, 0xed,
    0xc2, 0x2f, 0xc4, 0x35, 0x21, 0xc8, 0xf0, 0xcb, 0xae, 0xd2, 0xad, 0xd7, 0x2b, 0x0f, 0x9d, 0xb3,
    0xc5, 0x32, 0x1a, 0x2a, 0xfe, 0x59, 0xf3, 0x5a, 0x0d, 0xac, 0x68, 0xf1, 0xfa, 0x62, 0x1e, 0xfb,
    0x2c, 0x8d, 0x0c, 0xb7, 0x39, 0x2d, 0x92, 0x47, 0xe3, 0xd7, 0x35, 0x1a, 0x6d, 0xbd, 0x24, 0xc2,
    0xae, 0x25, 0x5b, 0x88, 0xff, 0xab, 0x73, 0x29, 0x8a, 0x0b, 0xcc, 0xcd, 0x0c, 0x58, 0x67, 0x31,
    0x89, 0xe8, 0xbd, 0x34, 0x80, 0x78, 0x4a, 0x5f, 0xc9, 0x6b, 0x89, 0x9d, 0x95, 0x6b, 0xfc, 0x86,
    0xd7, 0x4f, 0x33, 0xa6, 0x78, 0x17, 0x96, 0xc9, 0xc3, 0x2d, 0x0d, 0x32, 0xa5, 0xab, 0xcd, 0x05,
    0x27, 0xe2, 0xf7, 0x10, 0xa3, 0x96, 0x13, 0xc4, 0x2f, 0x99, 0xc0, 0x27, 0xbf, 0xed, 0x04, 0x9c,
    0x3c, 0x27, 0x58, 0x04, 0xb6, 0xb2, 0x19, 0xf9, 0xc1, 0x2f, 0x02, 0xe9, 0x48, 0x63, 0xec, 0xa1,
    0xb6, 0x42, 0xa0, 0x9d, 0x48, 0x25, 0xf8, 0xb3, 0x9d, 0xd0, 0xe8, 0x6a, 0xf9, 0x48, 0x4d, 0xa1,
    0xc2, 0xba, 0x86, 0x30, 0x42, 0xea, 0x9d, 0xb3, 0x08, 0x6c, 0x19, 0x0e, 0x48, 0xb3, 0x9d, 0x66,
    0xeb, 0x00, 0x06, 0xa2, 0x5a, 0xee, 0xa1, 0x1b, 0x13, 0x87, 0x3c, 0xd7, 0x19, 0xe6, 0x55, 0xbd,
};

const StreamSpotifyServers stream_spotify_servers = {
    .resolver = "https://apresolve.spotify.com",
    .client_token = "https://clienttoken.spotify.com/v1/clienttoken",
    .login5 = "https://login5.spotify.com/v3/login",
    .partner = "https://api-partner.spotify.com/pathfinder/v2/query",
    .scheme = "https",
    .last_point = "ap.spotify.com:443",
    .last_api = "spclient.wg.spotify.com:443",
    .server_key = SERVER_KEY,
    .second = 1000,
};

// ---- what the access point says -----------------------------------------------------------------------------------------------

struct StreamAskedKey {
  uint32_t number;
  bool answered;
  bool given;
  uint8_t key[16];
  AzaSignal *told;
  StreamAskedKey *next;
};

bool stream_lost(AzaError *error) {
  return aza_fail(error, AZA_NO_NETWORK, "lost the connection to Spotify");
}

bool stream_spotify_live(StreamSpotify *spotify) {
  pthread_mutex_lock(&spotify->lock);
  bool live = !spotify->dead;
  pthread_mutex_unlock(&spotify->lock);
  return live;
}

static void shut(StreamSpotify *spotify) {
  pthread_mutex_lock(&spotify->lock);
  spotify->dead = true;
  for (StreamAskedKey *key = spotify->keys; key; key = key->next) aza_raise(key->told);
  pthread_mutex_unlock(&spotify->lock);
  aza_raise(spotify->told);
}

static void take_key(StreamSpotify *spotify, bool given, AzaStr payload) {
  if (payload.length < 4) return;
  uint32_t number = aza_be32(payload.at);
  pthread_mutex_lock(&spotify->lock);
  for (StreamAskedKey *key = spotify->keys; key; key = key->next) {
    if (key->number != number || key->answered) continue;
    key->answered = true;
    key->given = given && payload.length == 4 + sizeof key->key;
    if (key->given) memcpy(key->key, payload.at + 4, sizeof key->key);
    aza_raise(key->told);
    break;
  }
  pthread_mutex_unlock(&spotify->lock);
}

static void put_field(char *field, size_t size, AzaStr value) {
  size_t length = value.length < size - 1 ? value.length : size - 1;
  if (length) memcpy(field, value.at, length);
  field[length] = 0;
}

// `<products><product><type>premium</type>…`: every element with text in it is something about the account.
void stream_spotify_product(StreamSpotify *spotify, AzaStr xml) {
  AzaStr name = AZA_NONE;
  pthread_mutex_lock(&spotify->lock);
  spotify->product[0] = 0;
  spotify->filters_explicit = false;
  strlcpy(spotify->catalogue, "premium", sizeof spotify->catalogue);
  while (xml.length) {
    AzaStr text = aza_split(&xml, AZA_STR("<"));
    if (name.at && text.length) {
      if (aza_same(name, AZA_STR("type"))) put_field(spotify->product, sizeof spotify->product, text);
      if (aza_same(name, AZA_STR("catalogue"))) put_field(spotify->catalogue, sizeof spotify->catalogue, text);
      if (aza_same(name, AZA_STR("filter-explicit-content"))) spotify->filters_explicit = aza_same(text, AZA_STR("1"));
    }
    if (!xml.at) break;
    AzaStr tag = aza_split(&xml, AZA_STR(">"));
    if (tag.length && tag.at[0] == '/') name = AZA_NONE;
    else if (tag.length && tag.at[0] != '?' && tag.at[0] != '!' && !aza_ends(tag, AZA_STR("/"))) name = tag;
  }
  spotify->has_product = true;
  // An account that lost its Premium doesn't play any more.
  bool paid = !spotify->product[0] || strcmp(spotify->product, "premium") == 0;
  pthread_mutex_unlock(&spotify->lock);
  if (!paid) shut(spotify);
  aza_raise(spotify->told);
}

static void take_packet(StreamSpotify *spotify, uint8_t packet, AzaStr payload) {
  switch (packet) {
    case STREAM_KEY: return take_key(spotify, true, payload);
    case STREAM_KEY_ERROR: return take_key(spotify, false, payload);
    case STREAM_PRODUCT: return stream_spotify_product(spotify, payload);
    case STREAM_COUNTRY:
      pthread_mutex_lock(&spotify->lock);
      for (size_t i = 0; i < payload.length; i++) {
        // It goes into addresses.
        if ((uint8_t)((payload.at[i] | 32) - 'a') >= 26) payload = AZA_STR("");
      }
      put_field(spotify->country, sizeof spotify->country, payload);
      spotify->has_country = true;
      pthread_mutex_unlock(&spotify->lock);
      return aza_raise(spotify->told);
    default: return;
  }
}

// The server pings; a minute later comes our pong, which it answers; a minute later it pings again. Where any
// of that is 20 seconds late, the connection is gone, whatever the system says of it.
void stream_spotify_read_line(void *context) {
  StreamSpotify *spotify = context;
  uint64_t second = spotify->servers.second;
  enum { A_PING, OUR_PONG, THE_ANSWER } next = A_PING;
  uint64_t until = aza_ticks_ms() + 20 * second;
  AzaBuf payload = {0};
  for (;;) {
    uint8_t packet = 0;
    StreamWireRead read = stream_line_read(spotify->line, &packet, &payload, until, spotify->over);
    if (read == STREAM_WIRE_OVER) break;
    if (read == STREAM_WIRE_LATE) {
      if (next != OUR_PONG) break;
      stream_line_send(spotify->line, STREAM_PONG, aza_bytes("\0\0\0\0", 4));
      next = THE_ANSWER;
      until = aza_ticks_ms() + 20 * second;
    } else if (packet == STREAM_PING) {
      next = OUR_PONG;
      until = aza_ticks_ms() + 60 * second;
    } else if (packet == STREAM_PONG_ACK) {
      next = A_PING;
      until = aza_ticks_ms() + 80 * second;
    } else {
      take_packet(spotify, packet, aza_all(&payload));
    }
  }
  aza_free(&payload);
  shut(spotify);
}

bool stream_spotify_key(StreamSpotify *spotify, const uint8_t track[static 16], const StreamFileId *file, uint8_t key[static 16], AzaCancel *cancel, AzaError *error) {
  uint32_t wait = 3 * spotify->servers.second / 2;
  StreamAskedKey asked = {.told = aza_signal_new()};
  pthread_mutex_lock(&spotify->lock);
  asked.number = spotify->next_key++;
  asked.next = spotify->keys;
  spotify->keys = &asked;
  bool dead = spotify->dead;
  pthread_mutex_unlock(&spotify->lock);
  uint8_t request[42] = {0};
  memcpy(request, file->bytes, 20);
  memcpy(request + 20, track, 16);
  aza_put_be32(request + 36, asked.number);
  if (!dead) {
    stream_line_send(spotify->line, STREAM_REQUEST_KEY, aza_bytes(request, sizeof request));
    aza_wait(asked.told, cancel, wait);
  }
  pthread_mutex_lock(&spotify->lock);
  for (StreamAskedKey **at = &spotify->keys; *at; at = &(*at)->next) {
    if (*at != &asked) continue;
    *at = asked.next;
    break;
  }
  dead = spotify->dead;
  pthread_mutex_unlock(&spotify->lock);
  aza_signal_free(asked.told);
  if (asked.given) {
    memcpy(key, asked.key, sizeof asked.key);
    return true;
  }
  if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  if (dead && !asked.answered) return stream_lost(error);
  return aza_fail(error, AZA_REFUSED, "Spotify turned down the audio key");
}

// ---- what a session does ----------------------------------------------------------------------------------------------------------

static StreamSpotify *of(StreamSession *session) {
  return (StreamSpotify *)session;
}

static void hold(StreamSession *session) {
  atomic_fetch_add(&of(session)->holds, 1);
}

static void free_spotify(StreamSpotify *spotify) {
  aza_cancel(spotify->over);
  pthread_mutex_lock(&spotify->lock);
  while (spotify->jobs) pthread_cond_wait(&spotify->jobs_done, &spotify->lock);
  pthread_mutex_unlock(&spotify->lock);
  stream_sound_close(spotify->next);
  stream_sound_close(spotify->likely);
  aza_thread_join(spotify->reader);
  stream_line_close(spotify->line);
  stream_song_cache_free(spotify->cache);
  aza_cancel_drop(spotify->over);
  aza_signal_free(spotify->told);
  aza_signal_free(spotify->resolving);
  aza_signal_free(spotify->naming);
  aza_signal_free(spotify->entering);
  pthread_mutex_destroy(&spotify->lock);
  pthread_mutex_destroy(&spotify->rate_lock);
  pthread_cond_destroy(&spotify->jobs_done);
  free(spotify->access_points.items);
  free(spotify->api_servers.items);
  free(spotify->client.text);
  free(spotify->access.text);
  free(spotify->username);
  aza_free(&spotify->credentials);
  free(spotify->device);
  free(spotify);
}

static void drop(StreamSession *session) {
  if (atomic_fetch_sub(&of(session)->holds, 1) == 1) free_spotify(of(session));
}

static bool is_live(StreamSession *session) {
  return stream_spotify_live(of(session));
}

static StreamSound *take_next(StreamSpotify *spotify, StreamId id) {
  pthread_mutex_lock(&spotify->lock);
  StreamSound *next = spotify->next;
  StreamSound *likely = spotify->likely;
  bool is_next = next && spotify->next_id == id;
  bool is_likely = !is_next && likely && spotify->likely_id == id;
  // The next stays where it is while another is played, or this one again from elsewhere: it is still to come.
  if (is_next) spotify->next = NULL;
  if (is_likely) spotify->likely = NULL;
  pthread_mutex_unlock(&spotify->lock);
  return is_next ? next : is_likely ? likely : NULL;
}

static bool open_song(StreamSession *session, StreamId id, bool loudness, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  StreamSpotify *spotify = of(session);
  if (!stream_spotify_live(spotify)) return stream_lost(error);
  StreamSound *sound = take_next(spotify, id);
  AzaError why = {0};
  if (!sound) sound = stream_sound_open(spotify, id, cancel, &why);
  if (!sound) {
    // Whatever it says: without a connection it isn't the song.
    if (why.problem != AZA_CANCELLED && !stream_spotify_live(spotify)) return stream_lost(error);
    return aza_failed_with(error, why);
  }
  stream_sound_opened(sound, loudness, cancel, opened);
  return true;
}

typedef struct {
  StreamSpotify *spotify;
  StreamId id;
  bool likely;
} Ahead;

static void open_ahead(void *context) {
  Ahead *ahead = context;
  StreamSpotify *spotify = ahead->spotify;
  StreamSound *sound = stream_sound_open(spotify, ahead->id, spotify->over, NULL);
  pthread_mutex_lock(&spotify->lock);
  void **place = ahead->likely ? &spotify->likely : &spotify->next;
  StreamSound *before = sound ? *place : NULL;
  if (sound) {
    *place = sound;
    *(ahead->likely ? &spotify->likely_id : &spotify->next_id) = ahead->id;
  }
  pthread_mutex_unlock(&spotify->lock);
  stream_sound_close(before);
  free(ahead);
  // After this the session may be gone.
  pthread_mutex_lock(&spotify->lock);
  spotify->jobs--;
  pthread_cond_broadcast(&spotify->jobs_done);
  pthread_mutex_unlock(&spotify->lock);
}

static void fetch_ahead(StreamSession *session, StreamId id, bool likely) {
  StreamSpotify *spotify = of(session);
  pthread_mutex_lock(&spotify->lock);
  bool there = (spotify->next && spotify->next_id == id) || (likely && spotify->likely && spotify->likely_id == id);
  if (!there) spotify->jobs++;
  pthread_mutex_unlock(&spotify->lock);
  if (there) return;
  Ahead *ahead = AZA_NEW(Ahead);
  *ahead = (Ahead){.spotify = spotify, .id = id, .likely = likely};
  aza_run(stream_services_pool(), open_ahead, ahead);
}

static void prepare(StreamSession *session, StreamId id) {
  fetch_ahead(session, id, false);
}

static void expect(StreamSession *session, StreamId id) {
  fetch_ahead(session, id, true);
}

static bool here(StreamSession *session, StreamId id) {
  StreamSpotify *spotify = of(session);
  pthread_mutex_lock(&spotify->lock);
  bool whole = (spotify->next && spotify->next_id == id && stream_sound_whole(spotify->next)) || (spotify->likely && spotify->likely_id == id && stream_sound_whole(spotify->likely));
  pthread_mutex_unlock(&spotify->lock);
  return whole;
}

static bool save(StreamSession *session, StreamId id, const char *to, void (*progress)(void *context, float part), void *context, float *db, float *peak, AzaCancel *cancel,
                 AzaError *error) {
  StreamSound *sound = stream_sound_open(of(session), id, cancel, error);
  if (!sound) return false;
  bool good = stream_sound_save(sound, to, progress, context, db, peak, cancel, error);
  stream_sound_close(sound);
  return good;
}

static void put_query(AzaBuf *body, const StreamGraphQuery *query, AzaStr variables) {
  AzaJsonOut out = {.buf = body};
  aza_json_open(&out);
  aza_json_key(&out, "variables");
  aza_json_put_raw(&out, variables);
  aza_json_key(&out, "operationName");
  aza_json_put_text(&out, query->name);
  aza_json_key(&out, "extensions");
  aza_json_open(&out);
  aza_json_key(&out, "persistedQuery");
  aza_json_open(&out);
  aza_json_key(&out, "version");
  aza_json_put_int(&out, 1);
  aza_json_key(&out, "sha256Hash");
  aza_json_put_text(&out, query->hash);
  aza_json_close(&out);
  aza_json_close(&out);
  aza_json_close(&out);
}

static const AzaJson *ask(StreamSession *session, AzaArena *arena, const StreamGraphQuery *query, AzaStr variables, AzaCancel *cancel, AzaError *error) {
  StreamSpotify *spotify = of(session);
  const char *access;
  const char *client;
  if (!stream_spotify_access_token(spotify, arena, &access, cancel, error)) return NULL;
  if (!stream_spotify_client_token(spotify, arena, &client, cancel, error)) return NULL;
  AzaBuf body = {0};
  put_query(&body, query, variables);
  // Without a name of ours: these turn it away.
  AzaHeader headers[] = {
      {"Authorization", aza_put_format(arena, "Bearer %s", access).at},
      {"client-token", client},
      {"app-platform", "WebPlayer"},
      {"Content-Type", "application/json"},
      {"User-Agent", ""},
  };
  AzaAsk asking = {.url = spotify->servers.partner, .headers = headers, .header_count = sizeof headers / sizeof *headers, .body = aza_all(&body), .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  AzaAnswer answer;
  const AzaJson *v = NULL;
  if (aza_http_good(spotify->http, &asking, &answer, error)) v = aza_json_read(arena, aza_all(&answer.body), error);
  aza_answer_free(&answer);
  aza_free(&body);
  if (v && aza_json_is_null(aza_json_get(v, "data"))) {
    aza_fail(error, AZA_FAILED, "Spotify didn't answer");
    return NULL;
  }
  return v;
}

static const AzaJson *lyrics(StreamSession *session, AzaArena *arena, StreamId id, AzaCancel *cancel, AzaError *error) {
  StreamUri uri;
  if (!stream_uri_read(stream_str(id), &uri) || uri.kind == STREAM_URI_OTHER) {
    aza_fail(error, AZA_FAILED, "not a song of Spotify's");
    return NULL;
  }
  char text[23];
  stream_to_base62(uri.id, text);
  AzaStr path = aza_put_format(arena, "/color-lyrics/v2/track/%s", text);
  AzaStr answer;
  if (!stream_spotify_api(of(session), arena, STREAM_AS_JSON, path.at, AZA_NONE, &answer, cancel, error)) return NULL;
  return aza_json_read(arena, answer, error);
}

static bool follow_on(StreamSession *session, AzaArena *arena, StreamId context, const StreamId *recent, size_t count, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  return stream_spotify_follow_on(of(session), arena, context, recent, count, songs, cancel, error);
}

static bool show(StreamSession *session, AzaArena *arena, StreamId id, StreamShow *found, AzaCancel *cancel, AzaError *error) {
  return stream_spotify_show(of(session), arena, id, found, cancel, error);
}

static bool playlist(StreamSession *session, AzaArena *arena, StreamId id, const char **name, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  return stream_spotify_playlist(of(session), arena, id, name, songs, cancel, error);
}

// ---- connecting ---------------------------------------------------------------------------------------------------------------------

typedef struct {
  AzaHttp *http;
  char *cache;
  uint64_t most;
  StreamSpotifyServers servers;
  char *access_point;
} Connector;

static StreamSpotify *new_spotify(const Connector *from, const char *device, AzaError *error) {
  StreamSongCache *cache = stream_song_cache_new(from->cache, from->most, error);
  if (!cache) return NULL;
  StreamSpotify *spotify = AZA_NEW(StreamSpotify);
  spotify->face = (StreamSession){
      .hold = hold,
      .drop = drop,
      .is_live = is_live,
      .open = open_song,
      .prepare = prepare,
      .expect = expect,
      .here = here,
      .save = save,
      .ask = ask,
      .lyrics = lyrics,
      .follow_on = follow_on,
      .show = show,
      .playlist = playlist,
  };
  spotify->holds = 1;
  spotify->http = from->http;
  spotify->servers = from->servers;
  spotify->device = aza_text(aza_str(device ? device : ""));
  spotify->cache = cache;
  spotify->over = aza_cancel_new(NULL);
  spotify->told = aza_signal_new();
  spotify->resolving = stream_turn_new();
  spotify->naming = stream_turn_new();
  spotify->entering = stream_turn_new();
  strlcpy(spotify->catalogue, "premium", sizeof spotify->catalogue);
  pthread_mutex_init(&spotify->lock, NULL);
  pthread_mutex_init(&spotify->rate_lock, NULL);
  pthread_cond_init(&spotify->jobs_done, NULL);
  return spotify;
}

// A line to it, signed in; the second time at once if the first fails on the way.
static StreamLine *sign_in_once(StreamSpotify *spotify, const StreamPlace *place, const StreamCredentials *with, AzaArena *arena, StreamCredentials *welcome, int *refused,
                                AzaCancel *cancel, AzaError *error) {
  StreamLine *line = NULL;
  for (int tries = 0; !line && tries < 2; tries++) {
    if (error->problem == AZA_CANCELLED) return NULL;
    *error = (AzaError){0};
    line = stream_line_open(place->host, place->port, spotify->servers.server_key, aza_ticks_ms() + 5 * (uint64_t)spotify->servers.second, cancel, error);
  }
  if (line && stream_line_login(line, with, spotify->device, arena, welcome, refused, cancel, error)) return line;
  stream_line_close(line);
  return NULL;
}

static bool enter(StreamSpotify *spotify, const StreamCredentials *with, AzaArena *arena, StreamCredentials *welcome, int *refused, AzaCancel *cancel, AzaError *error) {
  enum { SERVERS = 6 };
  for (int tries = 0; tries < SERVERS; tries++) {
    *error = (AzaError){0};
    *refused = STREAM_NOT_REFUSED;
    StreamPlace place;
    if (!stream_spotify_access_point(spotify, &place, cancel, error)) return false;
    spotify->line = sign_in_once(spotify, &place, with, arena, welcome, refused, cancel, error);
    if (spotify->line && with->kind == STREAM_BY_TOKEN) {
      // A line signed in with a token may do less than one with what came of it.
      stream_line_close(spotify->line);
      StreamCredentials saved = *welcome;
      spotify->line = sign_in_once(spotify, &place, &saved, arena, welcome, refused, cancel, error);
    }
    if (spotify->line) return true;
    bool for_good = *refused != STREAM_NOT_REFUSED && *refused != STREAM_TRY_ANOTHER;
    if (for_good || aza_cancelled(cancel)) return false;
  }
  return false;
}

// Which country it is, and that it's Premium, come right behind the welcome. What may be played depends on both.
static void wait_for_account(StreamSpotify *spotify, AzaCancel *cancel) {
  uint64_t until = aza_ticks_ms() + spotify->servers.second;
  for (;;) {
    pthread_mutex_lock(&spotify->lock);
    bool all = (spotify->has_country && spotify->has_product) || spotify->dead;
    pthread_mutex_unlock(&spotify->lock);
    uint64_t now = aza_ticks_ms();
    if (all || now >= until || aza_cancelled(cancel)) return;
    aza_wait(spotify->told, cancel, (uint32_t)(until - now));
  }
}

static StreamRefusal say(StreamRefusal what, const char *why, AzaError *error) {
  switch (what) {
    case STREAM_WELCOME: break;
    case STREAM_REFUSED_LOGIN: aza_fail(error, AZA_REFUSED, "Spotify didn't accept the playback sign-in. Sign in again to approve playback."); break;
    case STREAM_REFUSED_PREMIUM: aza_fail(error, AZA_REFUSED, "Playback needs Spotify Premium."); break;
    case STREAM_UNREACHABLE:
      if (strstr(why, "Try another access point")) aza_fail(error, AZA_NO_NETWORK, "Spotify's streaming servers turned the app away. Try again in a minute.");
      else aza_fail(error, AZA_NO_NETWORK, "Couldn't reach Spotify's streaming servers (%s).", why);
      break;
  }
  return what;
}

static void cancel_late(void *cancel) {
  aza_cancel(cancel);
  aza_cancel_drop(cancel);
}

static bool login_of(const StreamLogin *login, AzaArena *arena, StreamCredentials *with) {
  if (!login->token) return stream_credentials_read(arena, aza_str(login->saved), with);
  *with = (StreamCredentials){.kind = STREAM_BY_TOKEN, .data = aza_str(login->token)};
  return true;
}

static bool is_premium(StreamSpotify *spotify) {
  pthread_mutex_lock(&spotify->lock);
  bool paid = !spotify->product[0] || strcmp(spotify->product, "premium") == 0;
  pthread_mutex_unlock(&spotify->lock);
  return paid;
}

static StreamRefusal connect_to(void *context, const StreamLogin *login, const char *device, StreamSession **session, AzaBuf *saved, AzaCancel *cancel, AzaError *error) {
  enum { SECONDS = 30 };
  AzaArena arena = {0};
  AzaError why = {0};
  StreamCredentials with;
  *session = NULL;
  if (!login_of(login, &arena, &with)) {
    aza_arena_free(&arena);
    return say(STREAM_REFUSED_LOGIN, "", error);
  }
  StreamSpotify *spotify = new_spotify(context, device, &why);
  if (!spotify) {
    aza_arena_free(&arena);
    return say(STREAM_UNREACHABLE, why.message, error);
  }
  AzaCancel *limit = aza_cancel_new(cancel);
  if (!aza_run_later(stream_services_pool(), SECONDS * spotify->servers.second, cancel_late, aza_cancel_hold(limit))) aza_cancel_drop(limit);
  int refused;
  StreamCredentials welcome;
  bool in = enter(spotify, &with, &arena, &welcome, &refused, limit, &why);
  StreamRefusal came = STREAM_WELCOME;
  if (in) {
    spotify->username = aza_text(aza_str(welcome.username));
    aza_add(&spotify->credentials, welcome.data);
    spotify->reader = aza_thread_new("spotify", AZA_QUICK, stream_spotify_read_line, spotify);
    wait_for_account(spotify, limit);
    welcome.kind = STREAM_BY_SAVED;
    if (is_premium(spotify)) stream_credentials_write(saved, &welcome);
    else came = say(STREAM_REFUSED_PREMIUM, "", error);
  } else if (aza_cancelled(cancel)) {
    aza_fail(error, AZA_CANCELLED, "cancelled");
    came = STREAM_UNREACHABLE;
  } else if (refused == STREAM_BAD_CREDENTIALS || refused == STREAM_NOT_VALIDATED) {
    came = say(STREAM_REFUSED_LOGIN, "", error);
  } else if (refused == STREAM_NEEDS_PREMIUM) {
    came = say(STREAM_REFUSED_PREMIUM, "", error);
  } else {
    came = say(STREAM_UNREACHABLE, aza_cancelled(limit) ? "timed out" : why.message, error);
  }
  aza_cancel_drop(limit);
  aza_arena_free(&arena);
  if (came == STREAM_WELCOME) *session = &spotify->face;
  else free_spotify(spotify);
  return came;
}

static void end_connector(void *context) {
  Connector *connector = context;
  free(connector->cache);
  free(connector->access_point);
  free(connector);
}

StreamConnect stream_librespot_at(AzaHttp *http, const char *cache, uint64_t most, const StreamSpotifyServers *servers) {
  Connector *connector = AZA_NEW(Connector);
  connector->http = http;
  connector->cache = aza_text(aza_str(cache));
  connector->most = most;
  connector->servers = *servers;
  connector->access_point = aza_text(aza_str(servers->access_point));
  connector->servers.access_point = connector->access_point;
  return (StreamConnect){.context = connector, .connect = connect_to, .end = end_connector};
}

StreamConnect stream_librespot(AzaHttp *http, const char *cache, uint64_t most, const char *access_point) {
  StreamSpotifyServers servers = stream_spotify_servers;
  servers.access_point = access_point;
  return stream_librespot_at(http, cache, most, &servers);
}
