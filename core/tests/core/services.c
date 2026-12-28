// Spotify, SoundCloud and your own files side by side: SoundCloud without an account, each song once in search as its
// best copy, and services turned off.
#include "device.h"

static World *three_services(void) {
  World *w = world_new();
  world_song(w, "tunnel", "Tunnel", "Neon Coast", 6000, "USNC10000002");
  world_upload(w, 12, "Neon Coast - Tunnel", "neoncoast", 6000, NULL, false, "");
  world_upload(w, 13, "Tunnel Vision (Live)", "tv", 6000, NULL, false, "");
  // A label's release: SoundCloud only has it encrypted.
  world_upload(w, 14, "Overpass", "Neon Coast", 6000, "USNC10000003", true, "");
  return w;
}

static const StreamResults *found(Device *d, const char *query) {
  StreamSearch *search = stream_search_open(d->core);
  const StreamResults *results = results_of(d, search, query, STREAM_FIND_ALL, true);
  stream_search_close(search);
  return results;
}

// Its place among the results, or below 0.
static int place_of(const StreamResults *r, const char *id) {
  for (uint32_t i = 0; i < r->items.count; i++) {
    if (strcmp(stream_text(r->items.items[i].id), id) == 0) return (int)i;
  }
  return -1;
}

// The songs alone, their ids without `spotify:track:` or `soundcloud:track:`.
static const char *songs_in(const StreamResults *r) {
  AzaBuf ids = {0};
  for (uint32_t i = 0; i < r->items.count; i++) {
    if (r->items.items[i].kind == STREAM_TRACK) add_title(&ids, stream_id_rest(stream_str(r->items.items[i].id)).at);
  }
  const char *text = keep_text(ids.at);
  aza_free(&ids);
  return text;
}

static void turn_off(Device *d, uint32_t services) {
  const StreamPreferences *now = stream_preferences(d->core);
  StreamPreferences p = *now;
  p.services_off = services;
  stream_set_preferences(d->core, &p);
  aza_snap_drop(now);
}

static void search_shows_each_song_once_as_its_best_copy(void) {
  World *w = three_services();
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "tunnel");
  CHECK_INT(r->problem_count, 0);
  // Your FLAC beats Spotify's Ogg and SoundCloud's AAC of the same song; the live take is another song.
  int tunnels = 0;
  bool yours = false;
  for (uint32_t i = 0; i < r->items.count; i++) {
    const StreamItem *item = &r->items.items[i];
    yours = yours || (item->source == STREAM_LOCAL && item->kind == STREAM_TRACK);
    tunnels += item->kind == STREAM_TRACK && strstr(item->title, "Tunnel") && !strstr(item->title, "Live");
  }
  CHECK(yours && tunnels == 1);
  CHECK(place_of(r, "spotify:track:tunnel") < 0 && place_of(r, "soundcloud:track:12") < 0 && place_of(r, "soundcloud:track:13") >= 0);
  aza_snap_drop(r);
  // Without your files, Spotify's Ogg 320 beats SoundCloud's AAC 160.
  turn_off(mac, 1 << STREAM_LOCAL);
  r = found(mac, "tunnel");
  CHECK(place_of(r, "spotify:track:tunnel") >= 0 && place_of(r, "soundcloud:track:12") < 0);
  aza_snap_drop(r);
  // Off, a service isn't asked at all.
  size_t asked = world_requests(w, "/spotify/search");
  turn_off(mac, 1 << STREAM_LOCAL | 1 << STREAM_SPOTIFY);
  r = found(mac, "tunnel");
  for (uint32_t i = 0; i < r->items.count; i++) CHECK_INT(r->items.items[i].source, STREAM_SOUNDCLOUD);
  CHECK(place_of(r, "soundcloud:track:12") >= 0);
  aza_snap_drop(r);
  CHECK_INT(world_requests(w, "/spotify/search"), asked);
  device_free(mac);
}

