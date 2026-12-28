// What files say of themselves. What's right was asked of the Rust: tests/sound/tagged.txt.
#include "tests/test.h"

#include <math.h>

#include "sound/inside.h"

typedef struct {
  StreamBytes bytes;
  AzaStr all;
  size_t at;
} Memory;

static ptrdiff_t memory_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  (void)error;
  Memory *memory = (Memory *)bytes;
  size_t left = memory->at < memory->all.length ? memory->all.length - memory->at : 0;
  if (length > left) length = left;
  memcpy(out, memory->all.at + (length ? memory->at : 0), length);
  memory->at += length;
  return (ptrdiff_t)length;
}

static bool memory_seek(StreamBytes *bytes, uint64_t to) {
  ((Memory *)bytes)->at = to < SIZE_MAX ? (size_t)to : SIZE_MAX;
  return true;
}

static uint64_t memory_length(StreamBytes *bytes) {
  return ((Memory *)bytes)->all.length;
}

static void memory_close(StreamBytes *bytes) {
  free(bytes);
}

static StreamBytes *in_memory(AzaStr all) {
  Memory *memory = AZA_NEW(Memory);
  *memory = (Memory){.bytes = {memory_read, memory_seek, memory_length, memory_close, NULL}, .all = all};
  return &memory->bytes;
}

static AzaBuf list;  // tagged.txt

typedef struct {
  char name[64];
  char path[256];
  const AzaJson *json;
} Line;

static bool next_line(AzaStr *rest, AzaArena *arena, Line *line) {
  AzaStr text = aza_split(rest, AZA_STR("\n"));
  if (text.length == 0) return false;
  AzaStr name = aza_split(&text, AZA_STR(" "));
  snprintf(line->name, sizeof line->name, "%.*s", AZA_ARG(name));
  snprintf(line->path, sizeof line->path, "tests/sound/tagged/%s", line->name);
  line->json = aza_json_read(arena, text, NULL);
  return line->json;
}

// The folder's walk puts these where a tag says nothing.
static void check_text(const Line *line, const char *key, const char *got, const char *otherwise) {
  AzaStr want = aza_json_str(aza_json_get(line->json, key));
  bool same = aza_same(want, aza_str(got)) || (!*got && aza_same(want, aza_str(otherwise)));
  CHECK(same);
  if (!same) fprintf(stderr, "  %s: %s is \"%s\", not \"%.*s\"\n", line->name, key, got, AZA_ARG(want));
}

static void check_number(const Line *line, const char *key, double got, double none) {
  double want = aza_json_number(aza_json_get(line->json, key), none);
  bool same = (isnan(want) && isnan(got)) || fabs(want - got) < 1e-5;
  CHECK(same);
  if (!same) fprintf(stderr, "  %s: %s is %g, not %g\n", line->name, key, got, want);
}

static void check_file(const Line *line) {
  AzaArena arena = {0};
  AzaError error = {0};
  StreamTags tags;
  CHECK(stream_read_tags(line->path, &arena, &tags, &error));
  char stem[64];
  strlcpy(stem, line->name, sizeof stem);
  *strrchr(stem, '.') = 0;
  check_text(line, "title", tags.title, stem);
  check_text(line, "artist", tags.artist, "Unknown Artist");
  check_text(line, "album_artist", tags.album_artist, "");
  check_text(line, "album", tags.album, "Unknown Album");
  check_text(line, "quality", tags.quality, "");
  check_number(line, "track", tags.track_number, 0);
  check_number(line, "disc", tags.disc_number, 0);
  check_number(line, "year", tags.year, 0);
  check_number(line, "ms", tags.duration_ms, 0);
  check_number(line, "gain", tags.gain, NAN);
  check_number(line, "peak", tags.peak, NAN);
  check_number(line, "cover", (double)tags.cover.length, 0);
  aza_arena_free(&arena);
}

static void every_kind_of_tag_says_what_it_said(void) {
  AzaArena arena = {0};
  AzaStr rest = aza_all(&list);
  Line line;
  int count = 0;
  while (next_line(&rest, &arena, &line)) {
    count++;
    if (!aza_json_is_null(line.json)) check_file(&line);
  }
  CHECK_INT(count, 52);
  aza_arena_free(&arena);
}

// What the Rust makes nothing of.
static void more_than_it_said(void) {
  AzaArena arena = {0};
  StreamTags tags;
  CHECK(stream_read_tags("tests/sound/tagged/flac.oga", &arena, &tags, NULL));
  CHECK_STR(aza_str(tags.quality), "FLAC 16/44.1");
  CHECK_INT(tags.duration_ms, 200);
  CHECK(stream_read_tags("tests/sound/tagged/v.ogg", &arena, &tags, NULL));
  CHECK_STR(tags.lyrics, "[00:01.00]hi");
  CHECK(stream_read_tags("tests/sound/tagged/id3v24_e2.mp3", &arena, &tags, NULL));
  CHECK_STR(tags.lyrics, "La la\nlö");
  CHECK(tags.cover.length > 4 && memcmp(tags.cover.at, "\xff\xd8\xff\xe0", 4) == 0);
  AzaError error = {0};
  CHECK(!stream_read_tags("tests/sound/tagged/nowhere.mp3", &arena, &tags, &error));
  CHECK_INT(error.problem, AZA_MISSING);
  aza_arena_free(&arena);
}

static uint64_t seed = 0x9e3779b97f4a7c15;

static uint64_t some(uint64_t end) {
  seed ^= seed << 13;
  seed ^= seed >> 7;
  seed ^= seed << 17;
  return seed % end;
}

static void read_damaged(AzaStr file, const char *path) {
  AzaArena arena = {0};
  StreamTags tags = {0};
  read_tags(in_memory(file), path, &arena, &tags, NULL);
  aza_arena_free(&arena);
}

static void no_tag_makes_it_crash(void) {
  AzaArena arena = {0};
  AzaStr rest = aza_all(&list);
  Line line;
  while (next_line(&rest, &arena, &line)) {
    AzaBuf file = {0};
    AzaBuf bad = {0};
    CHECK(aza_read_file(&file, line.path, NULL));
    for (int i = 0; i < 64; i++) {
      aza_clear(&bad);
      aza_add(&bad, aza_all(&file));
      for (uint64_t n = some(24) + 1; n-- > 0;) bad.at[some(2) ? some(bad.length) : some(bad.length < 1024 ? bad.length : 1024)] = (char)(some(3) ? some(256) : 0xff);
      if (some(4) == 0) bad.length = some(bad.length) + 1;
      read_damaged(aza_all(&bad), line.path);
    }
    aza_free(&file);
    aza_free(&bad);
  }
  aza_arena_free(&arena);
  for (int i = 0; i < 1024; i++) {
    static const char *const ENDINGS[] = {"a.mp3", "a.flac", "a.ogg", "a.m4a", "a.wav", "a.aiff", "a.aac", "a"};
    char noise[512];
    size_t length = some(sizeof noise);
    for (size_t k = 0; k < length; k++) noise[k] = (char)some(256);
    read_damaged(aza_bytes(noise, length), ENDINGS[some(8)]);
  }
}

#include "tests/aside.h"

int main(int count, char **words) {
  CHECK(aza_read_file(&list, "tests/sound/tagged.txt", NULL));
  static const Aside ALL[] = {
      ASIDE(every_kind_of_tag_says_what_it_said),
      ASIDE(more_than_it_said),
      ASIDE(no_tag_makes_it_crash),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
