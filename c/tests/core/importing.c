// What the Stream before this one left on a device and in the account, invented in its shape.
#include "device.h"

#include <sqlite3.h>

// The database of before, but for its comments.
static const char OLD[] =
    "PRAGMA journal_mode = WAL;\n"
    "CREATE TABLE tracks (id TEXT PRIMARY KEY, source INTEGER NOT NULL, path TEXT UNIQUE, rel_path TEXT, title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT,\n"
    "    album TEXT NOT NULL, album_id TEXT, track_no INTEGER NOT NULL DEFAULT 0, disc_no INTEGER NOT NULL DEFAULT 0, year INTEGER, duration_ms INTEGER NOT NULL DEFAULT 0,\n"
    "    quality TEXT NOT NULL DEFAULT '', rg_gain REAL, rg_peak REAL, art TEXT, mtime INTEGER, size INTEGER, added_at INTEGER NOT NULL, downloaded INTEGER NOT NULL DEFAULT 0,\n"
    "    artists TEXT, hash TEXT, remote INTEGER NOT NULL DEFAULT 0, uploaded INTEGER NOT NULL DEFAULT 0, isrc TEXT);\n"
    "CREATE TABLE albums (id TEXT PRIMARY KEY, source INTEGER NOT NULL, title TEXT NOT NULL, artist TEXT NOT NULL, artist_id TEXT, year INTEGER, art TEXT,\n"
    "    added_at INTEGER NOT NULL, saved INTEGER NOT NULL DEFAULT 0);\n"
    "CREATE TABLE artists (id TEXT PRIMARY KEY, source INTEGER NOT NULL, name TEXT NOT NULL, art TEXT, saved INTEGER NOT NULL DEFAULT 0);\n"
    "CREATE TABLE playlists (id TEXT PRIMARY KEY, name TEXT NOT NULL, owner TEXT NOT NULL DEFAULT '', art TEXT, description TEXT, track_count INTEGER NOT NULL DEFAULT 0,\n"
    "    snapshot TEXT, tracks_snapshot TEXT, made_for_you INTEGER NOT NULL DEFAULT 0, position INTEGER NOT NULL DEFAULT 0, downloaded INTEGER NOT NULL DEFAULT 0);\n"
    "CREATE TABLE playlist_tracks (playlist_id TEXT NOT NULL REFERENCES playlists(id) ON DELETE CASCADE, position INTEGER NOT NULL, track_id TEXT NOT NULL, PRIMARY KEY (playlist_id, position));\n"
    "CREATE TABLE shows (id TEXT PRIMARY KEY, title TEXT NOT NULL, publisher TEXT NOT NULL DEFAULT '', art TEXT, description TEXT, saved INTEGER NOT NULL DEFAULT 0, position INTEGER NOT NULL DEFAULT 0);\n"
    "CREATE TABLE pins (id TEXT PRIMARY KEY, item TEXT NOT NULL, position INTEGER NOT NULL);\n"
    "CREATE TABLE recents (id TEXT PRIMARY KEY, item TEXT NOT NULL, played_at INTEGER NOT NULL);\n"
    "CREATE TABLE searched (id TEXT PRIMARY KEY, item TEXT NOT NULL, at INTEGER NOT NULL);\n"
    "CREATE TABLE scrobbles (id INTEGER PRIMARY KEY, artist TEXT NOT NULL, track TEXT NOT NULL, album TEXT NOT NULL, timestamp INTEGER NOT NULL, duration INTEGER NOT NULL);\n"
    "CREATE TABLE own_playlists (id TEXT PRIMARY KEY, doc TEXT NOT NULL, position INTEGER NOT NULL DEFAULT 0);\n"
    "CREATE TABLE kv (key TEXT PRIMARY KEY, value TEXT NOT NULL);\n"
    "CREATE VIRTUAL TABLE search USING fts5(id UNINDEXED, kind UNINDEXED, title, subtitle, tokenize = 'unicode61 remove_diacritics 2', prefix = '1 2 3');\n"
    "CREATE TABLE sync_items (name TEXT PRIMARY KEY, version INTEGER NOT NULL, mine INTEGER NOT NULL DEFAULT 0, data BLOB);\n"
    "CREATE TABLE plays (device TEXT NOT NULL, device_name TEXT NOT NULL, at INTEGER NOT NULL, track TEXT NOT NULL, hash TEXT, PRIMARY KEY (device, at));\n";

