// What the core works out by itself, against the Rust's own answers (tests/core/vectors).
#include "tests/large.h"
#include "tests/test.h"

#include <time.h>
#include <unistd.h>

#include "app/core.h"
#include "crypto/blake3.h"

static const AzaJson *vectors(AzaArena *arena, const char *name) {
  AzaBuf path = {0};
  AzaBuf text = {0};
  aza_add_format(&path, "tests/core/vectors/%s", name);
  const AzaJson *all = aza_read_file(&text, path.at, NULL) ? aza_json_read(arena, aza_all(&text), NULL) : NULL;
  CHECK(all);
  aza_free(&path);
  aza_free(&text);
  return all;
}

static AzaStr at(const AzaJson *row, size_t place) {
  return aza_json_str(aza_json_at(row, place));
}

static void names(void) {
  AzaArena arena = {0};
  const AzaJson *all = vectors(&arena, "names.json");
  AZA_EACH(row, aza_json_get(all, "names")) {
    AzaStr s = at(row, 0);
    AzaStr owner = at(row, 1);
    CHECK_STR(aza_str(stream_sorting(&arena, s)), at(row, 2).at);
    CHECK_STR(stream_artist_key(&arena, s), at(row, 3).at);
    CHECK_STR(aza_str(stream_primary_artist(&arena, s)), at(row, 4).at);
    CHECK_STR(aza_str(stream_credited_artist(&arena, s, owner)), at(row, 5).at);
    CHECK_STR(stream_str(stream_local_album(owner, s)), at(row, 6).at);
    CHECK_STR(stream_str(stream_local_artist(s)), at(row, 7).at);
  }
  AzaStr text = aza_json_str(aza_json_get(all, "long"));
  AZA_EACH(row, aza_json_get(all, "blake3")) {
    uint8_t hash[32];
    AzaBuf hex = {0};
    aza_blake3(aza_upto(text, (size_t)aza_json_int(aza_json_at(row, 0), 0)), hash);
    aza_add_hex(&hex, aza_bytes(hash, 32));
    CHECK_STR(aza_all(&hex), at(row, 1).at);
    aza_free(&hex);
  }
  aza_arena_free(&arena);
}

static StreamSong song_of(const AzaJson *row) {
  return (StreamSong){.title = at(row, 0).at, .artist = at(row, 1).at, .duration_ms = (uint32_t)aza_json_int(aza_json_at(row, 2), 0), .isrc = at(row, 3).at};
}

static void matching(void) {
  AzaArena arena = {0};
  const AzaJson *all = vectors(&arena, "matching.json");
  AZA_EACH(row, aza_json_get(all, "scores")) {
    StreamSong a = song_of(aza_json_at(row, 0));
    StreamSong b = song_of(aza_json_at(row, 1));
    float score = stream_score(stream_prepare(&arena, &a), stream_prepare(&arena, &b));
    uint32_t bits;
    memcpy(&bits, &score, 4);
    CHECK_INT(bits, aza_json_int(aza_json_at(row, 2), 0));
  }
  AZA_EACH(row, aza_json_get(all, "quality")) CHECK_INT(stream_quality(at(row, 0)), aza_json_int(aza_json_at(row, 1), 0));
  aza_arena_free(&arena);
}

static bool eight_apart(void *context, StreamId a, StreamId b) {
  (void)context;
  int64_t x = 0;
  int64_t y = 0;
  aza_int(stream_id_rest(stream_str(a)), &x);
  aza_int(stream_id_rest(stream_str(b)), &y);
  return x % 8 == y % 8 && x % 8 < 4;
}

static void ranking(void) {
  AzaArena arena = {0};
  AZA_EACH(row, vectors(&arena, "ranking.json")) {
    StreamItemList lists[3] = {0};
    size_t count = 0;
    AZA_EACH(list, aza_json_at(row, 1)) {
      AZA_EACH(item, list) AZA_PUSH(&lists[count], ((StreamItem){.id = stream_id_str(at(item, 0)), .title = at(item, 1).at, .subtitle = at(item, 2).at}));
      count++;
    }
    StreamRankedList ranked = {0};
    stream_rank(&arena, at(row, 0).at, lists, count, eight_apart, NULL, &ranked);
    const AzaJson *want = aza_json_at(row, 2);
    CHECK_INT(ranked.count, want->count);
    for (size_t i = 0; i < ranked.count && ranked.count == want->count; i++) {
      const AzaJson *copies = aza_json_at(want, i);
      CHECK_INT(ranked.items[i].count, copies->count);
      for (size_t k = 0; k < ranked.items[i].count && k < copies->count; k++) CHECK_STR(stream_str(ranked.items[i].copies[k]->id), at(copies, k).at);
    }
    for (size_t i = 0; i < count; i++) free(lists[i].items);
    free(ranked.items);
  }
  aza_arena_free(&arena);
}

static void lengths(void) {
  static const struct { uint32_t songs; uint64_t minutes; const char *want; } CASES[] = {
      {802, 2865, "802 songs · 47 hr 45 min"}, {2, 120, "2 songs · 2 hr"}, {1, 59, "1 song · 59 min"}, {3, 61, "3 songs · 1 hr 1 min"}, {3, 60, "3 songs · 1 hr"},
  };
  AzaArena arena = {0};
  for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) CHECK_STR(aza_str(stream_songs_detail(&arena, 0, CASES[i].songs, CASES[i].minutes * 60000 + 59999)), CASES[i].want);
  CHECK_STR(aza_str(stream_songs_detail(&arena, 2018, 12, 18000)), "2018 · 12 songs · 18 sec");
  aza_arena_free(&arena);
}

