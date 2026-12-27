// What the core works out by itself, against the Rust's own answers (tests/core/vectors, written by oracle/app).
#include "tests/test.h"

#include <unistd.h>

#include "app/lists.h"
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

int main(void) {
  RUN(names);
  RUN(matching);
  RUN(ranking);
  RUN(spellings);
  RUN(lengths);
  RUN(nonsense);
  RUN(the_same_schema);
  RUN(a_library_of_the_rust);
  return DONE();
}
