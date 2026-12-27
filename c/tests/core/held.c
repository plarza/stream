// What's in your lists is found though it was never saved; and nobody is told off for not being signed in.
#include "device.h"

// Three songs of somebody's in a Spotify playlist, one that's in no list, and an album saved.
static void a_playlist_of_kanye(Device *d) {
  static const char *const songs[][3] = {{"t1", "Runaway", "Kanye West"}, {"t2", "Mercy", "Kanye West"}, {"t3", "Neon Rain", "Juno"}, {"t4", "Famous", "Kanye West"}};
  sqlite3 *db = old_database(d);
  for (int i = 0; i < 4; i++) {
    old_sql(db,
            "INSERT INTO tracks (id, source, title, artist, artist_id, album, album_id, duration_ms, quality, added_at) VALUES"
            " ('spotify:track:%s', 1, %Q, %Q, 'spotify:artist:%.4s', 'Fantasy %d', 'spotify:album:f%d', 2600000, 'OGG 320', 1700000000)",
            songs[i][0], songs[i][1], songs[i][2], songs[i][2], i, i);
  }
  old_sql(db,
          "INSERT INTO playlists VALUES ('spotify:playlist:mine', 'Mine', 'me', NULL, NULL, 3, 's1', 's1', 0, 0, 0);"
          "INSERT INTO playlist_tracks VALUES ('spotify:playlist:mine', 0, 'spotify:track:t1'), ('spotify:playlist:mine', 1, 'spotify:track:t2'), ('spotify:playlist:mine', 2, 'spotify:track:t3');"
          "INSERT INTO albums VALUES ('spotify:album:nights', 1, 'Nights of Kanye', 'Lumen', NULL, 2019, NULL, 1700000000, 1)");
  sqlite3_close(db);
}

static bool finds(Device *d, void *want) {
  StreamSearch *search = stream_search_open(d->core);
  const StreamResults *r = results_of(d, search, "kanye", STREAM_FIND_ALL, true);
  AzaBuf titles = {0};
  for (uint32_t i = 0; i < r->items.count; i++) add_title(&titles, r->items.items[i].title);
  bool same = aza_same(aza_all(&titles), aza_str(want));
  static uint64_t shown;
  if (!same && aza_ticks_ms() - shown > 2000) printf("found \"%s\"\n", titles.at ? titles.at : ""), shown = aza_ticks_ms();
  aza_free(&titles);
  aza_snap_drop(r);
  stream_search_close(search);
  return same;
}

static void search_finds_whats_in_your_lists(void) {
  Device *d = device_new((Setup){.before = a_playlist_of_kanye});
  // What was saved first, then who it is, what their albums are, and the songs.
  static const char before[] = "Nights of Kanye|Kanye West|Fantasy 0|Fantasy 1|Runaway|Mercy";
  CHECK(until(d, 4, before, finds, (void *)before));
  // Another list has a song that was in none, and doesn't any more.
  StreamId famous = stream_id("spotify:track:t4");
  StreamList one = stream_these(&famous, 1);
  Got list = GOT(d, stream_create_playlist(d->core, "More", 0, &one, got_it, &got));
  static const char after[] = "Nights of Kanye|Kanye West|Fantasy 0|Fantasy 1|Fantasy 3|Runaway|Mercy|Famous";
  CHECK(until(d, 4, after, finds, (void *)after));
  stream_delete_playlist(d->core, list.item);
  CHECK(until(d, 4, "it to go", finds, (void *)before));
  device_free(d);
}

static void an_hour_of_songs_reads_as_an_hour(void) {
  Device *d = device_new((Setup){.before = a_playlist_of_kanye});
  const StreamPage *page = page_of(d, stream_id("spotify:playlist:mine"));
  CHECK(page);
  if (page) CHECK_STR(aza_str(page->detail), "3 songs · 2 hr 10 min");
  aza_snap_drop(page);
  device_free(d);
}

static void nobody_signed_in_is_no_error_while_there_is_something_to_show(void) {
  Device *d = device_new((Setup){.before = a_playlist_of_kanye});
  StreamPageFeed *mine = stream_page_open(d->core, stream_id("spotify:playlist:mine"));
  Got answer = GOT(d, stream_page_refresh(mine, got_it, &got));
  CHECK_INT(answer.error, STREAM_OK);
  stream_page_close(mine);
  static const char *const never[] = {"spotify:playlist:never", "spotify:album:never", "spotify:artist:never", "spotify:show:never"};
  for (int i = 0; i < 4; i++) {
    StreamPageFeed *page = stream_page_open(d->core, stream_id(never[i]));
    answer = GOT(d, stream_page_refresh(page, got_it, &got));
    CHECK_INT(answer.error, STREAM_NOT_SIGNED_IN);
    stream_page_close(page);
  }
  answer = GOT(d, stream_refresh_library(d->core, false, got_it, &got));
  CHECK_INT(answer.error, STREAM_OK);
  answer = GOT(d, stream_refresh_library(d->core, true, got_it, &got));
  CHECK_INT(answer.error, STREAM_NOT_SIGNED_IN);
  stream_wake(d->core);
  aza_sleep(NULL, 50);
  CHECK_STR(aza_str(said(d, 0)), "");
  device_free(d);
}

#define HELD_TESTS TEST(search_finds_whats_in_your_lists), TEST(an_hour_of_songs_reads_as_an_hour), TEST(nobody_signed_in_is_no_error_while_there_is_something_to_show)
