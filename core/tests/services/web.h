// The services that are asked over plain HTTP.
#pragma once

static void keep_tokens(void *context, AzaStr tokens) {
  AzaBuf *kept = context;
  aza_clear(kept);
  aza_add(kept, tokens);
}

static void web_api(void) {
  World *w = world_open(0, 0);
  AzaHttp *http = aza_http_new("Stream/2.0");
  AzaArena arena = {0};
  AzaError error = {0};
  StreamSpotifyPlaces places = {.accounts = aza_put_format(&arena, "%s/accounts", w->base).at, .api = aza_put_format(&arena, "%s/api", w->base).at};
  AzaBuf kept = {0};
  StreamWeb *web = stream_web_new(http, &places, "a client", AZA_STR("{\"access_token\":\"old\",\"refresh_token\":\"again\",\"expires_at\":1}"), keep_tokens, &kept);
  CHECK(stream_web_get(web, &arena, "/me", NULL, &error));
  CHECK_INT(world_asked(w, "tokens client_id=a%20client&grant_type=refresh_token&refresh_token=again"), 1);
  CHECK(aza_starts(aza_all(&kept), AZA_STR("{\"access_token\":\"token1\",\"refresh_token\":\"again\",\"expires_at\":")));
  CHECK_STR(stream_tokens_access(&arena, aza_all(&kept)), "token1");
  // Every page, whether it comes in an object or not.
  StreamJsonList items;
  CHECK(stream_web_all(web, &arena, "/me/tracks?limit=20", &items, NULL, &error));
  CHECK_INT(items.count, 60);
  for (size_t i = 0; i < items.count; i++) CHECK_INT(aza_json_int(items.items[i], -1), i);
  CHECK(stream_web_upto(web, &arena, "/me/tracks?limit=20", 30, &items, NULL, &error));
  CHECK_INT(items.count, 40);
  CHECK(stream_web_all(web, &arena, "/me/following", &items, NULL, &error));
  CHECK_INT(items.count, 2);
  // Busy, then a token that is no good any more.
  w->busy_429 = 1;
  w->old_token = 0;
  CHECK(stream_web_get(web, &arena, "/me", NULL, &error));
  w->old_token = 1;
  CHECK(stream_web_get(web, &arena, "/me", NULL, &error));
  CHECK_INT(world_asked(w, "tokens "), 2);
  CHECK(aza_json_is_null(stream_web_get(web, &arena, "/nothing", NULL, &error)));
  world_forget(w);
  stream_web_send(web, &arena, "PUT", "/me/library?uris=a%3Ab", AZA_NONE, NULL, NULL);
  stream_web_send(web, &arena, "POST", "/playlists", AZA_STR("{\"name\":1}"), NULL, NULL);
  CHECK_STR(aza_all(&w->log), "PUT /api/me/library uris=a%3Ab authorization:Bearer token2 content-length:0\n"
                              "POST /api/playlists authorization:Bearer token2 content-type:application/json content-length:10 7b226e616d65223a317d\n");
  CHECK_STR(aza_str(error.message), "");
  static const struct {
    const char *path;
    const char *says;
    int problem;
    int status;
  } BAD[] = {{"/gone", "Spotify doesn't have this anymore", AZA_REFUSED, 404}, {"/secret", "Spotify won't share this with the app", AZA_REFUSED, 403}, {"/broken", "not JSON", AZA_MALFORMED, 0}};
  for (size_t i = 0; i < 3; i++) {
    AzaError why = {0};
    CHECK(!stream_web_get(web, &arena, BAD[i].path, NULL, &why));
    CHECK_STR(aza_str(why.message), BAD[i].says);
    CHECK_INT(why.problem, BAD[i].problem);
    CHECK_INT(why.status, BAD[i].status);
  }
  w->busy_429 = 3;
  AzaError busy = {0};
  CHECK(!stream_web_get(web, &arena, "/me", NULL, &busy));
  CHECK_STR(aza_str(busy.message), "Spotify couldn't answer (429)");
  w->offline = true;
  AzaError away = {0};
  CHECK(!stream_web_get(web, &arena, "/me", NULL, &away));
  CHECK_INT(away.problem, AZA_NO_NETWORK);
  w->offline = false;
  stream_web_drop(stream_web_hold(web));
  stream_web_drop(web);
  web = stream_web_new(http, &places, "c", AZA_STR("{\"access_token\":\"old\",\"refresh_token\":\"revoked\",\"expires_at\":1}"), NULL, NULL);
  AzaError revoked = {0};
  CHECK(!stream_web_get(web, &arena, "/me", NULL, &revoked));
  CHECK_STR(aza_str(revoked.message), "Spotify token request failed (400 Bad Request): the grant expired or was revoked; sign in again");
  stream_web_drop(web);
  web = stream_web_new(http, &places, "c", AZA_STR("rubbish"), NULL, NULL);
  AzaError none = {0};
  CHECK(!stream_web_get(web, &arena, "/me", NULL, &none));
  CHECK_STR(aza_str(none.message), "sign in to Spotify again");
  stream_web_drop(web);
  aza_free(&kept);
  aza_arena_free(&arena);
  aza_http_free(http);
  world_close(w);
}

