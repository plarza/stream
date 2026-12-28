// Signing in to Spotify, the same on iPhone and Mac. One call does whatever is still missing: approval of your own
// Spotify app for the library and search, then approval of Spotify's desktop client for playback, whose credentials
// are kept so that later launches need no browser. Every failure ends as a sentence and a retry. And SoundCloud and
// Last.fm, whose sign-ins are settings.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>

struct StreamLinks {
  pthread_mutex_t lock;
  StreamWeb *web;
  StreamSession *session;
  bool reconnecting;
  bool signing_in;
  StreamTicket sign_in;    // the one going on
  uint32_t off;            // the services that were, as last taken up
  bool had_cloud;          // signed in to SoundCloud
  StreamAccount account;   // its texts are these
  char *problem;
  char *spotify_user;
  char *client;
  char *lastfm_user;
  char *cloud_user;
  AzaPlace place;
};

StreamLinks *stream_links_new(void) {
  StreamLinks *links = AZA_NEW(StreamLinks);
  pthread_mutex_init(&links->lock, NULL);
  return links;
}

void stream_links_free(StreamLinks *links) {
  if (links->web) stream_web_drop(links->web);
  if (links->session) links->session->drop(links->session);
  free(links->problem);
  free(links->spotify_user);
  free(links->client);
  free(links->lastfm_user);
  free(links->cloud_user);
  aza_publish(&links->place, NULL);
  pthread_mutex_destroy(&links->lock);
  free(links);
}

// ---- how it stands --------------------------------------------------------------------------------

static void put_text(char **at, const char *text) {
  char *copy = aza_text(aza_str(text));
  free(*at);
  *at = copy;
}

// Publishes it. In order: with the lock held, so that an older one is never last.
static void tell_account(StreamCore *core) {
  StreamLinks *links = core->links;
  AzaArena *arena;
  StreamAccount *account = aza_snap_with_arena(sizeof *account, &arena);
  pthread_mutex_lock(&links->lock);
  *account = links->account;
  account->sign_in_problem = aza_put_text(arena, aza_str(links->problem));
  account->spotify_user = aza_put_text(arena, aza_str(links->spotify_user));
  account->spotify_client_id = aza_put_text(arena, aza_str(links->client));
  account->lastfm_user = aza_put_text(arena, aza_str(links->lastfm_user));
  account->soundcloud_user = aza_put_text(arena, aza_str(links->cloud_user));
  aza_publish(&links->place, account);
  pthread_mutex_unlock(&links->lock);
  stream_tell(core, STREAM_ACCOUNT);
}

const StreamAccount *stream_account(const StreamCore *core) {
  return aza_look(&core->links->place);
}

const AzaPlace *stream_account_place(const StreamCore *core) {
  return &core->links->place;
}

static void step(StreamCore *core, StreamSignIn sign_in, uint8_t number, const char *problem) {
  pthread_mutex_lock(&core->links->lock);
  core->links->account.sign_in = sign_in;
  core->links->account.sign_in_step = number;
  put_text(&core->links->problem, problem);
  pthread_mutex_unlock(&core->links->lock);
  tell_account(core);
}

// ---- the connections ------------------------------------------------------------------------------

StreamWeb *stream_web_held(StreamCore *core) {
  pthread_mutex_lock(&core->links->lock);
  StreamWeb *web = core->links->web ? stream_web_hold(core->links->web) : NULL;
  pthread_mutex_unlock(&core->links->lock);
  return web;
}

StreamWeb *stream_web_needed(StreamCore *core, AzaError *error) {
  StreamWeb *web = stream_web_held(core);
  if (!web) stream_fail_signed_out(error);
  return web;
}

StreamSession *stream_session_held(StreamCore *core) {
  pthread_mutex_lock(&core->links->lock);
  StreamSession *session = core->links->session;
  if (session) session->hold(session);
  pthread_mutex_unlock(&core->links->lock);
  return session;
}