static void spellings(void) {
  AzaArena arena = {0};
  CHECK_STR(aza_str(stream_primary_artist(&arena, AZA_STR("Ada Field feat. Juno"))), "Ada Field");
  CHECK_STR(aza_str(stream_primary_artist(&arena, AZA_STR("Ada & Field"))), "Ada & Field");
  CHECK_STR(aza_str(stream_credited_artist(&arena, AZA_STR("Ada Field & The Choir"), AZA_STR("Ada Field"))), "Ada Field");
  CHECK_STR(aza_str(stream_credited_artist(&arena, AZA_STR("Field, The Maker"), AZA_STR("Juno"))), "Field, The Maker");
  CHECK(aza_same(stream_artist_key(&arena, AZA_STR("Ada\u2010Z")), stream_artist_key(&arena, AZA_STR("ada z"))));
  aza_arena_free(&arena);
}

// Bytes that aren't text, and every length of them.
static void nonsense(void) {
  uint64_t dice = 7;
  for (int round = 0; round < 1 << 11; round++) {
    char bytes[64];
    size_t length = (size_t)round % 63;
    static const char some[] = "([)]feat. - \xc3\xa9\xff\xe2\x80\x99&,;'.\xce\xa3 live";
    for (size_t i = 0; i < length; i++) {
      dice = dice * 6364136223846793005u + 1442695040888963407u;
      bytes[i] = some[(dice >> 33) % (sizeof some - 1)];
    }
    bytes[length] = 0;
    AzaArena arena = {0};
    AzaStr s = aza_bytes(bytes, length);
    stream_sorting(&arena, s);
    stream_credited_artist(&arena, s, aza_upto(s, length / 2));
    stream_quality(s);
    StreamSong song = {.title = bytes, .artist = bytes};
    const StreamPrepared *read = stream_prepare(&arena, &song);
    float score = stream_score(read, read);
    CHECK(score >= 0 && score <= 1);
    StreamItemList list = {0};
    StreamRankedList ranked = {0};
    AZA_PUSH(&list, ((StreamItem){.id = 1, .title = bytes, .subtitle = bytes}));
    stream_rank(&arena, bytes, &list, 1, NULL, NULL, &ranked);
    CHECK_INT(ranked.count, 1);
    free(list.items);
    free(ranked.items);
    aza_arena_free(&arena);
  }
}

// ---- the library the Rust core left -------------------------------------------------------------------

#define DEVICE "00000000000000aa"

typedef struct {
  StreamLibrary lib;  // of a store alone: only to read
  AzaArena arena;
  const AzaJson *want;
} Left;

#define SAME_JSON(want, write)                    \
  do {                                            \
    AzaBuf is_buf = {0};                          \
    AzaBuf should_buf = {0};                      \
    AzaJsonOut is_out = {.buf = &is_buf};         \
    AzaJsonOut should_out = {.buf = &should_buf}; \
    AzaJsonOut *out = &is_out;                    \
    write;                                        \
    aza_json_put(&should_out, want);              \
    aza_room(&should_buf, 0);                     \
    CHECK_STR(aza_all(&is_buf), should_buf.at);   \
    aza_free(&is_buf);                            \
    aza_free(&should_buf);                        \
  } while (0)

static void put_items(AzaJsonOut *out, StreamItems items) {
  aza_json_open_list(out);
  for (uint32_t i = 0; i < items.count; i++) stream_write_item(out, &items.items[i]);
  aza_json_close_list(out);
}

static uint32_t int_at(const AzaJson *row, size_t place) {
  return (uint32_t)aza_json_int(aza_json_at(row, place), 0);
}

static void check_songs(AzaDb *db, Left *left, const AzaJson *row) {
  StreamList list = {.kind = STREAM_SONGS_OF};
  const AzaJson *of = aza_json_at(row, 0);
  StreamId ids[8];
  if (aza_json_is(of, AZA_NUMBER)) list.kind = aza_json_int(of, 0) ? STREAM_DOWNLOADED : STREAM_UPLOADS;
  if (aza_json_is(of, AZA_STRING)) list.of = stream_id_str(of->text);
  if (aza_json_is(of, AZA_LISTED)) {
    list.kind = STREAM_THESE;
    list.ids = ids;
    AZA_EACH(id, of) ids[list.count++] = stream_id_str(id->text);
  }
  StreamOrder order = {.sort = (StreamSort)int_at(row, 1), .reversed = aza_json_true(aza_json_at(row, 2)), .find = at(row, 3).at};
  StreamListing listing;
  stream_list_songs(&listing, &list, &order, int_at(row, 4));
  const StreamRows *rows = stream_read_rows(db, &left->lib, &listing, NULL);
  const StreamRows *again = stream_read_rows(db, &left->lib, &listing, NULL);
  CHECK(stream_same_rows(rows, again));
  const AzaJson *want = aza_json_at(row, 5);
  CHECK_INT(rows->count, want->count);
  uint32_t i = 0;
  AZA_EACH(one, want) {
    if (i >= rows->count) break;
    CHECK_STR(stream_str(rows->rows[i].key), at(one, 0).at);
    CHECK_STR(stream_str(rows->rows[i++].track->id), at(one, 1).at);
  }
  aza_snap_drop(rows);
  aza_snap_drop(again);
  stream_listing_free(&listing);
}