// ---- approving ----------------------------------------------------------------------------------------------------------------

typedef struct {
  const char *answer;  // with %s for the state
  const char *first;   // a request that comes before it, or NULL
  char url[2048];
  uint16_t port;
  AzaThread *browser;
  AzaBuf page;
} Browser;

static AzaBuf visit(uint16_t port, const char *target) {
  AzaBuf page = {0};
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in there = {.sin_len = sizeof there, .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  if (connect(fd, (struct sockaddr *)&there, sizeof there) == 0) {
    AzaBuf request = {0};
    aza_add_format(&request, "GET %s HTTP/1.1\r\nHost: x\r\n\r\n", target);
    world_send(fd, aza_all(&request));
    aza_free(&request);
    char piece[1024];
    ssize_t got;
    while ((got = recv(fd, piece, sizeof piece, 0)) > 0) aza_add(&page, aza_bytes(piece, (size_t)got));
  }
  close(fd);
  return page;
}

static void browse_back(void *context) {
  Browser *browser = context;
  AzaStr url = aza_str(browser->url);
  aza_split(&url, AZA_STR("&state="));
  AzaStr state = aza_split(&url, AZA_STR("&"));
  if (browser->first) {
    AzaBuf page = visit(browser->port, browser->first);
    aza_free(&page);
  }
  AzaBuf target = {0};
  aza_add(&target, aza_str(browser->answer));
  aza_add(&target, state);
  browser->page = visit(browser->port, target.at);
  aza_free(&target);
}

static void show_page(void *context, const char *url) {
  Browser *browser = context;
  strlcpy(browser->url, url, sizeof browser->url);
  if (browser->answer) browser->browser = aza_thread_new("browser", AZA_QUICK, browse_back, browser);
}

static uint16_t free_port(void) {
  uint16_t port = 0;
  close(world_listen(&port));
  return port;
}

static void approval(void) {
  World *w = world_open(0, 0);
  AzaHttp *http = aza_http_new("Stream/2.0");
  AzaArena arena = {0};
  StreamSpotifyPlaces places = {.accounts = aza_put_format(&arena, "%s/accounts", w->base).at, .api = ""};
  static const struct {
    const char *first;
    const char *answer;
    const char *says;
    const char *page;
  } CASES[] = {
      {NULL, "/login?code=a%2Bcode&state=", "", "Signed in. You can return to Stream."},
      {"/favicon.ico", "/login?code=1&state=", "", "Signed in."},
      {"/login?code=1&state=somebody", "/login?code=1&state=", "", "Signed in."},
      {"nonsense", "/login?code=1&state=", "", "Signed in."},
      {NULL, "/login?error=access_denied&state=", "Access wasn't allowed in Spotify.", "Sign-in was not completed."},
      {NULL, "/login?error=server_error&state=", "Spotify didn't complete the sign-in (server_error).", "Sign-in was not completed."},
  };
  for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
    Browser browser = {.first = CASES[i].first, .answer = CASES[i].answer, .port = free_port()};
    AzaBuf tokens = {0};
    AzaError error = {0};
    bool good = stream_authorize_on(browser.port, http, &places, STREAM_APPROVE_WEB, "a client", show_page, &browser, &tokens, NULL, &error);
    aza_thread_join(browser.browser);
    CHECK_STR(aza_str(error.message), CASES[i].says);
    CHECK_INT(good, !CASES[i].says[0]);
    CHECK(aza_find(aza_all(&browser.page), aza_str(CASES[i].page)) >= 0);
    if (good) CHECK(aza_starts(aza_all(&tokens), AZA_STR("{\"access_token\":\"token")) && aza_find(aza_all(&tokens), AZA_STR("\"refresh_token\":\"again\"")) > 0);
    if (i == 0) {
      AzaStr page = aza_put_format(&arena, "%s/authorize?response_type=code&client_id=a%%20client&scope=playlist-modify-private%%20playlist-modify-public%%20", places.accounts);
      CHECK(aza_starts(aza_str(browser.url), page));
      CHECK(strstr(browser.url, aza_put_format(&arena, "&redirect_uri=http%%3A%%2F%%2F127.0.0.1%%3A%u%%2Flogin&state=", browser.port).at));
      CHECK(strstr(browser.url, "&code_challenge_method=S256&code_challenge=") && aza_ends(aza_str(browser.url), AZA_STR("&show_dialog=false")));
      // The code that came goes back with what the challenge was made of.
      AzaStr form = aza_all(&w->log);
      CHECK(aza_find(form, AZA_STR("client_id=a%20client&grant_type=authorization_code&code=a%2Bcode&redirect_uri=http%3A%2F%2F127.0.0.1%3A")) >= 0);
      aza_split(&form, AZA_STR("code_verifier="));
      AzaStr verifier = aza_split(&form, AZA_STR("\n"));
      CHECK_INT(verifier.length, 64);
      uint8_t digest[CC_SHA256_DIGEST_LENGTH];
      CC_SHA256(verifier.at, (CC_LONG)verifier.length, digest);
      AzaBuf challenge = {0};
      aza_add_text(&challenge, "code_challenge=");
      aza_add_base64(&challenge, aza_bytes(digest, sizeof digest), AZA_BASE64_URL);
      CHECK(strstr(browser.url, challenge.at));
      aza_free(&challenge);
    }
    aza_free(&browser.page);
    aza_free(&tokens);
  }
  // A cancel lets go of the port at once: the next one gets it.
  uint16_t port = free_port();
  for (int i = 0; i < 2; i++) {
    Browser browser = {0};
    Later later = {aza_cancel_new(NULL), 20};
    AzaThread *thread = aza_thread_new("cancel", AZA_QUICK, cancel_after, &later);
    AzaBuf tokens = {0};
    AzaError error = {0};
    uint64_t since = aza_ticks_ms();
    CHECK(!stream_authorize_on(port, http, &places, STREAM_APPROVE_PLAYBACK, stream_playback_client, show_page, &browser, &tokens, later.cancel, &error));
    CHECK_INT(error.problem, AZA_CANCELLED);
    CHECK(aza_ticks_ms() - since < 1000);
    CHECK(strstr(browser.url, "&scope=streaming&"));
    aza_thread_join(thread);
    aza_cancel_drop(later.cancel);
  }
  int taken = world_listen(&port);
  AzaError error = {0};
  AzaBuf tokens = {0};
  CHECK(!stream_authorize_on(port, http, &places, STREAM_APPROVE_WEB, "c", show_page, &(Browser){0}, &tokens, NULL, &error));
  CHECK_STR(aza_str(error.message),
            aza_put_format(&arena, "Port %u is in use, so Spotify can't hand the sign-in back. Quit whatever is using it (another copy of Stream?) and try again.: Address already in use (os error 48)", port).at);
  close(taken);
  aza_arena_free(&arena);
  aza_http_free(http);
  world_close(w);
}