#define TUNNEL "Neon Coast - Night Drive/02 Tunnel.flac"
#define LIGHTS "Neon Coast - Night Drive/01 Neon Lights.flac"

static void put_file(Device *d, const char *from, const char *to) {
  AzaBuf target = {0};
  aza_add_format(&target, "%s/%s", d->dir, to);
  AzaStr folder = aza_upto(aza_all(&target), (size_t)(strrchr(target.at, '/') - target.at));
  CHECK(aza_make_folders(keep_text(aza_text(folder)), NULL));
  CHECK_INT(copyfile(from, target.at, NULL, COPYFILE_DATA), 0);
  aza_free(&target);
}

static void old_sql(sqlite3 *db, const char *format, ...) {
  va_list args;
  va_start(args, format);
  char *sql = sqlite3_vmprintf(format, args);
  va_end(args);
  char *error = NULL;
  if (sqlite3_exec(db, sql, NULL, NULL, &error) != SQLITE_OK) {
    fprintf(stderr, "%s: %s\n", error, sql);
    aza_failures++;
  }
  sqlite3_free(error);
  sqlite3_free(sql);
}

static const char *old_track(const char *id, const char *source, const char *title) {
  AzaBuf json = {0};
  aza_add_format(&json,
                 "{\"id\":\"%s\",\"source\":\"%s\",\"title\":\"%s\",\"artist\":\"Neon Coast\",\"artist_id\":null,\"artists\":[],\"album\":\"Night Drive\",\"album_id\":null,\"art\":null,"
                 "\"duration_ms\":6000,\"track_number\":1,\"disc_number\":0,\"downloaded\":false,\"quality\":\"FLAC 16/44.1\",\"remote\":false}",
                 id, source, title);
  const char *text = keep_text(json.at);
  aza_free(&json);
  return text;
}

static sqlite3 *old_database(Device *d) {
  sqlite3 *db;
  aza_make_folders(in_dir(d, "data"), NULL);
  if (sqlite3_open(in_dir(d, "data/library.sqlite"), &db) != SQLITE_OK) abort();
  old_sql(db, "%s", OLD);
  return db;
}

#define COVER "0123456789abcdef0123"

static void old_file_song(sqlite3 *db, const char *file, const char *title, const char *hash, int n) {
  AzaBuf path = {0};
  aza_add_format(&path, MUSIC "/%s", file);
  long long size = aza_file_size(path.at);
  aza_free(&path);
  old_sql(db,
          "INSERT INTO tracks (id, source, rel_path, title, artist, artist_id, album, album_id, track_no, duration_ms, quality, art, size, added_at, downloaded, hash, remote)"
          " VALUES ('local:track:%.16s', 0, %Q, %Q, 'Neon Coast', 'local:artist:x', 'Night Drive', 'local:album:x', %d, 6000, 'FLAC 16/44.1', '" COVER "', %lld, %d, %d, %Q, 1)",
          hash, file, title, n + 1, size, 1700000000 + n, n, hash);
  old_sql(db,
          "INSERT INTO sync_items VALUES ('songs/%s', 3, 0, CAST('{\"path\":\"%s\",\"size\":%lld,\"title\":\"%s\",\"artist\":\"Neon Coast\",\"album\":\"Night Drive\",\"track\":%d,"
          "\"disc\":0,\"durationMs\":6000,\"quality\":\"FLAC 16/44.1\"}' AS BLOB))",
          hash, file, size, title, n + 1);
}