// The Rust says "95 min" where it's "1 hr 35 min" now.
static AzaStr detail_now(AzaArena *arena, AzaStr detail) {
  ptrdiff_t dot = aza_find(detail, AZA_STR(" songs · "));
  size_t from = (size_t)dot + strlen(" songs · ");
  uint64_t minutes;
  if (dot < 0 || !aza_ends(detail, AZA_STR(" min")) || !aza_uint(aza_upto(aza_from(detail, from), detail.length - from - 4), &minutes) || minutes < 60) return detail;
  if (minutes % 60 == 0) return aza_put_format(arena, "%.*s%llu hr", (int)from, detail.at, minutes / 60);
  return aza_put_format(arena, "%.*s%llu hr %llu min", (int)from, detail.at, minutes / 60, minutes % 60);
}

static void check_page(AzaDb *db, Left *left, const AzaJson *row) {
  AzaArena *arena;
  StreamPage *page = stream_read_page(db, &left->lib, stream_id_str(at(row, 0)), 0, &arena, NULL);
  const AzaJson *want = aza_json_at(row, 1);
  CHECK_INT(page != NULL, !aza_json_is_null(want));
  if (!page || aza_json_is_null(want)) return aza_snap_drop(page);
  ((AzaJson *)aza_json_at(want, 1))->text = detail_now(&left->arena, at(want, 1));
  SAME_JSON(want, {
    aza_json_open_list(out);
    stream_write_item(out, &page->item);
    aza_json_put_text(out, page->detail);
    aza_json_put_text(out, page->description);
    aza_json_put_int(out, page->songs);
    aza_json_put_int(out, page->can_download);
    aza_json_put_int(out, page->downloaded);
    aza_json_put_int(out, page->coming);
    aza_json_put_text(out, page->quality);
    if (page->by.id) {
      aza_json_open(out);
      aza_json_key(out, "id");
      aza_json_put_str(out, stream_str(page->by.id));
      aza_json_key(out, "name");
      aza_json_put_text(out, page->by.name);
      aza_json_close(out);
    } else {
      aza_json_put_null(out);
    }
    aza_json_put_bool(out, page->saved);
    aza_json_put_bool(out, page->pinned);
    aza_json_open_list(out);
    for (uint32_t i = 0; i < page->release_count; i++) stream_write_release(out, &page->releases[i]);
    aza_json_close_list(out);
    if (page->artist) stream_write_artist(out, page->artist);
    else aza_json_put_null(out);
    aza_json_open_list(out);
    for (uint32_t i = 0; i < page->episode_count; i++) {
      aza_json_open(out);
      aza_json_key(out, "track");
      stream_write_track(out, page->episodes[i].track);
      aza_json_key(out, "released");
      aza_json_put_text(out, page->episodes[i].released);
      aza_json_key(out, "description");
      aza_json_put_text(out, page->episodes[i].description);
      aza_json_key(out, "resume_ms");
      aza_json_put_int(out, page->episodes[i].resume_ms);
      aza_json_key(out, "played");
      aza_json_put_bool(out, page->episodes[i].played);
      aza_json_close(out);
    }
    aza_json_close_list(out);
    aza_json_close_list(out);
  });
  StreamPage *again = stream_read_page(db, &left->lib, page->item.id, 0, &arena, NULL);
  CHECK(stream_same_page(page, again));
  aza_snap_drop(page);
  aza_snap_drop(again);
}

static void check_history(AzaDb *db, Left *left, const AzaJson *want) {
  const StreamHistory *history = stream_read_history(db, &left->lib, DEVICE, NULL);
  const StreamHistory *again = stream_read_history(db, &left->lib, DEVICE, NULL);
  CHECK(stream_same_history(history, again));
  CHECK_INT(history->count, want->count);
  uint32_t i = 0;
  AZA_EACH(one, want) {
    if (i == history->count) break;
    const StreamPlay *play = &history->plays[i++];
    CHECK_STR(stream_str(play->key), at(one, 0).at);
    SAME_JSON(aza_json_at(one, 1), stream_write_track(out, play->track));
    CHECK_INT(play->played_at, aza_json_int(aza_json_at(one, 2), 0));
    CHECK_STR(aza_str(play->device), at(one, 3).at);
    CHECK_INT(play->playable, aza_json_true(aza_json_at(one, 4)));
  }
  // The days are SQLite's, as they were asked for before.
  AzaQuery *query = aza_query(db, "SELECT date(at, 'unixepoch', 'localtime') AS day, count(*) FROM plays GROUP BY day ORDER BY day DESC", "");
  uint32_t first = 0;
  for (uint32_t day = 0; aza_next(query); day++) {
    CHECK(day < history->day_count);
    if (day >= history->day_count) continue;
    CHECK_STR(aza_col_str(query, 0), history->days[day].day);
    CHECK_INT(aza_col_int(query, 1), history->days[day].plays);
    CHECK_INT(history->days[day].first, first);
    first += history->days[day].plays;
  }
  aza_snap_drop(history);
  aza_snap_drop(again);
}