static void put_session(StreamCore *core, StreamSession *session) {
  pthread_mutex_lock(&core->links->lock);
  StreamSession *before = core->links->session;
  core->links->session = session;
  pthread_mutex_unlock(&core->links->lock);
  if (before) before->drop(before);
}

static void put_web(StreamCore *core, StreamWeb *web) {
  pthread_mutex_lock(&core->links->lock);
  StreamWeb *before = core->links->web;
  core->links->web = web;
  pthread_mutex_unlock(&core->links->lock);
  if (before) stream_web_drop(before);
}

static void set_playback(StreamCore *core, bool on) {
  pthread_mutex_lock(&core->links->lock);
  core->links->account.spotify_playback = on;
  if (on && !core->links->account.spotify_free) core->links->account.spotify_premium = true;
  pthread_mutex_unlock(&core->links->lock);
}

static bool is_live(StreamCore *core) {
  StreamSession *session = stream_session_held(core);
  bool live = session && session->is_live(session);
  if (session) session->drop(session);
  return live;
}

static bool has_session(StreamCore *core) {
  pthread_mutex_lock(&core->links->lock);
  bool has = core->links->session != NULL;
  pthread_mutex_unlock(&core->links->lock);
  return has;
}

static bool has_secret(StreamCore *core, const char *key) {
  char *secret = stream_secret(core, key);
  bool has = secret != NULL;
  free(secret);
  return has;
}

bool stream_has_login(StreamCore *core) {
  return has_session(core) || has_secret(core, STREAM_PLAYBACK_LOGIN);
}

static StreamRefusal connect_once(StreamCore *core, const StreamLogin *login, AzaCancel *cancel, AzaError *error) {
  StreamSession *session = NULL;
  AzaBuf saved = {0};
  StreamRefusal refusal = core->connect.connect(core->connect.context, login, core->device, &session, &saved, cancel, error);
  if (refusal == STREAM_WELCOME) {
    stream_set_secret(core, STREAM_PLAYBACK_LOGIN, saved.at);
    put_session(core, session);
    set_playback(core, true);
    tell_account(core);
    stream_downloads_go_on(core);
  }
  aza_free(&saved);
  return refusal;
}

// A few tries, for trouble with the network.
static StreamRefusal connect_playback(StreamCore *core, const StreamLogin *login, AzaCancel *cancel, AzaError *error) {
  StreamRefusal refusal = STREAM_UNREACHABLE;
  for (uint32_t again = 0; again < 3 && refusal == STREAM_UNREACHABLE; again++) {
    if (again && !aza_sleep(cancel, 1000u << again)) break;
    *error = (AzaError){0};
    refusal = connect_once(core, login, cancel, error);
  }
  return refusal;
}

static bool reconnect(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  char *saved = stream_secret(core, STREAM_PLAYBACK_LOGIN);
  if (saved) {
    put_session(core, NULL);
    StreamRefusal refusal = connect_playback(core, &(StreamLogin){.saved = saved}, ask->cancel, error);
    if (refusal == STREAM_REFUSED_LOGIN) {
      stream_set_secret(core, STREAM_PLAYBACK_LOGIN, NULL);
      set_playback(core, false);
    } else if (refusal != STREAM_WELCOME) {
      aza_log("Spotify's playback didn't connect");
    }
    free(saved);
  }
  pthread_mutex_lock(&core->links->lock);
  core->links->reconnecting = false;
  pthread_mutex_unlock(&core->links->lock);
  if (saved) tell_account(core);
  return true;
}

// Makes a session from the credentials kept, when there is none or its connection broke.
void stream_reconnect(StreamCore *core) {
  if (!stream_is_on(core, STREAM_SPOTIFY) || is_live(core) || aza_cancelled(core->life)) return;
  StreamLinks *links = core->links;
  pthread_mutex_lock(&links->lock);
  bool busy = links->signing_in || links->reconnecting;
  if (!busy) links->reconnecting = true;
  pthread_mutex_unlock(&links->lock);
  if (busy) return;
  // Another connected between the first look and this turn: that session is the one.
  if (is_live(core) || !has_secret(core, STREAM_PLAYBACK_LOGIN)) {
    pthread_mutex_lock(&links->lock);
    links->reconnecting = false;
    pthread_mutex_unlock(&links->lock);
    return;
  }
  stream_go(core, reconnect);
}

