// What the core works out by itself, against the Rust's own answers (tests/core/vectors, written by oracle/app).
#include "tests/test.h"

#include "app/names.h"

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
    stream_blake3(aza_upto(text, (size_t)aza_json_int(aza_json_at(row, 0), 0)), hash);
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

int main(void) {
  RUN(names);
  RUN(matching);
  RUN(ranking);
  RUN(spellings);
  RUN(nonsense);
  return DONE();
}
