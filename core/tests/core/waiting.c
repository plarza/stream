// Nothing asked on the main thread waits, however large the library; and whatever another device wrote, it goes on.
#include "device.h"

// Under a sanitizer it is what is done that counts, not how much of it: the full size is for the plain build.
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
enum { MANY = 4000 };
#else
enum { MANY = 100000 };
#endif

static bool fill_with_many(AzaDb *db, void *context) {
  (void)context;
  aza_sql(db,
          "WITH RECURSIVE n (n) AS (SELECT 1 UNION ALL SELECT n + 1 FROM n WHERE n < ?1)"
          " INSERT INTO tracks (id, source, title, artist, artist_id, album, album_id, track_no, disc_no, ms, quality, added, kept, k_title, k_artist, k_album)"
          " SELECT 'spotify:track:' || n, 1, 'Song number ' || n, 'Artist ' || (n % 900), 'spotify:artist:' || (n % 900), 'Album ' || (n % 9000), 'spotify:album:' || (n % 9000),"
          " n % 12, 1, 180000, 'OGG 320', n, 'x' || n, 'song number ' || n, 'artist ' || (n % 900), 'album ' || (n % 9000) FROM n",
          "i", (int64_t)MANY);
  return aza_db_good(db);
}

typedef struct {
  const char *what;
  double worst;
} Slowest;

static uint64_t since_call;
static Slowest slowest;
static double all_calls;
static size_t call_count;

static void call_ended(const char *what) {
  double took = ms_since(since_call);
  all_calls += took;
  call_count++;
  if (took > slowest.worst) slowest = (Slowest){what, took};
}