bool stream_is_reconnecting(StreamCore *core) {
  pthread_mutex_lock(&core->links->lock);
  bool reconnecting = core->links->reconnecting;
  pthread_mutex_unlock(&core->links->lock);
  return reconnecting;
}

void stream_let_session_go(StreamCore *core) {
  put_session(core, NULL);
  set_playback(core, false);
}

static void keep_tokens(void *context, AzaStr tokens) {
  char *text = aza_text(tokens);
  stream_set_secret(context, STREAM_WEB_TOKENS, text);
  free(text);
}

static StreamSpotifyPlaces spotify_places(StreamCore *core) {
  StreamSpotifyPlaces places = stream_spotify_places;
  const char *accounts = stream_instead(core, "spotify-accounts");
  const char *api = stream_instead(core, "spotify");
  if (accounts) places.accounts = accounts;
  if (api) places.api = api;
  return places;
}

static void use_web(StreamCore *core, const char *client, AzaStr tokens) {
  StreamSpotifyPlaces places = spotify_places(core);
  put_web(core, stream_web_new(core->http, &places, client, tokens, keep_tokens, core));
  pthread_mutex_lock(&core->links->lock);
  core->links->account.spotify_web = true;
  pthread_mutex_unlock(&core->links->lock);
}

static bool who(StreamCore *core, AzaCancel *cancel, AzaError *error) {
  StreamWeb *web = stream_web_needed(core, error);
  if (!web) return false;
  AzaArena arena = {0};
  const AzaJson *me = stream_web_get(web, &arena, "/me", cancel, error);
  if (me) {
    AzaStr name = aza_json_str(aza_json_get(me, "display_name"));
    if (!name.at) name = aza_json_str(aza_json_get(me, "id"));
    pthread_mutex_lock(&core->links->lock);
    put_text(&core->links->spotify_user, name.at);
    AzaStr plan = aza_json_str(aza_json_get(me, "product"));
    bool paid = aza_same(plan, AZA_STR("premium"));
    core->links->account.spotify_free = plan.length && !paid;
    core->links->account.spotify_premium = paid || (!plan.length && core->links->account.spotify_playback);
    pthread_mutex_unlock(&core->links->lock);
    tell_account(core);
  }
  aza_arena_free(&arena);
  stream_web_drop(web);
  return me != NULL;
}

// ---- signing in to Spotify ------------------------------------------------------------------------

static void open_page(void *context, const char *url) {
  stream_show_page(context, url);
}

static bool approve(StreamCore *core, StreamApproval what, const char *client, AzaBuf *tokens, AzaCancel *cancel, AzaError *error) {
  StreamSpotifyPlaces places = spotify_places(core);
  return stream_spotify_authorize(core->http, &places, what, client, open_page, core, tokens, cancel, error);
}

static bool fetch_all(StreamAsk *ask, AzaError *error) {
  return stream_fetch_library(ask->core, true, ask->cancel, error);
}

static bool approve_web(StreamCore *core, const char *client, AzaCancel *cancel, AzaError *error) {
  AzaBuf tokens = {0};
  AzaError why = {0};
  step(core, STREAM_SIGN_IN_APPROVING, 1, NULL);
  bool good = approve(core, STREAM_APPROVE_WEB, client, &tokens, cancel, error);
  if (good) {
    stream_set_secret(core, STREAM_WEB_TOKENS, tokens.at);
    use_web(core, client, aza_all(&tokens));
    good = who(core, cancel, &why) || aza_fail(error, AZA_FAILED, "Spotify signed you in but didn't answer for the account (%s).", why.message);
  }
  aza_free(&tokens);
  // The library needs only this: it comes while playback is approved, and whether or not it is.
  if (good) stream_go(core, fetch_all);
  return good;
}

