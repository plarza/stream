// Devices of one person, on one account; and songs kept on a device.
#include <copyfile.h>
#include "device.h"

typedef struct {
  Device *mac;
  Device *phone;
  FakeNode *node;
} Pair;

static bool all_sent(Device *d, void *context) {
  (void)context;
  return is_sent(d);
}

// What the node itself holds: that nothing waits is also so before the files were counted.
static bool holds_eight(Device *d, void *node) {
  return fake_files(node) >= 8 && is_sent(d);
}

static const char ALL_EIGHT[] = "Dew|Kettle|Last Exit|Loose Song|Neon Lights|Overpass|Sunrise|Tunnel";

// A Mac whose files are in its account, and an iPhone on the same one.
static Pair mac_and_phone(void) {
  Pair p = {.node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23), .mac = device_mac()};
  device_join(p.mac, p.node, 1);
  until(p.mac, 16, "the Mac's files to be in the account", holds_eight, p.node);
  p.phone = device_phone();
  device_join(p.phone, p.node, 2);
  SONGS(p.phone, UPLOADS, ALL_EIGHT);
  // Word that a song is there may come after the song itself.
  until(p.phone, 16, "word that the files are there", all_sent, NULL);
  return p;
}

static Pair two_macs(void) {
  Pair p = {.node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23), .mac = device_mac(), .phone = device_mac()};
  device_join(p.mac, p.node, 1);
  device_join(p.phone, p.node, 2);
  return p;
}

static void free_pair(Pair *p) {
  device_free(p->mac);
  device_free(p->phone);
  fake_node_free(p->node);
}

static void pins_follow_you_whichever_device_made_them(void) {
  Pair p = two_macs();
  StreamItem album = item_named(p.mac, STREAM_UPLOADED_ALBUMS, "Night Drive");
  stream_set_pinned(p.mac->core, &album, true);
  PINS(p.phone, "Night Drive");
  StreamTrack tunnel = song_named(p.phone, "Tunnel");
  StreamItem song = stream_item_of(&tunnel);
  stream_set_pinned(p.phone->core, &song, true);
  PINS(p.mac, "Night Drive|Tunnel");
  // It's this device's own file, and goes from either.
  const StreamHome *home = stream_home(p.mac->core);
  CHECK_INT(home->pins.items[1].id, song_named(p.mac, "Tunnel").id);
  stream_set_pinned(p.mac->core, &home->pins.items[1], false);
  aza_snap_drop(home);
  PINS(p.phone, "Night Drive");
  free_pair(&p);
}

static bool has_settings(Device *d, void *context) {
  (void)context;
  const StreamPreferences *p = stream_preferences(d->core);
  const StreamAccount *a = stream_account(d->core);
  bool has = p->app_count == 1 && strcmp(p->app[0].key, "appearance") == 0 && strcmp(p->app[0].json, "\"dark\"") == 0 && !p->autoplay && a && a->lastfm_key;
  aza_snap_drop(p);
  aza_snap_drop(a);
  return has;
}

static bool has_defaults(Device *d, void *context) {
  (void)context;
  const StreamPreferences *p = stream_preferences(d->core);
  bool has = p->autoplay && !p->app_count;
  aza_snap_drop(p);
  return has;
}

static void settings_and_sign_ins_follow_you_and_defaults_dont(void) {
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  Device *a = device_mac();
  device_join(a, node, 1);
  stream_set_spotify_client(a->core, " 0123456789abcdef ");
  stream_set_lastfm_key(a->core, "key", "secret");
  StreamPreferences p = {.normalization = true, .scrobbling = true, .services_off = 1 << STREAM_SOUNDCLOUD};
  stream_set_preferences(a->core, &p);
  stream_set_app_preference(a->core, "appearance", "\"dark\"");
  // A new device takes them over its own defaults.
  Device *b = device_mac();
  device_join(b, node, 2);
  until(b, 16, "the settings", has_settings, NULL);
  const StreamAccount *account = stream_account(b->core);
  CHECK_STR(aza_str(account->spotify_client_id), "0123456789abcdef");
  aza_snap_drop(account);
  const StreamPreferences *shown = stream_preferences(b->core);
  CHECK_INT(shown->services_off, 1 << STREAM_SOUNDCLOUD);
  aza_snap_drop(shown);
  // Back to its default there is back to it here.
  p.autoplay = true;
  stream_set_preferences(b->core, &p);
  stream_set_app_preference(b->core, "appearance", NULL);
  until(a, 16, "the defaults", has_defaults, NULL);
  shown = stream_preferences(a->core);
  CHECK_INT(shown->services_off, 1 << STREAM_SOUNDCLOUD);
  aza_snap_drop(shown);
  device_free(a);
  device_free(b);
  fake_node_free(node);
}