#define CALL(what)           \
  do {                       \
    since_call = tick();     \
    what;                    \
    call_ended(#what);       \
  } while (0)

static bool has_many(Device *d, void *songs) {
  (void)d;
  const StreamRows *rows = stream_songs(songs);
  bool all = rows && rows->count == MANY;
  aza_snap_drop(rows);
  return all;
}

static bool one_changed(AzaDb *db, void *context) {
  aza_sql(db, "UPDATE tracks SET title = ?1 WHERE id = 'spotify:track:500'", "t", context);
  return aza_db_good(db);
}

static void a_hundred_thousand_songs_hold_nobody_up(void) {
  Device *d = device_new((Setup){0});
  CHECK(stream_library_write(d->core->lib, fill_with_many, NULL));
  uint64_t since = tick();
  StreamSongs *songs = stream_songs_open(d->core, DOWNLOADED, (StreamOrder){0});
  until(d, 16, "a hundred thousand songs", has_many, songs);
  double first = ms_since(since);
  // One of them changes: the others are the same songs.
  const StreamRows *before = stream_songs(songs);
  uint64_t generation = stream_songs_generation(songs);
  since = tick();
  CHECK(stream_library_write(d->core->lib, one_changed, "Another"));
  while (stream_songs_generation(songs) == generation) aza_sleep(NULL, 1);
  double again = ms_since(since);
  const StreamRows *after = stream_songs(songs);
  size_t others = 0;
  for (uint32_t i = 0; i < MANY; i++) others += before->rows[i].track != after->rows[i].track;
  CHECK_INT(others, 1);
  printf("%d songs: %.0f ms to the first snapshot, %.0f ms from a change to the next\n", MANY, first, again);

  // What the interface calls, while the library is written to.
  StreamTrack track = *after->rows[7].track;
  StreamItem item = stream_item_of(&track);
  StreamItem list = {.id = stream_id("spotify:album:7"), .kind = STREAM_ALBUM, .source = STREAM_SPOTIFY, .title = "Album 7", .subtitle = "x"};
  StreamSearch *search = stream_search_open(d->core);
  CALL(stream_release(before));
  CALL(stream_release(after));
  for (int round = 0; round < 64; round++) {
    char text[32];
    snprintf(text, sizeof text, "Another %d", round);
    if (round % 8 == 0) CHECK(stream_library_write(d->core->lib, one_changed, text));
    StreamSongs *opened;
    StreamPageFeed *page;
    StreamShelf *shelf;
    StreamTicket ticket;
    CALL(opened = stream_songs_open(d->core, stream_songs_of(list.id), (StreamOrder){0}));
    CALL(page = stream_page_open(d->core, stream_id_format("spotify:album:%d", round)));
    CALL(shelf = stream_shelf_open(d->core, STREAM_ALBUMS, round % 2 ? "a" : NULL));
    CALL(stream_songs_reorder(opened, (StreamOrder){.sort = STREAM_BY_TITLE}));
    CALL(stream_release(stream_songs(songs)));
    CALL(stream_songs_generation(songs));
    CALL(stream_release(stream_page(page)));
    CALL(stream_release(stream_shelf(shelf)));
    CALL(stream_release(stream_home(d->core)));
    CALL(stream_generation(d->core, STREAM_LISTS));
    CALL(stream_download_of(d->core, track.id));
    CALL(stream_set_pinned(d->core, &list, round % 2 == 0));
    CALL(stream_is_pinned(d->core, list.id));
    CALL(stream_search_for(search, text, STREAM_FIND_ALL));
    CALL(stream_pick(d->core, &item));
    CALL(stream_release(stream_lyrics(d->core, &track)));
    CALL(ticket = stream_look_up(d->core, track.id, got_it, &(Got){0}));
    CALL(stream_cancel(d->core, ticket));
    CALL(stream_set_app_preference(d->core, "key", round % 2 ? "1" : "2"));
    CALL(stream_deliver(d->core));
    CALL(stream_shelf_close(shelf));
    CALL(stream_page_close(page));
    CALL(stream_songs_close(opened));
    aza_sleep(NULL, 2);
  }
  CALL(stream_search_close(search));
  CALL(stream_songs_close(songs));
  printf("%zu calls: %.4f ms each, at worst %.3f ms, %s\n", call_count, all_calls / (double)call_count, slowest.worst, slowest.what);
  device_free(d);
}

// ---- whatever another device wrote -----------------------------------------------------------------

static uint64_t junk_dice = 3;
static uint64_t junk(uint64_t below) {
  junk_dice = junk_dice * 6364136223846793005u + 1442695040888963407u;
  return (junk_dice >> 33) % below;
}

static const char *some_junk(AzaArena *arena) {
  static const char *const parts[] = {"{", "}", "[", "]", "\"id\"", "\"key\"", "\"song\"", ":", ",", "null", "true", "-1", "1e999", "18446744073709551616", "\"Track\"", "\"Local\"", "\"local:track:1\"", "\"\"",
                                      "\"title\"", "\"artist\"", "\"on\"", "\"songs\"", "\"track\"", "\"device\"", "\"at_ms\"", "\"spotify\"", "\"spotify:track:x\"", "\"kind\"", "\"source\"", "\xff", "é"};
  static const char *const whole[] = {"{\"id\":\"local:track:1\",\"kind\":\"Track\",\"source\":\"Local\",\"title\":\"\",\"subtitle\":\"\",\"art\":\"\",\"downloaded\":3}",
                                      "{\"key\":\"\",\"title\":\"x\",\"artist\":\"\",\"duration_ms\":-5,\"spotify\":\"spotify:track:x\",\"hash\":\"\"}",
                                      "{\"on\":true,\"id\":\"x\",\"songs\":[null,3,\"spotify:track:x\"],\"name\":null}",
                                      "{\"track\":{\"id\":\"spotify:track:x\",\"source\":\"Spotify\",\"title\":\"\",\"artist\":\"\"},\"position_ms\":-1,\"at_ms\":9223372036854775807,\"playing\":true,\"device\":\"\"}"};
  if (junk(3) == 0) return whole[junk(4)];
  AzaBuf buf = {0};
  for (uint64_t i = 0, count = junk(12); i < count; i++) aza_add_text(&buf, parts[junk(sizeof parts / sizeof *parts)]);
  const char *text = aza_put_text(arena, aza_all(&buf));
  aza_free(&buf);
  return text;
}

static AzaValue junk_value(AzaArena *arena) {
  switch (junk(6)) {
    case 0: return v_int((int64_t)(junk_dice ^ junk_dice << 31));
    case 1: return v_real(-1.5e300);
    case 2: return v_null();
    default: return v_text(some_junk(arena));
  }
}

static bool write_junk(AzaTx *tx, void *context) {
  static const struct { const char *collection; const char *fields[4]; const char *ids[3]; } KINDS[] = {
      {"pins", {"position", "item", "hash"}, {"spotify:album:x", "local:track:1", "?"}},
      {"entries", {"position", "song"}, {"mine/a", "mine/", "odd"}},
      {"playlists", {"name", "spotify", "soundcloud"}, {"mine", "other", "x:y"}},
      {"plays", {"device", "at", "track", "hash"}, {"aa/1", "bb/2", "cc"}},
      {"playing", {"state"}, {"now", "then", "x"}},
      {"settings", {"value"}, {"servicesOff", "normalization", "app.x"}},
      {"songs", {"title", "track", "gain", "art"}, {"00", "0000000000000000000000000000000000000000000000000000000000000001", "z"}},
  };
  AzaArena *arena = context;
  for (int i = 0; i < 8; i++) {
    uint64_t kind = junk(sizeof KINDS / sizeof *KINDS);
    AzaSet fields[4];
    size_t count = 0;
    for (int k = 0; k < 4 && KINDS[kind].fields[k]; k++) fields[count++] = (AzaSet){KINDS[kind].fields[k], junk_value(arena)};
    aza_insert(tx, KINDS[kind].collection, aza_str(KINDS[kind].ids[junk(3)]), fields, count);
  }
  return aza_db_good(aza_tx_db(tx));
}

static void whatever_another_device_wrote_it_goes_on(void) {
  Device *d = device_new((Setup){0});
  StreamHistoryFeed *history = stream_history_open(d->core);
  StreamId mine = stream_id("stream:playlist:mine");
  StreamSongs *songs = stream_songs_open(d->core, stream_songs_of(mine), (StreamOrder){0});
  StreamPageFeed *page = stream_page_open(d->core, mine);
  for (int round = 0; round < 256; round++) {
    AzaArena arena = {0};
    stream_library_share(d->core->lib, write_junk, &arena);
    aza_arena_free(&arena);
    pump(d);
    if (round % 16 == 0) stream_set_pinned(d->core, &(StreamItem){.id = mine, .kind = STREAM_PLAYLIST, .title = "x", .subtitle = ""}, round % 32 == 0);
    if (round % 16 == 1) stream_rename_playlist(d->core, mine, "y");
    if (round % 16 == 2) stream_import_link(d->core, "https://soundcloud.com:x/%zz?#", 0, NULL, NULL);
    aza_sleep(NULL, 1);
  }
  // It still answers.
  Got made = GOT(d, stream_create_playlist(d->core, "Fine", 0, NULL, got_it, &got));
  CHECK_STR(aza_str(made.title), "Fine");
  const StreamHistory *plays = stream_history(history);
  CHECK(plays);
  aza_snap_drop(plays);
  stream_history_close(history);
  stream_songs_close(songs);
  stream_page_close(page);
  device_again(d);
  device_free(d);
}

#define WAITING_TESTS TEST(a_hundred_thousand_songs_hold_nobody_up), TEST(whatever_another_device_wrote_it_goes_on)