static bool check_library(AzaDb *db, void *context) {
  Left *left = context;
  AZA_EACH(want, aza_json_get(left->want, "tracks")) {
    StreamTrack track;
    CHECK(stream_db_track_by_id(db, &left->arena, stream_id_str(aza_json_str_at(want, "id")), &track));
    SAME_JSON(want, stream_write_track(out, &track));
    StreamStreamed row = stream_as_streamed(&track);
    CHECK_INT(row.id, track.id);
  }
  AZA_EACH(row, aza_json_get(left->want, "songs")) check_songs(db, left, row);
  AZA_EACH(row, aza_json_get(left->want, "shelves")) {
    StreamListing listing;
    stream_list_shelf(&listing, (StreamShelfKind)int_at(row, 0), at(row, 1).at, int_at(row, 2));
    const StreamItems *items = stream_read_items(db, &listing, NULL);
    SAME_JSON(aza_json_at(row, 3), put_items(out, *items));
    CHECK(stream_same_items(items, items));
    aza_snap_drop(items);
    stream_listing_free(&listing);
  }
  check_history(db, left, aza_json_get(left->want, "plays"));
  AZA_EACH(row, aza_json_get(left->want, "homes")) {
    const StreamHome *home = &stream_read_home(db, DEVICE, int_at(row, 0), NULL)->shown;
    SAME_JSON(aza_json_at(row, 1), put_items(out, home->pins));
    SAME_JSON(aza_json_at(row, 2), put_items(out, home->recents));
    SAME_JSON(aza_json_at(row, 3), put_items(out, home->artists));
    SAME_JSON(aza_json_at(row, 4), put_items(out, home->albums));
    SAME_JSON(aza_json_at(row, 5), put_items(out, home->songs));
    aza_snap_drop(home);
  }
  AZA_EACH(row, aza_json_get(left->want, "pages")) check_page(db, left, row);
  AZA_EACH(row, aza_json_get(left->want, "found")) {
    StreamItemList found = {0};
    stream_db_search(db, &left->arena, at(row, 0).at, (StreamFilter)int_at(row, 1), 40, &found);
    SAME_JSON(aza_json_at(row, 2), {
      aza_json_open_list(out);
      for (size_t i = 0; i < found.count; i++) {
        aza_json_open_list(out);
        aza_json_put_str(out, stream_str(found.items[i].id));
        aza_json_put_text(out, found.items[i].subtitle);
        aza_json_close_list(out);
      }
      aza_json_close_list(out);
    });
    free(found.items);
  }
  return aza_db_good(db);
}

static void a_library_of_the_rust(void) {
  char path[] = "/tmp/stream-app-XXXXXX";
  AzaBuf bytes = {0};
  AzaError error = {0};
  close(mkstemp(path));
  CHECK(aza_read_file(&bytes, "tests/core/vectors/library.db", NULL) && aza_write_file(path, aza_all(&bytes), NULL));
  Left left = {0};
  left.want = vectors(&left.arena, "library.json");
  left.lib.store = aza_store_open(&(AzaStoreOptions){.path = path});
  left.lib.tracks = stream_tracks_new();
  CHECK(aza_read(left.lib.store, NULL, check_library, &left, &error));
  CHECK_STR(aza_str(error.message), "");
  aza_store_close(left.lib.store);
  stream_tracks_free(left.lib.tracks);
  aza_arena_free(&left.arena);
  aza_free(&bytes);
  unlink(path);
}

static bool check_schema(AzaDb *db, void *context) {
  const AzaJson *want = context;
  AZA_EACH(row, want) {
    if (aza_starts(at(row, 0), AZA_STR("_sync"))) continue;
    AzaQuery *query = aza_query(db, "SELECT sql FROM sqlite_schema WHERE name = ?1", "s", at(row, 0));
    bool there = aza_next(query);
    CHECK(there);
    if (!there) continue;
    CHECK_STR(aza_col_str(query, 0), at(row, 1).at);
    aza_done(query);
  }
  return aza_db_good(db);
}

// The tables and triggers, text for text.
static void the_same_schema(void) {
  AzaArena arena = {0};
  AzaBuf steps[3] = {0};
  AzaBuf shared = {0};
  AzaError error = {0};
  const AzaJson *want = vectors(&arena, "schema.json");
  AZA_EACH(row, want) {
    static const char *const names[] = {"songs", "playlists", "entries", "pins", "plays", "playing", "settings", "_files"};
    for (size_t i = 0; i < 8; i++) {
      if (aza_same(at(row, 0), aza_str(names[i]))) aza_add_format(&shared, "%s;", at(row, 1).at);
    }
  }
  stream_add_library_steps(steps);
  const char *migrations[] = {shared.at, steps[0].at, steps[1].at, steps[2].at};
  AzaStore *store = aza_store_open(&(AzaStoreOptions){.migrations = migrations, .migration_count = 4});
  CHECK(aza_read(store, NULL, check_schema, (void *)want, &error));
  CHECK_STR(aza_str(error.message), "");
  aza_store_close(store);
  for (int i = 0; i < 3; i++) aza_free(&steps[i]);
  aza_free(&shared);
  aza_arena_free(&arena);
}

// ---- small things ---------------------------------------------------------------------------------------

static void numbers_and_descriptions_read_well(void) {
  static const struct { uint64_t n; const char *want; } CASES[] = {{1234567, "1,234,567"}, {12, "12"}, {0, "0"}, {1000, "1,000"}, {999999, "999,999"}, {UINT64_MAX, "18,446,744,073,709,551,615"}};
  AzaArena arena = {0};
  for (size_t i = 0; i < sizeof CASES / sizeof *CASES; i++) {
    AzaBuf buf = {0};
    stream_add_thousands(&buf, CASES[i].n);
    CHECK_STR(aza_all(&buf), CASES[i].want);
    aza_free(&buf);
  }
  CHECK_STR(aza_str(stream_plain(&arena, "<a href=x>Rock</a> &amp; roll, it&#x27;s")), "Rock & roll, it's");
  CHECK_STR(aza_str(stream_plain(&arena, "a > b < c")), "a > b ");
  aza_arena_free(&arena);
}