// An iPhone as the old app left it: Tunnel downloaded, Neon Lights streamed before and waiting on the node, a Spotify
// song downloaded as a file and one only in Spotify's cache.
static void old_phone(Device *d) {
  char tunnel[65];
  char lights[65];
  char streamed[128];
  char tunnel_id[32];
  char lights_id[32];
  CHECK(stream_hash_file(MUSIC "/" TUNNEL, tunnel) && stream_hash_file(MUSIC "/" LIGHTS, lights));
  snprintf(streamed, sizeof streamed, "cache/stream/%s.flac", lights);
  snprintf(tunnel_id, sizeof tunnel_id, "local:track:%.16s", tunnel);
  snprintf(lights_id, sizeof lights_id, "local:track:%.16s", lights);
  put_file(d, MUSIC "/" TUNNEL, "data/Downloads/" TUNNEL);
  put_file(d, LINE_SOUND, "data/Downloads/Spotify/Neon Coast - Kept [kept].ogg");
  put_file(d, MUSIC "/" LIGHTS, streamed);
  put_file(d, MUSIC "/Neon Coast - Night Drive/cover.jpg", "cache/art/" COVER ".jpg");
  set_secret(d, "lastfm.session", "{\"key\":\"sk\",\"name\":\"ada\"}");
  set_secret(d, "lastfm.api", "{\"key\":\"k\",\"secret\":\"s\"}");
  sqlite3 *db = old_database(d);
  old_file_song(db, LIGHTS, "Neon Lights", lights, 0);
  old_file_song(db, TUNNEL, "Tunnel", tunnel, 1);
  old_sql(db, "INSERT INTO tracks (id, source, title, artist, album, duration_ms, quality, added_at, downloaded) VALUES"
              " ('spotify:track:kept', 1, 'Kept', 'Neon Coast', '', 726, 'OGG 320', 1700000000, 1), ('spotify:track:cached', 1, 'Cached', 'Neon Coast', '', 726, 'OGG 320', 1700000000, 1)");
  old_sql(db,
          "INSERT INTO albums VALUES ('spotify:album:dusk', 1, 'Dusk', 'Lumen', 'spotify:artist:lumen', 2019, 'https://x/dusk', 1700000000, 1);"
          "INSERT INTO artists VALUES ('spotify:artist:lumen', 1, 'Lumen', NULL, 1);"
          "INSERT INTO playlists VALUES ('spotify:playlist:theirs', 'Theirs', 'someone', NULL, 'Good', 1, 's1', 's1', 0, 0, 0);"
          "INSERT INTO playlist_tracks VALUES ('spotify:playlist:theirs', 0, 'spotify:track:kept');"
          "INSERT INTO scrobbles (artist, track, album, timestamp, duration) VALUES ('A', 'B', 'C', 1700000000, 200)");
  old_sql(db, "INSERT INTO kv VALUES ('download:%s', %Q), ('download:spotify:track:kept', 'Spotify/Neon Coast - Kept [kept].ogg'), ('device.id', '00000000000000aa')", tunnel, TUNNEL);
  old_sql(db, "INSERT INTO kv VALUES ('settings', '{\"normalization\":false,\"autoplay\":false,\"autoplay_similar\":true,\"scrobbling\":true,\"servicesOff\":[]}')");
  old_sql(db, "INSERT INTO kv VALUES ('app.prefs', '{\"visualizer\":false}'), ('spotify_client_id', 'client'), ('resume:spotify:episode:e1', '61000'), ('resume:spotify:episode:e2', 'done')");
  old_sql(db,
          "INSERT INTO kv VALUES ('queue', '{\"entries\":[[%s,false,0],[%s,true,18446744073709551615],[%s,false,1]],\"current\":0,\"shuffle\":false,\"repeat\":\"One\","
          "\"context_title\":\"Night Drive\",\"context_id\":\"local:album:x\",\"autoplay\":[]}'), ('queue.position', '2500')",
          old_track(lights_id, "Local", "Neon Lights"), old_track("spotify:track:kept", "Spotify", "Kept"), old_track(tunnel_id, "Local", "Tunnel"));
  old_sql(db,
          "INSERT INTO pins VALUES (%Q, '{\"id\":\"%s\",\"kind\":\"Track\",\"source\":\"Local\",\"title\":\"Tunnel\",\"subtitle\":\"Neon Coast\",\"art\":null,\"downloaded\":true}', 0)",
          tunnel_id, tunnel_id);
  old_sql(db, "INSERT INTO plays VALUES ('00000000000000aa', 'iPhone', 1700000100, %Q, %Q)", old_track(tunnel_id, "Local", "Tunnel"), tunnel);
  // Never synced: two playlists, the newest first.
  for (int n = 0; n < 2; n++) {
    old_sql(db,
            "INSERT INTO own_playlists VALUES ('p%d', '{\"name\":\"%s\",\"songs\":[{\"key\":\"k1\",\"title\":\"Tunnel\",\"artist\":\"Neon Coast\",\"duration_ms\":6000,\"hash\":\"%s\"},"
            "{\"key\":\"k2\",\"title\":\"Kept\",\"artist\":\"Neon Coast\",\"duration_ms\":726,\"spotify\":\"spotify:track:kept\"}]}', %d)",
            n, n ? "Older" : "Newer", tunnel, n);
  }
  sqlite3_close(db);
}