static bool is_where_the_mac_is(Device *phone, void *mac) {
  return strcmp(playing(phone), "Tunnel") == 0 && apart(stream_position_ms(phone->core), stream_position_ms(((Device *)mac)->core)) < 50;
}

static void plays_and_whats_playing_follow_you(void) {
  Pair p = mac_and_phone();
  Ear ear = ear_on(p.mac, 44100);
  play(p.mac, these(p.mac, "Tunnel|Dew"), 0);
  ear_hear(&ear, 44100 * 4);
  PLAYS(p.phone, "Tunnel");
  stream_pause(p.mac->core);
  // The iPhone puts it up, paused where the Mac is.
  until(p.phone, 16, "the song on the iPhone", is_where_the_mac_is, p.mac);
  CHECK_INT(status(p.phone), STREAM_PAUSED);
  Ear there = ear_on(p.phone, 44100);
  stream_resume(p.phone->core);
  ear_hear(&there, 4096);
  // It plays there now: what the Mac does next doesn't stop it.
  stream_next(p.mac->core);
  PLAYING(p.mac, "Dew");
  aza_sleep(NULL, 700);
  PLAYING(p.phone, "Tunnel");
  ear_free(&ear);
  ear_free(&there);
  free_pair(&p);
}

static void a_file_that_goes_here_goes_there_unless_another_device_has_it(void) {
  Pair p = mac_and_phone();
  stream_set_music_folders(p.mac->core, NULL, 0);
  SONGS(p.phone, UPLOADS, "");
  SHELF(p.phone, STREAM_UPLOADED_ALBUMS, "");
  SHELF(p.phone, STREAM_UPLOADED_ARTISTS, "");
  free_pair(&p);
}

static void a_new_device_has_the_whole_library_in_a_few_requests(void) {
  Pair p = mac_and_phone();
  Device *new = device_phone();
  device_join(new, p.node, 3);
  SONGS(new, UPLOADS, ALL_EIGHT);
  CHECK(fake_traffic(new->client).requests < 32);  // covers and all
  device_free(new);
  free_pair(&p);
}

static bool says_another_account(Device *d, void *context) {
  (void)context;
  const StreamFiles *files = stream_files(d->core);
  bool says = files && files->problem && strstr(files->problem, "another account");
  aza_snap_drop(files);
  return says;
}

static bool join_another(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_follow(ask->core, "somebody else", STREAM_WITH(Joining, ask)->log);
  return true;
}

static void another_account_isnt_mixed_into_this_one(void) {
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  Device *a = device_mac();
  device_join(a, node, 1);
  until(a, 16, "the files to go", holds_eight, node);
  FakeClient *other = fake_client_new(node, 2);
  Got got = {0};
  StreamAsk *ask = stream_ask_new(a->core, got_it, &got, sizeof(Joining));
  STREAM_WITH(Joining, ask)->log = fake_log(other);
  stream_ask_in(STREAM_ACCOUNTS, ask, join_another);
  wait_for(a, &got, "joining");
  until(a, 8, "it to be refused", says_another_account, NULL);
  device_free(a);
  free(other);
  fake_node_free(node);
}

static bool is_for(Device *d, const char *identity) {
  bool its = false;
  CHECK(stream_is_for(d->core, identity, &its, NULL));
  return its;
}