static void a_disk_thats_unplugged_loses_nothing(void) {
  char here[] = "/tmp/stream-look-XXXXXX";
  AzaArena arena = {0};
  CHECK(mkdtemp(here) != NULL);
  AzaStr song = aza_put_format(&arena, "%s/a.mp3", here);
  AzaStr gone_song = aza_put_format(&arena, "%s/c.mp3", here);
  aza_make_folders(aza_put_format(&arena, "%s/Take.logicx/Audio", here).at, NULL);
  aza_make_folders(aza_put_format(&arena, "%s/kept", here).at, NULL);
  CHECK(aza_write_file(song.at, AZA_STR("x"), NULL));
  CHECK(aza_write_file(aza_put_format(&arena, "%s/Take.logicx/Audio/stem.wav", here).at, AZA_STR("x"), NULL));
  CHECK(aza_write_file(aza_put_format(&arena, "%s/kept/b.flac", here).at, AZA_STR("x"), NULL));
  // A link back up isn't followed round and round.
  CHECK_INT(symlink(here, aza_put_format(&arena, "%s/again", here).at), 0);
  StreamKnownFile known[] = {{"/Volumes/Gone/b.mp3", 1, 1}, {gone_song.at, 1, 1}};
  AzaStr both[] = {aza_str(here), AZA_STR("/Volumes/Gone")};
  AzaStr skip = aza_put_format(&arena, "%s/kept", here);
  for (int roots = 2; roots >= 1; roots--) {
    StreamNewFiles new = {0};
    StreamTexts gone = {0};
    stream_look(&arena, &(StreamTexts){.items = both, .count = (size_t)roots}, skip.at, known, 2, &new, &gone, NULL);
    CHECK_INT(new.count, 1);
    if (new.count) CHECK_STR(aza_str(new.items[0].rel), "a.mp3");
    // A folder that's taken off the list does.
    CHECK_INT(gone.count, roots == 2 ? 1 : 2);
    if (gone.count) CHECK_STR(gone.items[gone.count - 1], gone_song.at);
    free(new.items);
    free(gone.items);
  }
  aza_remove_tree(here);
  aza_arena_free(&arena);
}

// What a page said last, with bytes of it changed.
static void pages_that_are_damaged(void) {
  static const char page[] =
      "{\"songs\":[\"spotify:track:a\",\"spotify:track:b\"],\"detail\":\"2 songs\",\"releases\":[{\"item\":{\"id\":\"spotify:album:x\",\"kind\":\"Album\",\"source\":\"Spotify\",\"title\":\"X\","
      "\"subtitle\":\"2019\",\"art\":null,\"downloaded\":false},\"kind\":\"Ep\",\"date\":\"2019\"}],\"artist\":{\"biography\":\"B\",\"header\":null,\"monthly_listeners\":5,\"followers\":6,"
      "\"world_rank\":null,\"top_cities\":[{\"city\":\"Sydney\",\"country\":\"AU\",\"listeners\":1}]},\"episodes\":[[\"2026\",\"about\"]]}";
  AzaArena arena = {0};
  AzaBuf back = {0};
  StreamKeptPage kept;
  CHECK(stream_read_kept(&arena, aza_str(page), &kept));
  stream_write_kept(&back, &kept);
  CHECK_STR(aza_all(&back), page);
  stream_free_kept(&kept);
  aza_free(&back);
  static const char some[] = "{}[]\",:0x\\-e.\xff\x80 null";
  uint64_t dice = 5;
  for (int round = 0; round < 1 << 14; round++) {
    char damaged[sizeof page];
    memcpy(damaged, page, sizeof page);
    for (int i = 0; i <= round % 3; i++) {
      dice = dice * 6364136223846793005u + 1442695040888963407u;
      damaged[(dice >> 40) % (sizeof page - 1)] = some[(dice >> 33) % (sizeof some - 1)];
    }
    AzaArena scratch = {0};
    if (stream_read_kept(&scratch, aza_bytes(damaged, sizeof page - 1 - (dice >> 50) % 9), &kept)) {
      AzaBuf buf = {0};
      stream_write_kept(&buf, &kept);
      CHECK(aza_json_read(&scratch, aza_all(&buf), NULL));
      aza_free(&buf);
    }
    stream_free_kept(&kept);
    aza_arena_free(&scratch);
  }
  aza_arena_free(&arena);
}

// ---- what your lists hold -----------------------------------------------------------------------------

static uint64_t held_dice = 11;
static uint64_t roll(uint64_t below) {
  held_dice = held_dice * 6364136223846793005u + 1442695040888963407u;
  return (held_dice >> 33) % below;
}

static const char *const SOME_WORDS[] = {"Neon",   "Coast", "Tunnel", "Kanye", "West",  "Night", "Drive", "Beyoncé", "Édith", "Straße", "東京",  "K.ONE", "don't", "Runaway", "Mercy",
                                         "Bound",  "2",     "Lights", "Late",  "Live",  "Remix", "The",   "Dusk",    "Lumen", "Ada",    "Field", "Juno",  "Œuvre", "сердце",  "Glow"};

static const char *some_text(AzaArena *arena, uint64_t most) {
  AzaBuf buf = {0};
  for (uint64_t i = 0, count = 1 + roll(most); i < count; i++) aza_add_format(&buf, "%s%s", i ? " " : "", SOME_WORDS[roll(sizeof SOME_WORDS / sizeof *SOME_WORDS)]);
  const char *text = aza_put_text(arena, aza_all(&buf));
  aza_free(&buf);
  return text;
}