static void a_release_spotifys_search_left_out_shows_as_spotifys(void) {
  World *w = world_new();
  // The single and the album: one song on Spotify.
  world_song(w, "bound2", "Bound 2", "Kanye West", 229000, "USUM71307523");
  world_song(w, "bound2album", "Bound 2", "Kanye West", 229000, "USUM71307523");
  // The label's upload, which Spotify's search for these words doesn't find.
  world_upload(w, 41, "Bound 2 (Album Version (Explicit))", "Kanye West", 229000, "USUM71307523", true, "");
  // A release Spotify doesn't have, and an upload only SoundCloud has.
  world_upload(w, 42, "Lost Album Version", "Label Act", 200000, "QZ0000000099", false, "");
  world_upload(w, 43, "Album Version Freestyle", "someone", 90000, NULL, false, "");
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "album version");
  CHECK_INT(r->problem_count, 0);
  CHECK(strstr(songs_in(r), "bound2"));
  CHECK(place_of(r, "soundcloud:track:41") < 0 && place_of(r, "soundcloud:track:42") >= 0 && place_of(r, "soundcloud:track:43") >= 0);
  // Known now, found or not: searching again asks Spotify only its own search.
  size_t asked = world_requests(w, "/spotify/search");
  const StreamResults *again = found(mac, "album version");
  CHECK_STR(aza_str(songs_in(again)), songs_in(r));
  CHECK_INT(world_requests(w, "/spotify/search"), asked + 1);
  aza_snap_drop(again);
  aza_snap_drop(r);
  // Spotify's two copies of it, and SoundCloud's, are one result.
  r = found(mac, "bound 2");
  int bounds = 0;
  for (uint32_t i = 0; i < r->items.count; i++) {
    const StreamItem *item = &r->items.items[i];
    if (item->kind != STREAM_TRACK || strncmp(item->title, "Bound 2", 7) != 0) continue;
    CHECK_INT(item->source, STREAM_SPOTIFY);
    bounds++;
  }
  CHECK_INT(bounds, 1);
  aza_snap_drop(r);
  device_free(mac);
}

static void an_artists_name_finds_the_artist_then_their_songs(void) {
  static const char *const songs[][2] = {{"outofmymind", "OUT OF MY MIND"}, {"mercy", "Mercy"}, {"famous", "Famous"}, {"runaway", "Runaway"}, {"bound2", "Bound 2"}};
  static const char *const artists[][2] = {{"kanyewest", "Kanye West"}, {"lover", "Kanye West Lover"}, {"kanman", "Kanye West for KanMan Productions, Inc. and Krazy Kat Catalogue, Inc."}};
  World *w = world_new();
  for (int i = 0; i < 3; i++) world_add(w, &w->spotify_artists, "{\"uri\":\"spotify:artist:%s\",\"name\":\"%s\",\"images\":[]}", artists[i][0], artists[i][1]);
  for (int i = 0; i < 5; i++) world_song(w, songs[i][0], songs[i][1], "Kanye West", 200000, songs[i][0]);
  world_add(w, &w->spotify_found, "{\"uri\":\"spotify:playlist:best\",\"name\":\"The Best of Kanye West\",\"owner\":{\"display_name\":\"Yeezzyy\"},\"images\":[]}");
  world_add(w, &w->spotify_shows, "{\"uri\":\"spotify:show:pod1\",\"name\":\"kanye west\",\"publisher\":\"someone\",\"images\":[]}");
  world_add(w, &w->spotify_shows, "{\"uri\":\"spotify:show:pod2\",\"name\":\"KANYE WEST\",\"publisher\":\"someone\",\"images\":[]}");
  world_add(w, &w->soundcloud_users, "{\"kind\":\"user\",\"id\":88,\"username\":\"Kanye West\",\"followers_count\":12}");
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "kanye west");
  CHECK_INT(place_of(r, "spotify:artist:kanyewest"), 0);
  // Every song comes before what's only named after him: podcasts, other accounts. His songs in Spotify's order.
  int last = place_of(r, "spotify:track:bound2");
  static const char *const named[] = {"spotify:show:pod1", "spotify:show:pod2", "spotify:artist:lover", "spotify:artist:kanman", "soundcloud:artist:88"};
  for (int i = 0; i < 5; i++) CHECK(place_of(r, named[i]) > last);
  CHECK_STR(aza_str(songs_in(r)), "outofmymind|mercy|famous|runaway|bound2");
  aza_snap_drop(r);
  device_free(mac);
}