static bool refused(StreamRefusal refusal, AzaError *error) {
  AzaError why = *error;
  *error = (AzaError){0};
  if (refusal == STREAM_REFUSED_LOGIN) return aza_fail(error, AZA_FAILED, "Spotify didn't accept the playback sign-in. Sign in again to approve playback.");
  if (refusal == STREAM_REFUSED_PREMIUM) return aza_fail(error, AZA_FAILED, "Playback needs Spotify Premium.");
  if (why.problem == AZA_CANCELLED) return aza_failed_with(error, why);
  if (strstr(why.message, "Try another access point")) return aza_fail(error, AZA_FAILED, "Spotify's streaming servers turned the app away. Try again in a minute.");
  return aza_fail(error, AZA_FAILED, "Couldn't reach Spotify's streaming servers (%s).", why.message);
}

static bool approve_playback(StreamCore *core, AzaCancel *cancel, AzaError *error) {
  AzaBuf tokens = {0};
  AzaArena arena = {0};
  step(core, STREAM_SIGN_IN_APPROVING, 2, NULL);
  bool good = approve(core, STREAM_APPROVE_PLAYBACK, stream_playback_client, &tokens, cancel, error);
  if (good) {
    step(core, STREAM_SIGN_IN_CONNECTING, 0, NULL);
    StreamRefusal refusal = connect_playback(core, &(StreamLogin){.token = stream_tokens_access(&arena, aza_all(&tokens)).at}, cancel, error);
    good = refusal == STREAM_WELCOME || refused(refusal, error);
  }
  aza_free(&tokens);
  aza_arena_free(&arena);
  return good;
}

// `connected` where the credentials kept still do.
static bool use_kept_login(StreamCore *core, bool *connected, AzaCancel *cancel, AzaError *error) {
  char *saved = stream_secret(core, STREAM_PLAYBACK_LOGIN);
  if (!saved) return true;
  step(core, STREAM_SIGN_IN_CONNECTING, 0, NULL);
  StreamRefusal refusal = connect_playback(core, &(StreamLogin){.saved = saved}, cancel, error);
  free(saved);
  *connected = refusal == STREAM_WELCOME;
  if (*connected) return true;
  if (refusal != STREAM_REFUSED_LOGIN) return refused(refusal, error);
  *error = (AzaError){0};
  stream_set_secret(core, STREAM_PLAYBACK_LOGIN, NULL);
  return true;
}

static bool do_steps(StreamCore *core, AzaCancel *cancel, AzaError *error) {
  pthread_mutex_lock(&core->links->lock);
  char *client = aza_text(aza_str(core->links->client));
  bool web = core->links->web != NULL;
  pthread_mutex_unlock(&core->links->lock);
  if (!client) return aza_fail(error, AZA_FAILED, "Enter your Spotify app's Client ID first.");
  bool good = web || approve_web(core, client, cancel, error);
  free(client);
  bool connected = has_session(core);
  if (good && !connected) good = use_kept_login(core, &connected, cancel, error);
  if (good && !connected) good = approve_playback(core, cancel, error);
  return good;
}

static bool sign_in(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  StreamLinks *links = core->links;
  // Another call takes over from the one before: its state is this one's now.
  pthread_mutex_lock(&links->lock);
  StreamTicket before = links->signing_in ? links->sign_in : 0;
  links->signing_in = true;
  links->sign_in = ask->ticket;
  pthread_mutex_unlock(&links->lock);
  stream_call_off(core, before);
  bool good = do_steps(core, ask->cancel, error);
  pthread_mutex_lock(&links->lock);
  bool mine = links->signing_in && links->sign_in == ask->ticket;
  if (mine) links->signing_in = false;
  pthread_mutex_unlock(&links->lock);
  // Called off, or replaced by a newer one.
  if (!mine || aza_cancelled(ask->cancel)) return true;
  stream_answer_of(error);
  step(core, good ? STREAM_SIGN_IN_IDLE : STREAM_SIGN_IN_FAILED, 0, good ? NULL : error->message);
  return good;
}