static Device *moved(void) {
  return device_new((Setup){.phone = true, .before = old_phone});
}

static void check_whole(Device *d) {
  SONGS(d, UPLOADS, "Neon Lights|Tunnel");
  SHELF(d, STREAM_PLAYLISTS, "Newer|Older|Theirs");
  SONGS(d, stream_songs_of(item_named(d, STREAM_PLAYLISTS, "Newer").id), "Tunnel|Kept");
  SHELF(d, STREAM_ALBUMS, "Dusk");
  SHELF(d, STREAM_ARTISTS, "Lumen");
  PINS(d, "Tunnel");
  PLAYS(d, "Tunnel");
  const StreamPreferences *p = stream_preferences(d->core);
  CHECK(!p->normalization && p->autoplay && p->app_count == 1 && strcmp(p->app[0].key, "visualizer") == 0 && strcmp(p->app[0].json, "false") == 0);
  aza_snap_drop(p);
  const StreamAccount *a = stream_account(d->core);
  CHECK_STR(aza_str(a->lastfm_user), "ada");
  CHECK_STR(aza_str(a->spotify_client_id), "client");
  aza_snap_drop(a);
}

static bool waits_for_spotify(Device *d, void *context) {
  (void)context;
  const StreamDownloads *downloads = stream_downloads(d->core);
  bool waits = downloads->current == stream_id("spotify:track:cached");
  aza_snap_drop(downloads);
  return waits;
}

static void everything_is_there_and_nothing_downloaded_is_fetched_again(void) {
  Device *d = moved();
  check_whole(d);
  // Downloads are where they were, and count as downloads.
  SORTED(d, DOWNLOADED, ((StreamOrder){.sort = STREAM_BY_TITLE}), "Kept|Tunnel");
  Got path = GOT(d, stream_file_path(d->core, song_named(d, "Tunnel").id, got_it, &got));
  CHECK_STR(aza_str(path.text), in_dir(d, "data/Downloads/" TUNNEL));
  // One in Spotify's cache only waits for Spotify to be made a file.
  until(d, 4, "it to wait", waits_for_spotify, NULL);
  // A song streamed before plays from the cache: there's no account to get it from.
  Ear ear = ear_on(d, 44100);
  play(d, these(d, "Neon Lights"), 0);
  stream_set_repeat(d->core, false);
  ear_hear_out(&ear);
  CHECK_STR(aza_str(said(d, 0)), "");
  CHECK_INT(ear.count, 6 * 44100);
  // The cover it had is a file by its hash now.
  const StreamFolders *folders = stream_folders(d->core);
  AzaBuf cover = {0};
  aza_add_format(&cover, "%s/%s", folders->covers, song_named(d, "Tunnel").art);
  CHECK(aza_exists(cover.at));
  aza_free(&cover);
  aza_snap_drop(folders);
  ear_free(&ear);
  device_free(d);
}

static void it_opens_on_the_song_the_old_app_closed_on(void) {
  Device *d = moved();
  const StreamPlayer *player = stream_player(d->core);
  CHECK(player->track && strcmp(player->track->title, "Neon Lights") == 0);
  CHECK(player->position_ms == 2500 && player->repeat && player->status == STREAM_PAUSED);
  aza_snap_drop(player);
  char queue[256];
  queue_titles(d, 'u', queue, sizeof queue);
  CHECK_STR(aza_str(queue), "Kept");
  queue_titles(d, 'c', queue, sizeof queue);
  CHECK_STR(aza_str(queue), "Tunnel");
  device_free(d);
}

static void brought_in_once_whatever_happens_and_the_old_file_stays(void) {
  Device *d = moved();
  check_whole(d);
  stream_delete_playlist(d->core, item_named(d, STREAM_PLAYLISTS, "Newer").id);
  SHELF(d, STREAM_PLAYLISTS, "Older|Theirs");
  device_again(d);
  SHELF(d, STREAM_PLAYLISTS, "Older|Theirs");  // not brought back
  sqlite3 *db;
  sqlite3_stmt *count;
  sqlite3_open(in_dir(d, "data/library.sqlite"), &db);
  sqlite3_prepare_v2(db, "SELECT count(*) FROM tracks", -1, &count, NULL);
  CHECK_INT(sqlite3_step(count), SQLITE_ROW);
  CHECK_INT(sqlite3_column_int(count, 0), 4);
  sqlite3_finalize(count);
  sqlite3_close(db);
  device_free(d);
}