// ---- SoundCloud -------------------------------------------------------------------------------------------------------------------

typedef struct {
  char client[64];
  int set;
} KeptClient;

static char *get_kept(void *context, const char *key) {
  KeptClient *kept = context;
  return strcmp(key, "soundcloud.client_id") == 0 && kept->client[0] ? strdup(kept->client) : NULL;
}

static void set_kept(void *context, const char *key, const char *value) {
  KeptClient *kept = context;
  if (strcmp(key, "soundcloud.client_id") == 0) strlcpy(kept->client, value, sizeof kept->client);
  kept->set++;
}

static void soundcloud(void) {
  Device d = device_open();
  World *w = d.world;
  AzaArena *arena = &d.arena;
  AzaError error = {0};
  KeptClient kept = {.client = "turnedoverclientid00"};
  StreamKept keep = {&kept, get_kept, set_kept};
  char audio[96];
  snprintf(audio, sizeof audio, "%s/soundcloud", d.folder);
  StreamCloud *cloud = stream_cloud_new(d.http, &keep, aza_put_format(arena, "%s/sc-web", w->base).at, aza_put_format(arena, "%s/sc-api", w->base).at, audio);
  // The id it has is no good: found again, once, and kept.
  CHECK(!stream_cloud_signed_in(cloud));
  CHECK(!stream_cloud_get(cloud, arena, "/me", NULL, &error));
  CHECK_STR(aza_str(error.message), "Sign in to SoundCloud again");
  CHECK_STR(aza_str(kept.client), "webplayerclientid0001");
  CHECK_INT(kept.set, 1);
  stream_cloud_set_token(cloud, "2-1");
  CHECK(stream_cloud_signed_in(cloud));
  error = (AzaError){0};
  CHECK_INT(aza_json_int(aza_json_get(stream_cloud_get(cloud, arena, "/me", NULL, &error), "id"), 0), 7);
  world_forget(w);
  CHECK(aza_json_is_null(stream_cloud_send(cloud, arena, "PUT", "/playlists/3?a=b", AZA_STR("{}"), NULL, &error)));
  CHECK_STR(aza_all(&w->log), "sc PUT /sc-api/playlists/3?a=b&client_id=webplayerclientid0001 auth:OAuth 2-1 agent:Mozilla/5.0  {}\n");
  StreamJsonList items;
  CHECK(stream_cloud_all(cloud, arena, "/users/7/likes", &items, NULL, &error));
  CHECK_INT(items.count, 4);
  CHECK(stream_cloud_upto(cloud, arena, "/users/7/likes", 2, &items, NULL, &error));
  CHECK_INT(items.count, 2);
  // By number, in their order, those that are still there, fifty at a time.
  uint64_t numbers[60];
  for (uint64_t i = 0; i < 60; i++) numbers[i] = i == 7 ? 99 : 200 - i;
  StreamStreamedList rows;
  world_forget(w);
  CHECK(stream_cloud_tracks(cloud, arena, numbers, 60, &rows, NULL, &error));
  CHECK_INT(rows.count, 59);
  CHECK_INT(world_asked(w, "/sc-api/tracks?ids="), 2);
  CHECK_STR(stream_str(rows.items[0].id), "soundcloud:track:200");
  CHECK_STR(stream_str(rows.items[7].id), "soundcloud:track:192");
  CHECK_STR(stream_str(rows.items[58].id), "soundcloud:track:141");
  CHECK_STR(aza_str(rows.items[0].art), "http://x/a-t500x500.jpg");
  CHECK_STR(aza_str(rows.items[0].isrc), "USNC1");
  AzaError busy = {0};
  CHECK(!stream_cloud_get(cloud, arena, "/busy", NULL, &busy));
  CHECK_STR(aza_str(busy.message), "SoundCloud is busy; try again shortly");

  // A song, in pieces that don't come in order.
  char path[1024];
  char extension[8];
  bool encrypted;
  CHECK(stream_cloud_audio(cloud, stream_id("soundcloud:track:12"), path, extension, &encrypted, NULL, &error));
  CHECK_STR(aza_str(error.message), "");
  CHECK_STR(aza_str(extension), "m4a");
  AzaBuf file = {0};
  AzaBuf want = {0};
  CHECK(aza_read_file(&file, path, NULL));
  for (int part = -1; part < 24; part++) {
    for (int i = 0; i < 1000; i++) aza_add_format(&want, "%d,", part < 0 ? 0 : part);
  }
  CHECK(aza_same(aza_all(&file), aza_all(&want)));
  world_forget(w);
  CHECK(stream_cloud_audio(cloud, stream_id("soundcloud:track:12"), path, extension, &encrypted, NULL, &error));
  CHECK_INT(w->log.length, 0);
  CHECK(stream_cloud_audio(cloud, stream_id("soundcloud:track:13"), path, extension, &encrypted, NULL, &error));
  CHECK_STR(aza_str(extension), "mp3");
  CHECK(!stream_cloud_audio(cloud, stream_id("soundcloud:track:14"), path, extension, &encrypted, NULL, &error));
  CHECK(encrypted);
  CHECK_INT(world_asked(w, "/drm"), 0);
  // One piece missing: no song, and nothing left of it.
  AzaError away = {0};
  CHECK(!stream_cloud_audio(cloud, stream_id("soundcloud:track:15"), path, extension, &encrypted, NULL, &away));
  CHECK_INT(away.problem, AZA_NO_NETWORK);
  CHECK(!encrypted);
  int left = 0;
  DIR *folder = opendir(audio);
  for (struct dirent *entry = readdir(folder); entry; entry = readdir(folder)) left += entry->d_name[0] != '.';
  closedir(folder);
  CHECK_INT(left, 2);
  AzaError not_its = {0};
  CHECK(!stream_cloud_audio(cloud, stream_id("spotify:track:12"), path, extension, &encrypted, NULL, &not_its));
  CHECK_STR(aza_str(not_its.message), "not a SoundCloud song");
  aza_free(&file);
  aza_free(&want);
  stream_cloud_free(cloud);
  device_close(&d);
}