static void search_puts_what_you_typed_first_whichever_service_has_it(void) {
  World *w = world_new();
  // As Spotify answers it: its nearest song first, then ones that share a word or two.
  world_song(w, "shah", "Who Will Find Me - Original Summer Sunrise Mix", "DJ Shah", 6000, "DE0000000003");
  world_song(w, "fall", "When Will You Fall For Me", "Vika & Linda", 6000, "AU0000000001");
  world_song(w, "found", "You Will Be Found", "Ben Platt", 6000, "US0000000002");
  world_upload(w, 21, "Who Will Find Me", "K.ONE", 6000, NULL, false, "");
  world_upload(w, 22, "Etenee x Who Will Find Me", "Real José", 6000, NULL, false, "");
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "who will find me kone");
  CHECK(strncmp(songs_in(r), "21|", 3) == 0);
  // SoundCloud's other near match before Spotify's loose ones, Spotify's in its order, nothing dropped.
  CHECK(place_of(r, "soundcloud:track:22") >= 0 && place_of(r, "soundcloud:track:22") < place_of(r, "spotify:track:fall"));
  CHECK(place_of(r, "spotify:track:shah") >= 0 && place_of(r, "spotify:track:shah") < place_of(r, "spotify:track:found"));
  aza_snap_drop(r);
  // Typed the way it's written, or with a slip, it's the same song.
  static const char *const queries[] = {"who will find me k.one", "who will find me k one", "who wil find me kone"};
  for (int i = 0; i < 3; i++) {
    r = found(mac, queries[i]);
    CHECK(strncmp(songs_in(r), "21|", 3) == 0);
    aza_snap_drop(r);
  }
  device_free(mac);
}

static void accounts_that_only_share_a_songs_name_come_after_the_song(void) {
  World *w = world_new();
  world_song(w, "sicko", "SICKO MODE", "Travis Scott", 312000, "USSM11806475");
  world_upload(w, 31, "SICKO MODE", "Travis Scott", 312000, NULL, false, ",\"playback_count\":71713494");
  world_upload(w, 32, "Sicko mode", "someone", 150000, NULL, false, ",\"playback_count\":412");
  world_add(w, &w->soundcloud_users, "{\"kind\":\"user\",\"id\":77,\"username\":\"sicko mode\",\"followers_count\":153}");
  // Spotify has an artist by that name too, who isn't who the song is by.
  world_add(w, &w->spotify_artists, "{\"uri\":\"spotify:artist:sickomode\",\"name\":\"Sicko Mode\",\"images\":[]}");
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "sicko mode");
  // The song both services have, once; then what only SoundCloud has, as SoundCloud ranks it.
  CHECK_INT(place_of(r, "spotify:track:sicko"), 0);
  CHECK(place_of(r, "soundcloud:track:31") < 0);
  CHECK(place_of(r, "soundcloud:track:32") > 0 && place_of(r, "soundcloud:artist:77") > 0 && place_of(r, "spotify:artist:sickomode") > 0);
  aza_snap_drop(r);
  device_free(mac);
}

static bool has_cloud(const StreamResults *r) {
  bool has = false;
  for (uint32_t i = 0; i < r->items.count; i++) has = has || r->items.items[i].source == STREAM_SOUNDCLOUD;
  return has;
}