static void signed_out_the_accounts_songs_go_and_another_account_starts_afresh(void) {
  Pair p = mac_and_phone();
  CHECK(is_for(p.phone, "ada") && is_for(p.mac, "ada"));
  StreamItem album = item_named(p.phone, STREAM_UPLOADED_ALBUMS, "Night Drive");
  stream_set_pinned(p.phone->core, &album, true);
  PINS(p.mac, "Night Drive");
  stream_disconnect(p.phone->core);
  SONGS(p.phone, UPLOADS, "");
  SHELF(p.phone, STREAM_UPLOADED_ALBUMS, "");
  stream_disconnect(p.mac->core);
  aza_sleep(NULL, 100);
  SONGS(p.mac, UPLOADS, ALL_EIGHT);  // a device keeps its own files
  // Somebody else on the same Mac: the folders are the Mac's, the rest is theirs.
  CHECK(!is_for(p.mac, "bo"));
  device_again(p.mac);
  SONGS(p.mac, UPLOADS, ALL_EIGHT);
  PINS(p.mac, "");
  PLAYS(p.mac, "");
  CHECK(is_for(p.mac, "bo"));
  // And back.
  CHECK(!is_for(p.mac, "ada"));
  device_again(p.mac);
  CHECK(is_for(p.mac, "ada"));
  PINS(p.mac, "Night Drive");
  free_pair(&p);
}

// ---- downloads ------------------------------------------------------------------------------------

static bool is_whole_album(const StreamPage *page) {
  return page->can_download == 4 && page->downloaded == 4 && page->item.downloaded;
}

static bool is_queue_empty(Device *d, void *context) {
  (void)context;
  const StreamDownloads *downloads = stream_downloads(d->core);
  bool none = !downloads->current && !downloads->queued_count && !downloads->total && !downloads->done;
  aza_snap_drop(downloads);
  return none;
}

static const char *download_path(Device *d, const char *name) {
  const StreamFolders *folders = stream_folders(d->core);
  AzaBuf path = {0};
  aza_add_format(&path, "%s/%s", folders->downloads, name);
  const char *text = keep_text(path.at);
  aza_free(&path);
  aza_snap_drop(folders);
  return text;
}

static void a_song_from_another_device_shows_streams_and_downloads(void) {
  Pair p = mac_and_phone();
  StreamTrack song = song_named(p.phone, "Tunnel");
  CHECK(song.remote && !song.downloaded);
  device_ends(p.phone);
  device_ends(p.mac);
  Ear ear = ear_on(p.phone, 44100);
  play(p.phone, stream_these(&song.id, 1), 0);
  ear_hear_out(&ear);
  Ear there = ear_on(p.mac, 44100);
  play(p.mac, these(p.mac, "Tunnel"), 0);
  ear_hear_out(&there);
  CHECK(ear.count == there.count && ear.count && memcmp(ear.left, there.left, ear.count * sizeof(float)) == 0);  // to the bit
  Got path = GOT(p.phone, stream_file_path(p.phone->core, song.id, got_it, &got));
  CHECK_INT(path.error, STREAM_NOT_FOUND);  // only streamed

  StreamItem night = item_named(p.phone, STREAM_UPLOADED_ALBUMS, "Night Drive");
  FINE(p.phone, stream_download(p.phone->core, stream_songs_of(night.id), got_it, &got));
  CHECK(wait_page(p.phone, night.id, is_whole_album));
  until(p.phone, 4, "the queue to empty", is_queue_empty, NULL);
  CHECK(stream_download_of(p.phone->core, song.id) < 0);
  same_files(download_path(p.phone, "Neon Coast - Night Drive/01 Neon Lights.flac"), MUSIC "/Neon Coast - Night Drive/01 Neon Lights.flac");
  ear_free(&ear);
  ear_free(&there);
  free_pair(&p);
}

static bool is_in(Device *d, void *folder) {
  const StreamFolders *folders = stream_folders(d->core);
  bool in = strcmp(folders->downloads, folder) == 0;
  aza_snap_drop(folders);
  return in;
}