StreamTicket stream_spotify_sign_in(StreamCore *core, StreamDone done, void *context) {
  return stream_ask_go(stream_ask_new(core, done, context, 0), sign_in);
}

// The browser sheet was closed: stops waiting on it, which frees its port. Its `done` is still told.
static bool call_off(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamLinks *links = ask->core->links;
  pthread_mutex_lock(&links->lock);
  StreamTicket ticket = links->signing_in ? links->sign_in : 0;
  links->signing_in = false;
  pthread_mutex_unlock(&links->lock);
  stream_call_off(ask->core, ticket);
  step(ask->core, STREAM_SIGN_IN_IDLE, 0, NULL);
  return true;
}

void stream_spotify_cancel(StreamCore *core) {
  stream_go(core, call_off);
}

static bool sign_out(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  put_web(core, NULL);
  put_session(core, NULL);
  stream_set_secret(core, STREAM_WEB_TOKENS, NULL);
  stream_set_secret(core, STREAM_PLAYBACK_LOGIN, NULL);
  StreamLinks *links = core->links;
  pthread_mutex_lock(&links->lock);
  links->account.spotify_web = links->account.spotify_playback = links->account.spotify_premium = links->account.spotify_free = false;
  links->account.sign_in = STREAM_SIGN_IN_IDLE;
  put_text(&links->spotify_user, NULL);
  put_text(&links->problem, NULL);
  pthread_mutex_unlock(&links->lock);
  tell_account(core);
  return true;
}

void stream_spotify_sign_out(StreamCore *core) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, 0);
  ask->quiet = true;
  stream_ask_in_order(ask, sign_out);
}

// ---- at launch ------------------------------------------------------------------------------------

static bool ask_who_and_what(StreamAsk *ask, AzaError *error) {
  StreamWeb *web = stream_web_held(ask->core);
  if (web) {
    who(ask->core, ask->cancel, NULL);
    stream_web_drop(web);
  }
  return stream_fetch_library(ask->core, false, ask->cancel, error);
}

// Spotify as it was left.
void stream_restore_accounts(StreamCore *core) {
  pthread_mutex_lock(&core->links->lock);
  char *client = aza_text(aza_str(core->links->client));
  pthread_mutex_unlock(&core->links->lock);
  char *tokens = stream_secret(core, STREAM_WEB_TOKENS);
  if (client && tokens) use_web(core, client, aza_str(tokens));
  free(client);
  free(tokens);
  tell_account(core);
  stream_reconnect(core);
  stream_send_scrobbles(core);
  stream_go(core, ask_who_and_what);
}

// ---- the sign-ins that are settings ---------------------------------------------------------------

static const AzaJson *setting(StreamCore *core, AzaArena *arena, const char *key) {
  AzaStr json = stream_setting(core, arena, key);
  return json.at ? aza_json_read(arena, json, NULL) : NULL;
}

static const char *text_in(const AzaJson *value, const char *key) {
  return aza_json_str(aza_json_get(value, key)).at;
}