// ---- Last.fm, LRCLIB, the old node ---------------------------------------------------------------------------------------------------

static void last_fm(void) {
  World *w = world_open(0, 0);
  AzaHttp *http = aza_http_new("Stream/2.0");
  AzaArena arena = {0};
  AzaError error = {0};
  StreamLastFm lastfm = {.address = aza_put_format(&arena, "%s/lastfm", w->base).at, .key = "KEY", .secret = "SECRET"};
  AzaBuf a = {0};
  AzaBuf b = {0};
  CHECK(stream_lastfm_begin(http, &lastfm, &a, &b, NULL, &error));
  CHECK_STR(aza_all(&a), "t");
  CHECK_STR(aza_all(&b), "https://www.last.fm/api/auth/?api_key=KEY&token=t");
  // md5 of "api_keyKEYmethodauth.getTokenSECRET".
  CHECK_STR(aza_all(&w->log), "lastfm GET api_key=KEY&method=auth.getToken&api_sig=" "66ee63a18da3c919f987b342697d913c" "&format=json\n");
  aza_clear(&a);
  aza_clear(&b);
  CHECK(stream_lastfm_finish(http, &lastfm, "t", &a, &b, NULL, &error));
  CHECK_STR(aza_all(&a), "sk");
  CHECK_STR(aza_all(&b), "ada");
  AzaError early = {0};
  CHECK(!stream_lastfm_finish(http, &lastfm, "early", &a, &b, NULL, &early));
  CHECK_STR(aza_str(early.message), "Last.fm error 14: Unauthorized Token");
  CHECK_INT(early.problem, AZA_REFUSED);
  CHECK_INT(early.status, 14);
  StreamScrobble songs[60];
  for (int i = 0; i < 60; i++) songs[i] = (StreamScrobble){.artist = "Ä & B", .track = "T", .album = "", .at = 1700000000 + i, .seconds = 180};
  world_forget(w);
  CHECK(stream_lastfm_scrobble(http, &lastfm, "sk", songs, 60, NULL, &error));
  CHECK_INT(world_asked(w, "timestamp%5B"), 50);
  CHECK_INT(world_asked(w, "artist%5B49%5D=%C3%84%20%26%20B"), 1);
  CHECK_INT(world_asked(w, "&api_sig=" "c938e222350cdd6de03934eef8f8811c" "&format=json"), 1);
  CHECK(stream_lastfm_now_playing(http, &lastfm, "sk", &songs[0], NULL, &error));
  CHECK_INT(world_asked(w, "album=&api_key=KEY&artist=%C3%84%20%26%20B&duration=180&method=track.updateNowPlaying&sk=sk&track=T&api_sig="), 1);
  CHECK_STR(aza_str(error.message), "");
  aza_free(&a);
  aza_free(&b);
  aza_arena_free(&arena);
  aza_http_free(http);
  world_close(w);
}