static void downloads_move_with_their_folder_and_leave_none_behind(void) {
  Pair p = mac_and_phone();
  StreamItem night = item_named(p.phone, STREAM_UPLOADED_ALBUMS, "Night Drive");
  FINE(p.phone, stream_download(p.phone->core, stream_songs_of(night.id), got_it, &got));
  CHECK(wait_page(p.phone, night.id, is_whole_album));
  const char *from = download_path(p.phone, "Neon Coast - Night Drive");
  const char *to = in_dir(p.phone, "elsewhere/Stream");
  // The app is gone as they are about to be moved.
  char *root = stream_downloads_folder(p.phone->core);
  stream_library_set(p.phone->core->lib, "downloads.leaving", root);
  stream_library_set(p.phone->core->lib, "downloads.folder", to);
  // First to where nothing can be put: they stay, and it isn't forgotten.
  CHECK(aza_make_folders(in_dir(p.phone, "elsewhere"), NULL) && chmod(in_dir(p.phone, "elsewhere"), 0500) == 0);
  device_again(p.phone);
  for (int i = 0; i < 16; i++) aza_sleep(NULL, 16);
  char *still = stream_library_get(p.phone->core->lib, "downloads.leaving");
  CHECK(aza_exists(from) && still && strcmp(still, root) == 0);
  free(still);
  chmod(in_dir(p.phone, "elsewhere"), 0700);
  // One had been copied and not yet removed: it isn't there twice after.
  char was[1024], copy[1024], twice[1024];
  snprintf(was, sizeof was, "%s/Neon Coast - Night Drive/01 Neon Lights.flac", root);
  snprintf(copy, sizeof copy, "%s/Neon Coast - Night Drive/01 Neon Lights.flac", to);
  snprintf(twice, sizeof twice, "%s/Neon Coast - Night Drive/01 Neon Lights 2.flac", to);
  char folder[1024];
  snprintf(folder, sizeof folder, "%s/Neon Coast - Night Drive", to);
  CHECK(aza_make_folders(folder, NULL) && copyfile(was, copy, NULL, COPYFILE_DATA) == 0);
  free(root);
  device_again(p.phone);
  for (int i = 0; i < 512 && aza_exists(from); i++) aza_sleep(NULL, 16);
  stream_set_downloads_folder(p.phone->core, to);
  until(p.phone, 8, "the downloads to move", is_in, (void *)to);
  StreamId song = song_named(p.phone, "Neon Lights").id;
  Got path = GOT(p.phone, stream_file_path(p.phone->core, song, got_it, &got));
  CHECK_STR(aza_str(path.text), download_path(p.phone, "Neon Coast - Night Drive/01 Neon Lights.flac"));
  CHECK(!aza_exists(twice));
  CHECK(!aza_exists(from));
  stream_stop_download(p.phone->core, stream_songs_of(night.id));   // nothing is to come: what is here stays
  aza_sleep(NULL, 50);
  CHECK(aza_exists(download_path(p.phone, "Neon Coast - Night Drive")) || aza_exists(in_dir(p.phone, "elsewhere/Stream/Neon Coast - Night Drive")));
  stream_remove_download(p.phone->core, stream_songs_of(night.id));
  SONGS(p.phone, DOWNLOADED, "");
  aza_sleep(NULL, 50);
  CHECK(!aza_exists(download_path(p.phone, "Neon Coast - Night Drive")));  // no empty folder stays
  free_pair(&p);
}

static bool is_trying(Device *d, void *context) {
  (void)context;
  const StreamDownloads *downloads = stream_downloads(d->core);
  bool on = downloads->current != 0;
  aza_snap_drop(downloads);
  return on;
}

static void a_download_waits_out_the_network_and_goes_on_after_a_restart(void) {
  static const char *const names[][2] = {{"a", "A"}, {"b", "B"}, {"c", "C"}};
  World *w = world_new();
  for (int i = 0; i < 3; i++) world_song(w, names[i][0], names[i][1], "Neon Coast", 726, names[i][0]);
  Device *d = device_online(w);
  aza_snap_drop(found(d, "a b c neon"));
  StreamId ids[] = {stream_id("spotify:track:a"), stream_id("spotify:track:b"), stream_id("spotify:track:c")};
  atomic_store(&d->line->shut, true);
  atomic_store(&d->line->live, false);
  FINE(d, stream_download(d->core, stream_these(ids, 3), got_it, &got));
  until(d, 4, "the first to be tried", is_trying, NULL);
  const StreamDownloads *s = stream_downloads(d->core);
  CHECK(s->current == ids[0] && s->queued_count == 2 && s->queued[0] == ids[1] && s->queued[1] == ids[2] && s->total == 3);
  aza_snap_drop(s);
  CHECK(stream_download_of(d->core, ids[2]) == 0 && stream_download_of(d->core, stream_id("spotify:track:z")) < 0);
  // One of them after all not.
  stream_stop_download(d->core, stream_these(&ids[1], 1));
  // The app is gone meanwhile.
  atomic_store(&d->line->shut, false);
  atomic_store(&d->line->refusals, 1);
  device_again(d);
  stream_wake(d->core);
  SORTED(d, DOWNLOADED, ((StreamOrder){.sort = STREAM_BY_TITLE}), "A|C");
  Got path = GOT(d, stream_file_path(d->core, ids[0], got_it, &got));
  CHECK(aza_ends(aza_str(path.text), AZA_STR("Spotify/Neon Coast - A [a].ogg")));
  CHECK_STR(aza_str(said(d, 0)), "");
  device_free(d);
}