void stream_accounts_take(StreamCore *core) {
  StreamLinks *links = core->links;
  AzaArena arena = {0};
  const AzaJson *client = setting(core, &arena, "spotifyClientId");
  const AzaJson *lastfm = setting(core, &arena, "lastfm");
  const AzaJson *key = setting(core, &arena, "lastfmApi");
  const AzaJson *cloud = setting(core, &arena, "soundcloud");
  const char *token = text_in(cloud, "token");
  const char *cloud_name = text_in(cloud, "name");
  AzaStr id = aza_json_str(client);
  uint32_t off = stream_off(core);
  pthread_mutex_lock(&links->lock);
  uint32_t off_before = links->off;
  bool cloud_gone = links->had_cloud && !token;
  links->off = off;
  links->had_cloud = token != NULL;
  links->account.lastfm_key = key != NULL;
  put_text(&links->client, id.length ? id.at : NULL);
  put_text(&links->lastfm_user, text_in(lastfm, "name"));
  put_text(&links->cloud_user, !token ? NULL : cloud_name ? cloud_name : "SoundCloud");
  pthread_mutex_unlock(&links->lock);
  if (core->cloud) stream_cloud_set_token(core->cloud, token);
  if (cloud_gone) stream_library_save_lists(core->lib, "soundcloud:", &(StreamListRows){0});
  if (off != off_before && off >> STREAM_SPOTIFY & 1) stream_let_session_go(core);
  tell_account(core);
  if (off != off_before) {
    stream_reconnect(core);
    stream_feeds_moved(core, STREAM_FEEDS_ALL);
  }
  aza_arena_free(&arena);
}

void stream_set_spotify_client(StreamCore *core, const char *id) {
  AzaStr trimmed = aza_trim(aza_str(id));
  AzaBuf json = {0};
  aza_json_put_str(&(AzaJsonOut){.buf = &json}, trimmed);
  stream_change_settings(core, &(StreamSettingChange){"spotifyClientId", trimmed.length ? aza_all(&json) : AZA_NONE}, 1);
  aza_free(&json);
}

// An object of two texts, as a setting.
static void set_pair(StreamCore *core, const char *setting_key, const char *a, AzaStr a_value, const char *b, AzaStr b_value) {
  AzaBuf json = {0};
  AzaJsonOut out = {.buf = &json};
  aza_json_open(&out);
  aza_json_key(&out, a);
  aza_json_put_str(&out, a_value);
  aza_json_key(&out, b);
  aza_json_put_str(&out, b_value);
  aza_json_close(&out);
  stream_change_settings(core, &(StreamSettingChange){setting_key, aza_all(&json)}, 1);
  aza_free(&json);
}

static bool sign_in_cloud(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  const char *token = ask->with;
  stream_cloud_set_token(core->cloud, token);
  const AzaJson *me = stream_cloud_get(core->cloud, &ask->arena, "/me", ask->cancel, error);
  if (!me) {
    AzaArena arena = {0};
    stream_cloud_set_token(core->cloud, text_in(setting(core, &arena, "soundcloud"), "token"));
    aza_arena_free(&arena);
    return false;
  }
  set_pair(core, "soundcloud", "name", aza_json_str(aza_json_get(me, "username")), "token", aza_str(token));
  AzaError ignored = {0};
  stream_fetch_cloud_library(core, ask->cancel, &ignored);
  return true;
}

// With the web player's token, from signing in on soundcloud.com.
StreamTicket stream_soundcloud_sign_in(StreamCore *core, const char *token, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, 0);
  AzaStr trimmed = aza_trim(aza_str(token));
  ask->with = (void *)aza_put_text(&ask->arena, trimmed.at ? trimmed : AZA_STR(""));
  return stream_ask_go(ask, sign_in_cloud);
}

void stream_soundcloud_sign_out(StreamCore *core) {
  stream_change_settings(core, &(StreamSettingChange){"soundcloud", AZA_NONE}, 1);
}

// ---- Last.fm --------------------------------------------------------------------------------------

void stream_set_lastfm_key(StreamCore *core, const char *key, const char *secret) {
  set_pair(core, "lastfmApi", "key", aza_trim(aza_str(key)), "secret", aza_trim(aza_str(secret)));
}

void stream_lastfm_sign_out(StreamCore *core) {
  stream_change_settings(core, &(StreamSettingChange){"lastfm", AZA_NONE}, 1);
}

bool stream_lastfm_held(StreamCore *core, AzaArena *arena, StreamLastFm *lastfm) {
  const AzaJson *api = setting(core, arena, "lastfmApi");
  *lastfm = (StreamLastFm){.address = stream_instead(core, "lastfm"), .key = text_in(api, "key"), .secret = text_in(api, "secret")};
  return lastfm->key && lastfm->secret;
}