static void lrclib(void) {
  World *w = world_open(0, 0);
  AzaHttp *http = aza_http_new("Stream/2.0");
  AzaArena arena = {0};
  const char *address = aza_put_format(&arena, "%s/lyrics", w->base).at;
  static const struct {
    const char *title;
    const char *first;  // NULL: it has none
  } CASES[] = {{"Known", "One"}, {"Silent", NULL}, {"Unknown", NULL}, {"Other", "Near"}};
  for (size_t i = 0; i < 4; i++) {
    AzaError error = {0};
    StreamLyrics lyrics = {0};
    bool found = true;
    CHECK(stream_lrclib(http, address, &arena, "A", CASES[i].title, "B", 61000, &lyrics, &found, NULL, &error));
    CHECK_INT(found, CASES[i].first != NULL);
    if (found) CHECK_STR(aza_str(lyrics.lines[0].text), CASES[i].first);
    if (found) CHECK_STR(aza_str(lyrics.source), "LRCLIB");
  }
  CHECK_INT(world_asked(w, "lyrics /lyrics/get?artist_name=A&track_name=Known&album_name=B&duration=61\n"), 1);
  CHECK_INT(world_asked(w, "lyrics /lyrics/search?artist_name=A&track_name=Other\n"), 1);
  AzaError error = {0};
  StreamLyrics lyrics;
  bool found;
  CHECK(!stream_lrclib(http, address, &arena, "A", "Odd", "B", 61000, &lyrics, &found, NULL, &error));
  CHECK_INT(error.problem, AZA_REFUSED);
  w->offline = true;
  error = (AzaError){0};
  CHECK(!stream_lrclib(http, address, &arena, "A", "Known", "B", 61000, &lyrics, &found, NULL, &error));
  CHECK_INT(error.problem, AZA_NO_NETWORK);
  aza_arena_free(&arena);
  aza_http_free(http);
  world_close(w);
}