static void soundcloud_finds_its_client_id_again_when_it_changes(void) {
  World *w = three_services();
  Device *mac = device_online(w);
  const StreamResults *r = found(mac, "tunnel");
  CHECK(has_cloud(r));
  aza_snap_drop(r);
  pthread_mutex_lock(&w->lock);
  snprintf(w->client_id, sizeof w->client_id, "turnedover0000000002");
  pthread_mutex_unlock(&w->lock);
  r = found(mac, "tunnel");
  CHECK(r->problem_count == 0 && has_cloud(r));
  aza_snap_drop(r);
  CHECK_INT(world_requests(w, "/sc-web/assets/49-app.js"), 2);
  device_free(mac);
}

static bool is_playing_now(Device *d, void *context) {
  (void)context;
  return status(d) == STREAM_PLAYING;
}

static void a_soundcloud_song_plays_without_an_account(void) {
  World *w = three_services();
  Device *mac = device_online(w);
  Ear ear = ear_on(mac, 44100);
  // Only SoundCloud, or search shows your FLAC of the same song instead.
  turn_off(mac, 1 << STREAM_LOCAL | 1 << STREAM_SPOTIFY);
  const StreamResults *r = found(mac, "tunnel");
  CHECK(place_of(r, "soundcloud:track:12") >= 0);
  aza_snap_drop(r);
  FINE(mac, stream_play_item(mac->core, stream_id("soundcloud:track:12"), false, got_it, &got));
  until(mac, 5, "the upload to play", is_playing_now, NULL);
  PLAYING(mac, "Neon Coast - Tunnel");
  ear_hear(&ear, 44100);
  CHECK(stream_position_ms(mac->core) > 0);
  const StreamPlayer *player = stream_player(mac->core);
  CHECK_STR(aza_str(player->track->quality), "AAC 160");
  aza_snap_drop(player);
  CHECK_STR(aza_str(said(mac, 0)), "");
  ear_free(&ear);
  device_free(mac);
}

static void an_encrypted_soundcloud_song_plays_from_your_files(void) {
  World *w = three_services();
  Device *mac = device_online(w);
  Ear ear = ear_on(mac, 44100);
  // Search shows your FLAC of it while your files are on; this is the SoundCloud copy, played.
  turn_off(mac, 1 << STREAM_LOCAL);
  const StreamResults *r = found(mac, "overpass");
  CHECK(place_of(r, "soundcloud:track:14") >= 0);
  aza_snap_drop(r);
  turn_off(mac, 0);
  FINE(mac, stream_play_item(mac->core, stream_id("soundcloud:track:14"), false, got_it, &got));
  ear_hear(&ear, 44100);
  CHECK(stream_position_ms(mac->core) > 0);
  CHECK_STR(aza_str(said(mac, 0)), "");
  CHECK_INT(world_requests(w, "/cdn/"), 0);  // the encrypted stream isn't fetched
  ear_free(&ear);
  device_free(mac);
}

static void signed_in_to_soundcloud_its_playlists_come(void) {
  World *w = three_services();
  world_list(w, false, "31", "Night Drives", "12");
  Device *mac = device_online(w);
  Got wrong = GOT(mac, stream_soundcloud_sign_in(mac->core, "wrong", got_it, &got));
  CHECK_INT(wrong.error, STREAM_FAILED);
  const StreamAccount *account = stream_account(mac->core);
  CHECK(!account->soundcloud_user);
  aza_snap_drop(account);
  FINE(mac, stream_soundcloud_sign_in(mac->core, SOUNDCLOUD_TOKEN, got_it, &got));
  SHELF(mac, STREAM_PLAYLISTS, "Night Drives");
  StreamId id = stream_id("soundcloud:playlist:31");
  StreamPageFeed *feed = stream_page_open(mac->core, id);
  FINE(mac, stream_page_refresh(feed, got_it, &got));
  SONGS(mac, stream_songs_of(id), "Neon Coast - Tunnel");
  stream_page_close(feed);
  stream_soundcloud_sign_out(mac->core);
  SHELF(mac, STREAM_PLAYLISTS, "");
  device_free(mac);
}