static void old_phone_damaged(Device *d) {
  char bytes[9000];
  old_phone(d);
  rename(in_dir(d, "data/library.sqlite"), in_dir(d, "data/good"));
  memset(bytes, 7, sizeof bytes);
  CHECK(aza_write_file(in_dir(d, "data/library.sqlite"), aza_bytes(bytes, sizeof bytes), NULL));
}

static void a_damaged_library_is_said_and_tried_again(void) {
  Device *d = device_new((Setup){.phone = true, .before = old_phone_damaged});
  CHECK(strstr(said(d, 0), "couldn’t be read"));
  SONGS(d, UPLOADS, "");
  rename(in_dir(d, "data/good"), in_dir(d, "data/library.sqlite"));
  device_again(d);
  check_whole(d);
  device_free(d);
}

static bool is_not_scrobbling(Device *d, void *context) {
  (void)context;
  const StreamPreferences *p = stream_preferences(d->core);
  bool so = !p->scrobbling;
  aza_snap_drop(p);
  return so;
}

static void two_devices_and_what_the_account_has_become_one(void) {
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  // Synced by the old app: another playlist, a pin, a play, a setting.
  fake_item(node, "playlists/far", AZA_STR("{\"name\":\"Far\",\"songs\":[{\"key\":\"f\",\"title\":\"Kept\",\"artist\":\"Neon Coast\",\"spotify\":\"spotify:track:kept\"}]}"));
  fake_item(node, "settings", AZA_STR("{\"scrobbling\":false}"));
  AzaBuf quoted = {0};
  AzaBuf plays = {0};
  aza_json_put_text(&(AzaJsonOut){.buf = &quoted}, old_track("spotify:track:kept", "Spotify", "Kept"));
  aza_add_format(&plays, "{\"device\":\"Mac\",\"plays\":[{\"at\":1700000200,\"track\":%s}]}", quoted.at);
  fake_item(node, "history/00000000000000bb/19675", aza_all(&plays));
  Device *both[] = {moved(), moved()};
  device_join(both[0], node, 1);
  device_join(both[1], node, 2);
  for (int i = 0; i < 2; i++) {
    Device *d = both[i];
    PLAYS(d, "Kept|Tunnel");
    until(d, 16, "its setting", is_not_scrobbling, NULL);
    // Each once: the two with dates first, and the account's, made before there were any.
    SHELF(d, STREAM_PLAYLISTS, "Newer|Older|Far|Theirs");
    PINS(d, "Tunnel");
  }
  aza_free(&quoted);
  aza_free(&plays);
  device_free(both[0]);
  device_free(both[1]);
  fake_node_free(node);
}

static void old_phone_of_the_first_days(Device *d) {
  old_phone(d);
  put_file(d, MUSIC "/" LIGHTS, "Documents/Music/" LIGHTS);
}

static void files_from_the_first_days_become_downloads(void) {
  Device *d = device_new((Setup){.phone = true, .before = old_phone_of_the_first_days});
  SORTED(d, DOWNLOADED, ((StreamOrder){.sort = STREAM_BY_TITLE}), "Kept|Neon Lights|Tunnel");
  device_free(d);
}