static bool one_is_sent(Device *d, void *node) {
  const StreamFiles *files = stream_files(d->core);
  bool sent = files->to_send <= 1 && fake_files(node) > 0;
  aza_snap_drop(files);
  return sent;
}

static bool nothing_is_lost(Device *d, void *context) {
  (void)context;
  const StreamFiles *files = stream_files(d->core);
  bool none = !files->lost_count && !files->to_send;
  aza_snap_drop(files);
  return none && is_sent(d);
}

static void your_files_are_sent_from_where_they_are(void) {
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  Device *mac = device_new((Setup){0});
  aza_make_folders(in_dir(mac, "music"), NULL);
  copy_song(mac, "Music/Neon Coast - Night Drive/01 Neon Lights.flac", "music/01 Neon Lights.flac");
  copy_song(mac, "Music/Neon Coast - Night Drive/02 Tunnel.flac", "music/02 Tunnel.flac");
  stream_set_music_folders(mac->core, (const char *[]){in_dir(mac, "music")}, 1);
  SONGS(mac, UPLOADS, "Neon Lights|Tunnel");
  aza_sleep(NULL, 100);
  // Gone between the scan and the sending, as when a disk is pulled out.
  rename(in_dir(mac, "music/02 Tunnel.flac"), in_dir(mac, "music/away"));
  device_join(mac, node, 1);
  until(mac, 16, "the other to be sent", one_is_sent, node);
  CHECK(aza_exists(in_dir(mac, "music/01 Neon Lights.flac")));  // never moved
  rename(in_dir(mac, "music/away"), in_dir(mac, "music/02 Tunnel.flac"));
  stream_scan(mac->core);
  until(mac, 16, "it too, once it's back", nothing_is_lost, NULL);
  device_free(mac);
  fake_node_free(node);
}

static bool plays_again(Device *d, void *ear) {
  play(d, these(d, "Kettle"), 0);
  aza_sleep(NULL, 200);
  return ear_pull(ear, 512) > 0;
}

static void a_song_that_breaks_off_plays_on_once_the_account_answers_again(void) {
  Pair p = mac_and_phone();
  device_ends(p.phone);
  Ear ear = ear_on(p.phone, 44100);
  // The account lost the file, and nobody has it here: said, not waited for.
  fake_lose_files(p.node);
  play(p.phone, these(p.phone, "Kettle"), 0);
  ear_hear_out(&ear);
  CHECK(strstr(said(p.phone, 0), "hasn't sent it"));
  CHECK_INT(p.phone->message_count, 1);
  // The Mac hears it's missing and sends it again.
  until(p.phone, 16, "it to be sent again, and to play", plays_again, &ear);
  ear_free(&ear);
  free_pair(&p);
}

// ---- the Stream node of before --------------------------------------------------------------------

static bool prove_as_me(void *context, AzaStr challenge, AzaBuf *certificate, AzaBuf *proof, AzaCancel *cancel, AzaError *error) {
  (void)context;
  (void)cancel;
  (void)error;
  CHECK_STR(challenge, "challenge");
  aza_add_text(certificate, "me");
  aza_add_text(proof, "proof");
  return true;
}

static void put_on_old_node(World *w, const char *path) {
  FakeFile file = {0};
  CHECK(stream_hash_file(path, file.hash) && aza_read_file(&file.bytes, path, NULL));
  pthread_mutex_lock(&w->lock);
  AZA_PUSH(&w->node_files, file);
  pthread_mutex_unlock(&w->lock);
}

static void use_old_node(Device *d) {
  stream_set_old_node(d->core, stream_old_node_new(d->core->http, stream_instead(d->core, "old-node"), prove_as_me, NULL, NULL));
}