static StreamStreamed some_song(AzaArena *arena, uint64_t n) {
  uint64_t album = roll(60);
  uint64_t by = album % 40;
  uint64_t also = roll(40);
  StreamCredit *artists = AZA_PUTS(arena, StreamCredit, 2);
  artists[0] = (StreamCredit){stream_id_format("spotify:artist:a%llu", by), aza_put_format(arena, "%s %llu", SOME_WORDS[by % 30], by).at};
  artists[1] = (StreamCredit){stream_id_format("spotify:artist:a%llu", also), aza_put_format(arena, "%s %llu", SOME_WORDS[also % 30], also).at};
  return (StreamStreamed){
      .id = stream_id_format("spotify:track:t%llu", n),
      .title = some_text(arena, 4),
      .artist = artists[0].name,
      .artist_id = artists[0].id,
      .artists = artists,
      .artist_count = 1 + (uint32_t)roll(2),
      .album = aza_put_format(arena, "%s %llu", SOME_WORDS[album % 30], album).at,
      .album_id = stream_id_format("spotify:album:b%llu", album),
      .duration_ms = 1000,
  };
}

typedef struct {
  StreamHeld *held;
  const char *query;
  StreamFilter filter;
  AzaArena arena;
  StreamItemList found;
} Finding;

static bool find_held(AzaDb *db, void *context) {
  Finding *its = context;
  stream_held_search(its->held, db, &its->arena, its->query, its->filter, 0, 1 << 20, &its->found);
  return aza_db_good(db);
}

static int by_id(const void *a, const void *b) {
  StreamId x = ((const StreamItem *)a)->id;
  StreamId y = ((const StreamItem *)b)->id;
  return x < y ? -1 : x > y;
}

static void same_held(StreamLibrary *lib, StreamHeld *kept, StreamHeld *fresh) {
  static const char *const queries[] = {"kanye", "west 3", "\"night drive\"", "neon -coast", "beyonce", "k.one", "dus", "a", "lumen 23", "東京"};
  for (size_t i = 0; i < sizeof queries / sizeof *queries; i++) {
    for (int filter = STREAM_FIND_SONGS; filter <= STREAM_FIND_ARTISTS; filter++) {
      Finding a = {.held = kept, .query = queries[i], .filter = (StreamFilter)filter};
      Finding b = {.held = fresh, .query = queries[i], .filter = (StreamFilter)filter};
      CHECK(stream_library_read(lib, find_held, &a) && stream_library_read(lib, find_held, &b));
      CHECK_INT(a.found.count, b.found.count);
      // The same things: of those equally good, which come first is chance.
      if (a.found.count == b.found.count && a.found.count && a.found.count < 128) {
        qsort(a.found.items, a.found.count, sizeof(StreamItem), by_id);
        qsort(b.found.items, b.found.count, sizeof(StreamItem), by_id);
        for (size_t k = 0; k < a.found.count; k++) CHECK(a.found.items[k].id == b.found.items[k].id && strcmp(a.found.items[k].title, b.found.items[k].title) == 0);
      }
      free(a.found.items);
      free(b.found.items);
      aza_arena_free(&a.arena);
      aza_arena_free(&b.arena);
    }
  }
}

static void nothing_told(void *context) {
  (void)context;
}

static bool write_entry(AzaTx *tx, void *context) {
  uint64_t *n = context;
  char id[32];
  char song[256];
  snprintf(id, sizeof id, "mine/k%llu", n[0]);
  snprintf(song, sizeof song, "{\"key\":\"k%llu\",\"title\":\"x\",\"artist\":\"y\",\"spotify\":\"spotify:track:t%llu\"}", n[0], n[1]);
  if (n[2]) aza_erase(tx, "entries", aza_str(id));
  else aza_insert(tx, "entries", aza_str(id), (AzaSet[]){{"position", v_text("V")}, {"song", v_text(song)}}, 2);
  return aza_db_good(aza_tx_db(tx));
}

// One change of the kinds there are.
static void change_library(StreamLibrary *lib) {
  AzaArena arena = {0};
  StreamListRow list = {.item = {.id = stream_id_format("spotify:playlist:l%llu", roll(6)), .kind = STREAM_PLAYLIST, .source = STREAM_SPOTIFY, .title = "L", .subtitle = "x"}, .snapshot = "s"};
  switch (roll(7)) {
    case 0:
    case 1: {
      StreamStreamed rows[20];
      for (int i = 0; i < 20; i++) rows[i] = some_song(&arena, roll(400));
      stream_library_streamed(lib, rows, 20);
      break;
    }
    case 2:
    case 3: {
      // Its songs are written first, as they always are.
      StreamId songs[50];
      StreamStreamed rows[50];
      size_t count = roll(50);
      for (size_t i = 0; i < count; i++) {
        rows[i] = some_song(&arena, roll(400));
        songs[i] = rows[i].id;
      }
      stream_library_streamed(lib, rows, count);
      stream_library_set_list_songs(lib, &list, songs, count);
      break;
    }
    case 4: {
      StreamListRows lists = {0};
      for (uint64_t i = 0, count = roll(6); i < count; i++) {
        list.item.id = stream_id_format("spotify:playlist:l%llu", i);
        AZA_PUSH(&lists, list);
      }
      stream_library_save_lists(lib, "spotify:", &lists);
      free(lists.items);
      break;
    }
    case 5: {
      StreamAlbumRow album = {.item = {.id = stream_id_format("spotify:album:b%llu", roll(60)), .kind = STREAM_ALBUM, .source = STREAM_SPOTIFY, .title = "Saved", .subtitle = "x"}};
      stream_library_put_album(lib, &album, roll(2) ? STREAM_SAVED : STREAM_NOT_SAVED);
      break;
    }
    default: {
      uint64_t n[] = {roll(30), roll(400), roll(3) == 0};
      stream_library_share(lib, write_entry, n);
      break;
    }
  }
  aza_arena_free(&arena);
}