// Opens Last.fm's approval page and waits up to five minutes for it.
static bool sign_in_lastfm(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  StreamLastFm lastfm;
  AzaBuf token = {0};
  AzaBuf url = {0};
  AzaBuf session = {0};
  AzaBuf name = {0};
  if (!stream_lastfm_held(core, &ask->arena, &lastfm)) return aza_fail(error, AZA_FAILED, "Add a Last.fm API key first");
  bool good = stream_lastfm_begin(core->http, &lastfm, &token, &url, ask->cancel, error), off = false;
  if (good) {
    uint32_t mine = atomic_fetch_add(&core->lastfm_turn, 1) + 1;
    stream_show_page(core, url.at);
    good = false;
    // Asked once more after the page was closed: it may have been closed because it was done.
    for (int i = 0; i < 100 && !good && !off && aza_sleep(ask->cancel, 3000); i++) {
      off = atomic_load(&core->lastfm_turn) != mine;
      good = stream_lastfm_finish(core->http, &lastfm, token.at, &session, &name, ask->cancel, NULL);
    }
    if (!good && !off) aza_fail(error, aza_cancelled(ask->cancel) ? AZA_CANCELLED : AZA_FAILED, "Last.fm approval timed out");
  }
  if (good) set_pair(core, "lastfm", "key", aza_all(&session), "name", aza_all(&name));
  aza_free(&token);
  aza_free(&url);
  aza_free(&session);
  aza_free(&name);
  return good || off;
}

void stream_lastfm_cancel(StreamCore *core) {
  atomic_fetch_add(&core->lastfm_turn, 1);
}

StreamTicket stream_lastfm_sign_in(StreamCore *core, StreamDone done, void *context) {
  return stream_ask_go(stream_ask_new(core, done, context, 0), sign_in_lastfm);
}

typedef struct {
  AzaArena arena;
  AZA_LIST(StreamScrobble) songs;
} Scrobbles;

static bool read_scrobbles(AzaDb *db, void *context) {
  Scrobbles *its = context;
  AzaQuery *query = aza_query(db, "SELECT n, artist, track, album, at, seconds FROM scrobbles ORDER BY at LIMIT 50", "");
  while (aza_next(query)) {
    StreamScrobble song = {
        .n = aza_col_int(query, 0),
        .artist = aza_put_text(&its->arena, aza_col_str(query, 1)),
        .track = aza_put_text(&its->arena, aza_col_str(query, 2)),
        .album = aza_put_text(&its->arena, aza_col_str(query, 3)),
        .at = aza_col_int(query, 4),
        .seconds = aza_col_int(query, 5),
    };
    AZA_PUSH(&its->songs, song);
  }
  return aza_db_good(db);
}

static bool forget_scrobbles(AzaDb *db, void *context) {
  const Scrobbles *its = context;
  for (size_t i = 0; i < its->songs.count; i++) SQL_RUN(db, "DELETE FROM scrobbles WHERE n = ?1", v_int(its->songs.items[i].n));
  return aza_db_good(db);
}

// Sends what's waiting. Offline it waits for the next song.
void stream_scrobble_all(StreamCore *core) {
  AzaArena arena = {0};
  StreamLastFm lastfm;
  const char *session = text_in(setting(core, &arena, "lastfm"), "key");
  bool more = session && stream_lastfm_held(core, &arena, &lastfm);
  while (more) {
    Scrobbles some = {0};
    stream_library_read(core->lib, read_scrobbles, &some);
    more = some.songs.count && stream_lastfm_scrobble(core->http, &lastfm, session, some.songs.items, some.songs.count, core->life, NULL) &&
           stream_library_write(core->lib, forget_scrobbles, &some);
    free(some.songs.items);
    aza_arena_free(&some.arena);
  }
  aza_arena_free(&arena);
}

void stream_send_scrobbles(StreamCore *core) {
  stream_again_raise(&core->scrobbles_again);
}