static bool fetched_ahead(Device *d, void *context) {
  (void)context;
  return world_requests(d->world, "/cdn/12/") > 1;
}

static void the_next_song_from_a_service_is_fetched_ahead(void) {
  World *w = three_services();
  Device *mac = device_online(w);
  aza_snap_drop(found(mac, "tunnel"));
  device_ends(mac);
  Ear ear = ear_on(mac, 44100);
  play(mac, stream_these((StreamId[]){stream_id("soundcloud:track:13"), stream_id("soundcloud:track:12")}, 2), 0);
  ear_hear(&ear, 4096);
  until(mac, 5, "both songs to be fetched", fetched_ahead, NULL);
  ear_hear_out(&ear);
  CHECK(ear.count > 2 * 6 * 44100 - 9000);
  ear_free(&ear);
  device_free(mac);
}

static void revoke_login(Device *d) {
  set_secret(d, "spotify.playback", "revoked");
}

static bool has_no_login(Device *d, void *context) {
  (void)context;
  return !has_secret(d, "spotify.playback");
}

static void a_sign_in_that_spotify_revoked_is_dropped_and_said(void) {
  Device *mac = device_new((Setup){.world = world_new(), .before = revoke_login});
  until(mac, 5, "the credentials to be dropped", has_no_login, NULL);
  // Without a client ID there's nothing to approve, and it says so.
  Got answer = GOT(mac, stream_spotify_sign_in(mac->core, got_it, &got));
  CHECK(answer.error == STREAM_FAILED && strstr(answer.message, "Client ID"));
  const StreamAccount *account = stream_account(mac->core);
  CHECK(!account->spotify_playback && account->sign_in == STREAM_SIGN_IN_FAILED && strstr(account->sign_in_problem, "Client ID"));
  aza_snap_drop(account);
  device_free(mac);
}

// Called off, nothing is told; a newer search ends the older one.
static void what_is_called_off_never_answers(void) {
  Device *mac = device_mac();
  Got first = {0};
  Got second = {0};
  StreamTicket ticket = stream_look_up(mac->core, song_named(mac, "Dew").id, got_it, &first);
  stream_cancel(mac->core, ticket);
  stream_look_up(mac->core, song_named(mac, "Dew").id, got_it, &second);
  wait_for(mac, &second, "the second");
  aza_sleep(NULL, 50);
  pump(mac);
  CHECK(!first.done && strcmp(second.title, "Dew") == 0);
  StreamSearch *search = stream_search_open(mac->core);
  stream_search_for(search, "tunnel", STREAM_FIND_ALL);
  const StreamResults *r = results_of(mac, search, "dew", STREAM_FIND_ALL, true);
  aza_sleep(NULL, 50);
  const StreamResults *now = stream_search(search);
  CHECK(now->asked == 2 && r == now);
  aza_snap_drop(now);
  aza_snap_drop(r);
  stream_search_close(search);
  device_free(mac);
}

#define SERVICES_TESTS                                                                                                                                   \
  TEST(search_shows_each_song_once_as_its_best_copy), TEST(a_release_spotifys_search_left_out_shows_as_spotifys),                                        \
      TEST(an_artists_name_finds_the_artist_then_their_songs), TEST(search_puts_what_you_typed_first_whichever_service_has_it),                          \
      TEST(accounts_that_only_share_a_songs_name_come_after_the_song), TEST(soundcloud_finds_its_client_id_again_when_it_changes),                       \
      TEST(a_soundcloud_song_plays_without_an_account), TEST(an_encrypted_soundcloud_song_plays_from_your_files),                                        \
      TEST(signed_in_to_soundcloud_its_playlists_come), TEST(the_next_song_from_a_service_is_fetched_ahead),                                             \
      TEST(a_sign_in_that_spotify_revoked_is_dropped_and_said), TEST(what_is_called_off_never_answers)