static StreamLibrary *new_library(char path[static 32], AzaError *error) {
  snprintf(path, 32, "/tmp/stream-held-XXXXXX");
  if (!mkdtemp(path)) abort();
  AzaBuf file = {0};
  aza_add_format(&file, "%s/stream.db", path);
  StreamLibrary *lib = stream_library_open(file.at, path);
  CHECK(aza_sync_ready(lib->sync, error));
  aza_free(&file);
  return lib;
}

// Kept up from the rows that changed, it's what it would be if it were made anew.
static void what_your_lists_hold_is_kept_up(void) {
  char path[32];
  AzaError error = {0};
  StreamLibrary *lib = new_library(path, &error);
  StreamHeld *kept = stream_held_new();
  AzaWatch *watch = aza_watch_new(lib->store, nothing_told, NULL);
  for (int i = 0; i < 4; i++) aza_watch_rows(watch, stream_held_tables[i]);
  CHECK(stream_held_build(kept, lib, NULL));
  for (int round = 0; round < 48; round++) {
    for (uint64_t i = 0, count = 1 + roll(12); i < count; i++) change_library(lib);
    AzaRow *rows;
    size_t count;
    CHECK(aza_watch_take(watch, &rows, &count));
    CHECK(stream_held_take(kept, lib, rows, count, NULL));
    free(rows);
    StreamHeld *fresh = stream_held_new();
    CHECK(stream_held_build(fresh, lib, NULL));
    CHECK_INT(stream_held_size(kept).songs, stream_held_size(fresh).songs);
    CHECK_INT(stream_held_size(kept).others, stream_held_size(fresh).others);
    same_held(lib, kept, fresh);
    stream_held_free(fresh);
  }
  CHECK(stream_held_size(kept).songs > 20);
  aza_watch_free(watch);
  stream_held_free(kept);
  stream_library_close(lib);
  aza_remove_tree(path);
}

// Going from a song to its album or its artist works for what was never saved.
static void an_album_only_a_song_mentions(void) {
  char path[32];
  AzaError error = {0};
  AzaArena arena = {0};
  StreamLibrary *lib = new_library(path, &error);
  StreamStreamed row = some_song(&arena, 7);
  row.album = "Never Saved";
  row.album_id = stream_id("spotify:album:never");
  stream_library_streamed(lib, &row, 1);
  StreamItem item = {0};
  CHECK(stream_library_item(lib, &arena, row.album_id, &item));
  CHECK(item.kind == STREAM_ALBUM && item.id == row.album_id && strcmp(item.title, "Never Saved") == 0);
  CHECK(!stream_library_item(lib, &arena, stream_id("spotify:album:nowhere"), &item));
  aza_arena_free(&arena);
  stream_library_close(lib);
  aza_remove_tree(path);
}

static bool read_new(AzaDb *db, void *context) {
  const StreamHomeHeld *home = stream_read_home(db, DEVICE, 0, NULL);
  AzaBuf *said = context;
  aza_clear(said);
  for (uint32_t i = 0; i < home->shown.fresh.count; i++) aza_add_format(said, "%s by %s,", home->shown.fresh.items[i].title, home->shown.fresh.items[i].subtitle);
  aza_snap_drop(home);
  return true;
}

// What an artist you follow brought out these weeks, until it's opened, and nothing that is still to come.
static void what_is_new_by_those_you_follow(void) {
  char path[32];
  AzaError error = {0};
  AzaArena arena = {0};
  AzaBuf page = {0};
  AzaBuf said = {0};
  StreamLibrary *lib = new_library(path, &error);
  static const char *const names[] = {"Tomorrow", "Today", "Lately", "Long ago", "The best of"};
  static const int ago[] = {-1, 0, 20, 40, 3};
  aza_add_text(&page, "{\"songs\":[],\"detail\":\"\",\"releases\":[");
  for (int i = 0; i < 5; i++) {
    time_t then = time(NULL) - ago[i] * 86400;
    struct tm day;
    char date[16];
    strftime(date, sizeof date, "%Y-%m-%d", localtime_r(&then, &day));
    aza_add_format(&page, "%s{\"item\":{\"id\":\"spotify:album:%d\",\"kind\":\"Album\",\"source\":\"Spotify\",\"title\":\"%s\",\"subtitle\":\"2026\",\"art\":null,\"downloaded\":false},\"kind\":\"%s\",\"date\":\"%s\"}",
                   i ? "," : "", i, names[i], i == 4 ? "Compilation" : "Album", date);
  }
  aza_add_text(&page, "]}");
  StreamId who = stream_id("spotify:artist:a");
  stream_library_put_artist(lib, &(StreamItem){.id = who, .kind = STREAM_ARTIST, .source = STREAM_SPOTIFY, .title = "Someone", .subtitle = "Artist"}, STREAM_AS_IT_WAS);
  stream_library_set_page(lib, who, aza_all(&page));
  stream_library_read(lib, read_new, &said);
  CHECK_STR(aza_all(&said), "");
  stream_library_set_saved(lib, who, true);
  stream_library_read(lib, read_new, &said);
  CHECK_STR(aza_all(&said), "Today by Someone,Lately by Someone,");
  stream_library_add_recent(lib, &(StreamItem){.id = stream_id("spotify:album:1"), .kind = STREAM_ALBUM, .source = STREAM_SPOTIFY, .title = "Today", .subtitle = ""});
  stream_library_read(lib, read_new, &said);
  CHECK_STR(aza_all(&said), "Lately by Someone,");
  StreamIds old = {0};
  stream_library_miss(lib, "news:spotify:artist:a");
  stream_library_old_artists(lib, stream_now() - 60, &old);
  CHECK_INT(old.count, 0);
  stream_library_old_artists(lib, stream_now() + 60, &old);
  CHECK_INT(old.count, 1);
  free(old.items);
  aza_free(&page);
  aza_free(&said);
  aza_arena_free(&arena);
  stream_library_close(lib);
  aza_remove_tree(path);
}