static bool prove(void *context, AzaStr challenge, AzaBuf *certificate, AzaBuf *proof, AzaCancel *cancel, AzaError *error) {
  (void)cancel;
  (void)error;
  (*(int *)context)++;
  aza_add_text(certificate, "me");
  aza_add(proof, challenge);
  return true;
}

static void proved(void *context) {
  *(int *)context += 100;
}

static void old_node(void) {
  World *w = world_open(0, 0);
  AzaHttp *http = aza_http_new("Stream/2.0");
  AzaArena arena = {0};
  AzaError error = {0};
  int proofs = 0;
  StreamOldNode *node = stream_old_node_new(http, aza_put_format(&arena, "%s/node", w->base).at, prove, &proofs, proved);
  AzaBuf out = {0};
  CHECK(stream_old_node_read(node, "parts", 2, 3, &out, NULL, &error));
  CHECK_STR(aza_all(&out), "234");
  CHECK_INT(world_asked(w, "node bytes=2-4"), 1);
  CHECK_STR(aza_all(&w->proof), "{\"certificate\":\"bWU=\",\"proof\":\"Y2hhbGxlbmdl\",\"challenge\":\"Y2hhbGxlbmdl\"}");
  // The whole of it, from one that doesn't do parts; and past its end.
  aza_clear(&out);
  CHECK(stream_old_node_read(node, "whole", 7, 30, &out, NULL, &error));
  CHECK_STR(aza_all(&out), "789");
  CHECK(stream_old_node_read(node, "whole", 70, 30, &out, NULL, &error));
  CHECK_INT(out.length, 3);
  CHECK_INT(proofs, 1);
  w->old_token = 1;
  CHECK(stream_old_node_read(node, "whole", 0, 1, &out, NULL, &error));
  CHECK_INT(proofs, 2);
  w->old_token = 2;
  static const struct {
    const char *hash;
    const char *says;
    int problem;
  } BAD[] = {{"whole", "the Stream node doesn't let this device in", AZA_REFUSED}, {"none", "the device that has this song hasn't sent it yet", AZA_MISSING}, {"odd", "the Stream node answered 500", AZA_REFUSED}};
  for (size_t i = 0; i < 3; i++) {
    AzaError why = {0};
    CHECK(!stream_old_node_read(node, BAD[i].hash, 0, 1, &out, NULL, &why));
    CHECK_STR(aza_str(why.message), BAD[i].says);
    CHECK_INT(why.problem, BAD[i].problem);
  }
  stream_old_node_drop(stream_old_node_hold(node));
  CHECK_INT(proofs, 3);
  stream_old_node_drop(node);
  CHECK_INT(proofs, 103);
  aza_free(&out);
  aza_arena_free(&arena);
  aza_http_free(http);
  world_close(w);
}