static void a_song_no_updated_device_has_sent_comes_from_the_node_of_before(void) {
  World *w = world_new();
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  Device *mac = device_new((Setup){.world = w});
  device_scan(mac);
  Device *phone = device_new((Setup){.world = w, .phone = true});
  // The Mac's records are there, and its files only on the old node.
  device_join(mac, node, 1);
  until(mac, 16, "the files", holds_eight, node);
  const StreamRows *rows = rows_now(mac, UPLOADS);
  for (uint32_t i = 0; i < rows->count; i++) {
    Got path = GOT(mac, stream_file_path(mac->core, rows->rows[i].track->id, got_it, &got));
    put_on_old_node(w, path.text);
  }
  aza_snap_drop(rows);
  device_leave_account(mac);
  fake_lose_files(node);
  device_join(phone, node, 2);
  SONGS(phone, UPLOADS, ALL_EIGHT);
  use_old_node(phone);
  device_ends(phone);
  Ear ear = ear_on(phone, 44100);
  play(phone, these(phone, "Dew"), 0);
  ear_hear_out(&ear);
  CHECK_STR(aza_str(said(phone, 0)), "");
  CHECK(ear.count > 5 * 44100);
  CHECK_INT(world_requests(w, "/node/v1/session"), 1);  // signed in once
  ear_free(&ear);
  device_free(mac);
  device_free(phone);
  fake_node_free(node);
}

static bool has_three_files(Device *d, void *node) {
  (void)d;
  return fake_files(node) >= 3;
}

static void songs_only_the_old_node_has_are_brought_into_the_account(void) {
  World *w = world_new();
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  static const char *const files[][2] = {{"01 Neon Lights.flac", "Neon Lights"}, {"02 Tunnel.flac", "Tunnel"}};
  char cover[65];
  put_on_old_node(w, MUSIC "/Neon Coast - Night Drive/cover.jpg");
  CHECK(stream_hash_file(MUSIC "/Neon Coast - Night Drive/cover.jpg", cover));
  // As the app of before left them: known to the account, their files on the old node only.
  for (int i = 0; i < 2; i++) {
    char path[256];
    char hash[65];
    char name[128];
    char item[1024];
    snprintf(path, sizeof path, MUSIC "/Neon Coast - Night Drive/%s", files[i][0]);
    put_on_old_node(w, path);
    CHECK(stream_hash_file(path, hash));
    snprintf(name, sizeof name, "songs/%s", hash);
    snprintf(item, sizeof item, "{\"path\":\"%s\",\"size\":%lld,\"title\":\"%s\",\"artist\":\"Neon Coast\",\"album\":\"Night Drive\",\"track\":%d,\"disc\":0,\"durationMs\":6000,\"quality\":\"FLAC 16/44.1\",\"art\":\"%s\"}",
             files[i][0], (long long)aza_file_size(path), files[i][1], i + 1, cover);
    fake_item(node, name, aza_str(item));
  }
  Device *mac = device_new((Setup){.world = w});
  use_old_node(mac);
  device_join(mac, node, 1);
  SONGS(mac, UPLOADS, "Neon Lights|Tunnel");
  until(mac, 16, "both songs and their cover to be in the account", has_three_files, node);
  until(mac, 16, "word of it", all_sent, NULL);
  device_free(mac);
  fake_node_free(node);
}

#define SHARING_TESTS                                                                                                                                      \
  TEST(pins_follow_you_whichever_device_made_them), TEST(settings_and_sign_ins_follow_you_and_defaults_dont), TEST(plays_and_whats_playing_follow_you),    \
      TEST(a_file_that_goes_here_goes_there_unless_another_device_has_it), TEST(a_new_device_has_the_whole_library_in_a_few_requests),                     \
      TEST(another_account_isnt_mixed_into_this_one), TEST(signed_out_the_accounts_songs_go_and_another_account_starts_afresh),                            \
      TEST(a_song_from_another_device_shows_streams_and_downloads), TEST(downloads_move_with_their_folder_and_leave_none_behind),                          \
      TEST(a_download_waits_out_the_network_and_goes_on_after_a_restart), TEST(your_files_are_sent_from_where_they_are),                                   \
      TEST(a_song_that_breaks_off_plays_on_once_the_account_answers_again), TEST(a_song_no_updated_device_has_sent_comes_from_the_node_of_before),         \
      TEST(songs_only_the_old_node_has_are_brought_into_the_account)