typedef struct {
  int songs;
} Filling;

static bool fill_library(AzaDb *db, void *context) {
  const Filling *its = context;
  AzaArena arena = {0};
  for (int l = 0; l * 200 < its->songs; l++) {
    aza_sql(db, "INSERT INTO lists (id, name, saved) VALUES (?1, 'L', 1)", "s", stream_str(stream_id_format("spotify:playlist:l%d", l)));
  }
  for (int n = 0; n < its->songs; n++) {
    uint64_t by = roll((uint64_t)its->songs / 10);
    AzaStr artist = aza_put_format(&arena, "%s %s %llu", SOME_WORDS[by % 30], SOME_WORDS[by / 30 % 30], by);
    AzaStr title = aza_put_format(&arena, "%s %d", some_text(&arena, 4), n);
    AzaStr album = aza_put_format(&arena, "%s %llu", SOME_WORDS[by % 7], by);
    AzaStr id = aza_put_format(&arena, "spotify:track:%022d", n);
    SQL_RUN(db,
            "INSERT INTO tracks (id, source, title, artist, artist_id, album, album_id, added, k_title, k_artist, k_album) VALUES (?1, 1, ?2, ?3, ?4, ?5, ?6, 1, lower(?2), lower(?3), lower(?5))",
            v_str(id), v_str(title), v_str(artist), v_str(aza_put_format(&arena, "spotify:artist:%022llu", by)), v_str(album), v_str(aza_put_format(&arena, "spotify:album:%022llu", by)));
    SQL_RUN(db, "INSERT INTO list_songs VALUES (?1, ?2, ?3)", v_str(aza_put_format(&arena, "spotify:playlist:l%d", n / 200)), v_int(n % 200), v_str(id));
    if (n % 1024 == 0) aza_arena_free(&arena);
  }
  aza_arena_free(&arena);
  return aza_db_good(db);
}

static uint64_t nanoseconds(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

static int by_time(const void *a, const void *b) {
  return *(const uint64_t *)a < *(const uint64_t *)b ? -1 : 1;
}

typedef struct {
  Finding finding;
  uint64_t took;
} Keystroke;

// As a search does it: what's saved, then what the lists hold.
static bool type_key(AzaDb *db, void *context) {
  Keystroke *its = context;
  Finding *f = &its->finding;
  uint64_t since = nanoseconds();
  stream_db_search(db, &f->arena, f->query, STREAM_FIND_ALL, 40, &f->found);
  stream_held_search(f->held, db, &f->arena, f->query, STREAM_FIND_ALL, 0, 40, &f->found);
  its->took = nanoseconds() - since;
  return aza_db_good(db);
}

static void time_keystrokes(int songs) {
  static const char *const typed[] = {"kanye west runaway", "neon coast tunnel", "beyoncé", "the night 7", "dusk lumen 3", "a", "東京 k.one"};
  char path[32];
  AzaError error = {0};
  StreamLibrary *lib = new_library(path, &error);
  Filling filling = {.songs = songs};
  CHECK(stream_library_write(lib, fill_library, &filling));
  StreamHeld *held = stream_held_new();
  uint64_t since = nanoseconds();
  CHECK(stream_held_build(held, lib, NULL));
  double built = (double)(nanoseconds() - since) / 1e6;
  uint64_t times[512];
  size_t count = 0;
  for (int round = 0; round < 3; round++) {
    for (size_t i = 0; i < sizeof typed / sizeof *typed; i++) {
      for (size_t length = 1; length <= strlen(typed[i]) && count < 512; length++) {
        char query[64];
        snprintf(query, sizeof query, "%.*s", (int)length, typed[i]);
        if (!aza_is_utf8(aza_str(query))) continue;
        Keystroke key = {.finding = {.held = held, .query = query}};
        CHECK(stream_library_read(lib, type_key, &key));
        free(key.finding.found.items);
        aza_arena_free(&key.finding.arena);
        times[count++] = key.took;
      }
    }
  }
  qsort(times, count, sizeof *times, by_time);
  StreamHeldSize size = stream_held_size(held);
  CHECK_INT(size.songs, songs);
  printf("%d songs, %zu albums and artists: a keystroke %.2f ms, at worst %.2f ms (of %zu); made in %.0f ms; %.1f MB\n", songs, size.others, (double)times[count / 2] / 1e6,
         (double)times[count - 1] / 1e6, count, built, (double)size.bytes / 1e6);
  stream_held_free(held);
  stream_library_close(lib);
  aza_remove_tree(path);
}

static void every_keystroke(void) {
  time_keystrokes(4000);
  if (large()) time_keystrokes(100000);
}

#include "tests/aside.h"

int main(int count, char **words) {
  static const Aside ALL[] = {
      ASIDE(names),
      ASIDE(matching),
      ASIDE(ranking),
      ASIDE(spellings),
      ASIDE(lengths),
      ASIDE(nonsense),
      ASIDE(the_same_schema),
      ASIDE(a_library_of_the_rust),
      ASIDE(numbers_and_descriptions_read_well),
      ASIDE(a_disk_thats_unplugged_loses_nothing),
      ASIDE(pages_that_are_damaged),
      ASIDE(what_your_lists_hold_is_kept_up),
      ASIDE(an_album_only_a_song_mentions),
      ASIDE(what_is_new_by_those_you_follow),
      ASIDE(every_keystroke),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