// 8,000 songs, a play for every quarter of an hour awake for five years, and a playlist of 2,000.
static void five_years(Device *d) {
  sqlite3 *db = old_database(d);
  old_sql(db, "BEGIN");
  for (int n = 0; n < 8000; n++) {
    old_sql(db,
            "INSERT INTO tracks (id, source, rel_path, title, artist, artist_id, album, album_id, duration_ms, size, added_at, hash, remote) VALUES"
            " ('%s%d', %d, '%d.flac', 'Song %d', 'Lumen', 'spotify:artist:lumen', 'Dusk', 'spotify:album:dusk', 6000, 9, %d, nullif('%0*d', '0'), %d)",
            n % 2 ? "local:track:" : "spotify:track:t", n, 1 - n % 2, n, n, n, n % 2 ? 64 : 1, n % 2 ? n : 0, n % 2);
  }
  for (int n = 0; n < 73000; n++) {
    int song = n * 7 % 8000;
    old_sql(db,
            "INSERT INTO plays VALUES ('00000000000000aa', 'iPhone', %d, '{\"id\":\"%s%d\",\"source\":\"%s\",\"title\":\"Song %d\",\"artist\":\"Neon Coast\",\"artist_id\":null,\"album_id\":null,"
            "\"art\":null,\"duration_ms\":6000}', nullif('%0*d', '0'))",
            1600000000 + n * 900, song % 2 ? "local:track:" : "spotify:track:t", song, song % 2 ? "Local" : "Spotify", song, song % 2 ? 64 : 1, song % 2 ? song : 0);
  }
  AzaBuf songs = {0};
  for (int n = 0; n < 2000; n++) {
    aza_add_format(&songs, "%s{\"key\":\"k%05d\",\"title\":\"Song %d\",\"artist\":\"Lumen\",\"duration_ms\":6000,", n ? "," : "", n, n);
    if (n % 2) aza_add_format(&songs, "\"hash\":\"%064d\"}", n);
    else aza_add_format(&songs, "\"spotify\":\"spotify:track:t%d\"}", n);
  }
  old_sql(db, "INSERT INTO own_playlists VALUES ('long', '{\"name\":\"Long\",\"songs\":[%s]}', 0)", songs.at);
  old_sql(db, "INSERT INTO kv VALUES ('device.id', '00000000000000aa')");
  old_sql(db, "COMMIT");
  sqlite3_close(db);
  aza_free(&songs);
}

static double ms_since(uint64_t since) {
  return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - since) / 1e6;
}

static uint64_t tick(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static void five_years_of_music_open_at_once(void) {
  Device *d = device_new((Setup){.phone = true, .before = five_years});
  // The whole of History, every row of it, off the main thread.
  uint64_t since = tick();
  StreamHistoryFeed *feed = stream_history_open(d->core);
  const StreamHistory *history;
  while (!(history = stream_history(feed))) aza_sleep(NULL, 1);
  printf("History, all of it: %.1f ms\n", ms_since(since));
  CHECK_INT(history->count, 73000);
  CHECK(history->day_count > 700);
  CHECK_STR(aza_str(history->plays[0].track->title), "Song 6993");
  CHECK_STR(aza_str(history->plays[72999].track->title), "Song 0");
  aza_snap_drop(history);
  stream_history_close(feed);
  // What Home and Library show is there in the same frame.
  aza_sleep(NULL, 1000);
  StreamId list = item_named(d, STREAM_PLAYLISTS, "Long").id;
  since = tick();
  StreamSongs *songs = stream_songs_open(d->core, UPLOADS, (StreamOrder){0});
  StreamSongs *longest = stream_songs_open(d->core, stream_songs_of(list), (StreamOrder){0});
  StreamPageFeed *page = stream_page_open(d->core, list);
  StreamShelf *shelf = stream_shelf_open(d->core, STREAM_PLAYLISTS, NULL);
  const StreamRows *rows = stream_songs(songs);
  const StreamRows *more = stream_songs(longest);
  const StreamPage *top = stream_page(page);
  const StreamItems *items = stream_shelf(shelf);
  const StreamHome *home = stream_home(d->core);
  printf("the songs, a playlist of 2,000, its page, a shelf and Home: %.3f ms\n", ms_since(since));
  CHECK(rows && rows->count == 4000);
  CHECK(more && more->count == 2000 && strcmp(more->rows[31].track->title, "Song 31") == 0);
  CHECK(top && top->songs == 2000);
  CHECK(items && items->count == 1);
  CHECK(home && home->songs.count == 12);
  aza_snap_drop(rows);
  aza_snap_drop(more);
  aza_snap_drop(top);
  aza_snap_drop(items);
  aza_snap_drop(home);
  stream_songs_close(songs);
  stream_songs_close(longest);
  stream_page_close(page);
  stream_shelf_close(shelf);
  device_free(d);
}

#define IMPORTING_TESTS                                                                                                                                   \
  TEST(five_years_of_music_open_at_once), TEST(everything_is_there_and_nothing_downloaded_is_fetched_again), TEST(it_opens_on_the_song_the_old_app_closed_on), \
      TEST(brought_in_once_whatever_happens_and_the_old_file_stays), TEST(a_damaged_library_is_said_and_tried_again),                                     \
      TEST(two_devices_and_what_the_account_has_become_one), TEST(files_from_the_first_days_become_downloads)
