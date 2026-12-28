// The store of songs' words: what goes in comes out, whatever it is, and a line is found by what one remembers of it.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tests/test.h"
#include "verses/verses.h"

static const char *fresh(const char *name) {
  static char path[4][256];
  static int n;
  char *its = path[n++ % 4], tail[300];
  snprintf(its, 256, "/tmp/verses-%d-%s", getpid(), name);
  snprintf(tail, sizeof tail, "%s.new", its);
  unlink(its);
  unlink(tail);
  return its;
}
static void gone(const char *path) {
  char tail[300];
  snprintf(tail, sizeof tail, "%s.new", path);
  unlink(path);
  unlink(tail);
}

static bool same(const StreamLyrics *a, const StreamLyrics *b) {
  if (a->line_count != b->line_count || a->sync != b->sync || strcmp(a->source, b->source) != 0) return false;
  for (uint32_t i = 0; i < a->line_count; i++) {
    const StreamLyricLine *x = &a->lines[i], *y = &b->lines[i];
    if (x->start_ms != y->start_ms || strcmp(x->text, y->text) != 0 || x->word_count != y->word_count) return false;
    for (uint32_t k = 0; k < x->word_count; k++)
      if (x->words[k].start_ms != y->words[k].start_ms || strcmp(x->words[k].text, y->words[k].text) != 0) return false;
  }
  return true;
}

static StreamLyricWord timed[] = {{61200, "Timed "}, {61500, "word "}, {61900, "by "}, {62210, "word"}}, odd[] = {{70001, "x"}, {70400, " yz "}};
static StreamLyricLine every[] = {
    {0, "Hello, is it me you're looking for?", NULL, 0},
    {4230, "", NULL, 0},
    {9000, "HELLO (hello) — hello...  two  spaces ", NULL, 0},
    {12000, " a space before, iPhone, McDonald and mcdonald", NULL, 0},
    {15500, "don’t DON'T Don't dON't", NULL, 0},
    {18000, "Élan vital, ÉTÉ, été; Straße; İstanbul", NULL, 0},
    {21000, "沈むように溶けてゆくように", NULL, 0},
    {24000, "二人 だけの sky が広がる夜に", NULL, 0},
    {27000, "그대를 사랑하는 마음이", NULL, 0},
    {30000, "نسم علينا الهوا من مفرق الوادي", NULL, 0},
    {33000, "เพลงนี้มีชื่อยาวมาก", NULL, 0},
    {36000, "🔥 party 🇦🇺 mix 👩🏽‍🎤", NULL, 0},
    {39000, "Hello, is it me you're looking for?", NULL, 0},
    {42000, "HELLO (hello) — hello...  two  spaces ", NULL, 0},
    {-1, "not timed", NULL, 0},
    {41000, "goes back in time 1999's 3x 12:30", NULL, 0},
    {61200, "Timed word by word", timed, 4},
    {70001, "other words than its line", odd, 2},
};

static void all_of_it_comes_back(void) {
  const char *path = fresh("all");
  StreamLyrics song = {.state = STREAM_LYRICS_FOUND, .sync = STREAM_WORDS, .line_count = sizeof every / sizeof *every, .lines = every, .source = "LRCLIB"};
  StreamLyrics other = {.state = STREAM_LYRICS_FOUND, .sync = STREAM_UNSYNCED, .line_count = 1, .lines = every, .source = "some other place"}, empty = {.state = STREAM_LYRICS_FOUND, .source = "", .lines = every};
  Verses *v = verses_open(path);
  AzaStr a = AZA_STR("spotify:track:4uLU6hMCjMI75M1A2tKUQC"), b = AZA_STR("local:track:12"), c = AZA_STR("spotify:track:zzzzzzzzzzzzzzzzzzzzzz"), d = AZA_STR("soundcloud:track:99");
  for (int how = 0; how < 5; how++) {           // as it came, after a restart, packed, packed and restarted, and with another put in its place
    if (!how) {
      verses_put(v, a, &song, 0);
      verses_put(v, b, NULL, 1000 * 3600);
      verses_put(v, c, &other, 0);
      verses_put(v, d, &empty, 0);
    }
    if (how == 1 || how == 3) verses_close(v), v = verses_open(path);
    if (how == 2) verses_pack(v);
    if (how == 4) verses_put(v, a, &other, 0), verses_put(v, a, &song, 0);
    AzaArena arena = {0};
    StreamLyrics out;
    int64_t at = 0;
    CHECK(verses_get(v, a, &arena, &out, NULL) == VERSES_FOUND && same(&song, &out));
    CHECK(verses_get(v, b, &arena, &out, &at) == VERSES_NONE && at == 1000 * 3600);
    CHECK(verses_get(v, c, &arena, &out, NULL) == VERSES_FOUND && same(&other, &out));
    CHECK(verses_get(v, d, &arena, &out, NULL) == VERSES_FOUND && out.line_count == 0);
    CHECK(verses_get(v, AZA_STR("spotify:track:nobody"), &arena, &out, NULL) == VERSES_UNKNOWN);
    aza_arena_free(&arena);
  }
  verses_close(v);
  gone(path);
}

static const char *best(Verses *v, AzaArena *arena, const char *query, const char *song) {
  static Verse found[8];
  size_t n = verses_find(v, arena, query, found, 8);
  if (!n) return "nothing";
  for (uint32_t i = 0; i < found[0].song_count; i++)
    if (!song || strcmp(found[0].songs[i], song) == 0) return found[0].line;
  return n > 1 && strcmp(found[1].songs[0], song) == 0 ? found[1].line : found[0].songs[0];
}
static void a_line_is_found(void) {
  const char *path = fresh("find");
  Verses *v = verses_open(path);
  static StreamLyricLine one[] = {{1000, "The river ran beneath the paper moon", NULL, 0}, {5000, "And nobody remembered to come home", NULL, 0}, {9000, "The river ran beneath the paper moon", NULL, 0}},
                         two[] = {{0, "Home is a word that I borrowed from you", NULL, 0}, {3000, "You and I and the river again", NULL, 0}},
                         three[] = {{-1, "夜に駆ける二人の影が伸びて", NULL, 0}, {-1, "Señorita, bésame otra vez", NULL, 0}};
  verses_put(v, AZA_STR("local:track:1"), &(StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = STREAM_LINES, .line_count = 3, .lines = one, .source = ""}, 0);
  verses_put(v, AZA_STR("local:track:2"), &(StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = STREAM_LINES, .line_count = 2, .lines = two, .source = ""}, 0);
  verses_put(v, AZA_STR("local:track:3"), &(StreamLyrics){.state = STREAM_LYRICS_FOUND, .line_count = 2, .lines = three, .source = ""}, 0);
  verses_put(v, AZA_STR("local:track:4"), &(StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = STREAM_LINES, .line_count = 3, .lines = one, .source = ""}, 0);
  for (int packed = 0; packed < 2; packed++) {
    AzaArena arena = {0};
    if (packed) verses_pack(v);
    CHECK_STR(aza_str(best(v, &arena, "river ran beneath the paper moon", "local:track:1")), "The river ran beneath the paper moon");
    CHECK_STR(aza_str(best(v, &arena, "PAPER MO", "local:track:1")), "The river ran beneath the paper moon");
    CHECK_STR(aza_str(best(v, &arena, "river beneeth paper moon", "local:track:1")), "The river ran beneath the paper moon");
    CHECK_STR(aza_str(best(v, &arena, "paper moon and nobody remembered", "local:track:1")), "And nobody remembered to come home");
    CHECK_STR(aza_str(best(v, &arena, "a word I borrowed", "local:track:2")), "Home is a word that I borrowed from you");
    CHECK_STR(aza_str(best(v, &arena, "besame otra", "local:track:3")), "Señorita, bésame otra vez");
    CHECK_STR(aza_str(best(v, &arena, "二人の影", "local:track:3")), "夜に駆ける二人の影が伸びて");
    CHECK_STR(aza_str(best(v, &arena, "umbrella telephone", NULL)), "nothing");
    CHECK_STR(aza_str(best(v, &arena, "", NULL)), "nothing");
    Verse found[4];
    CHECK_INT(verses_find(v, &arena, "nobody remembered", found, 4), packed ? 1 : 2);
    if (packed) CHECK_INT(found[0].song_count, 2);   // the same words, once
    CHECK_INT(found[0].start_ms, 5000);
    CHECK(found[0].mark_count == 1 && strncmp(found[0].line + found[0].marks[0][0], "nobody remembered", found[0].marks[0][1] - found[0].marks[0][0]) == 0);
    aza_arena_free(&arena);
  }
  CHECK_INT(verses_size(v).texts, 3);
  verses_close(v);
  gone(path);
}

static uint32_t dice = 7;
static uint32_t roll(uint32_t n) {
  dice = dice * 1664525 + 1013904223;
  return (dice >> 8) % n;
}
static void made_up_songs_come_back(void) {
  static const char *const bits[] = {"love", "Love", "LOVE", " ", " ", " ", ", ", "the", "é", "’", "'", "夜", "ก", "-", "9", "\t", "(", "rAnDoM", "ǅ", "a"};
  const char *path = fresh("made-up");
  Verses *v = verses_open(path);
  enum { SONGS = 1200 };
  static StreamLyrics all[SONGS];
  AzaArena arena = {0};
  for (int i = 0; i < SONGS; i++) {
    uint32_t n = roll(30);
    StreamLyricLine *lines = AZA_PUTS(&arena, StreamLyricLine, n + 1);
    for (uint32_t k = 0; k < n; k++) {
      AzaBuf line = {0};
      if (k && roll(3) == 0) aza_add_text(&line, lines[roll(k)].text);
      else for (uint32_t b = roll(20); b--;) aza_add_text(&line, roll(200) ? bits[roll(sizeof bits / sizeof *bits)] : "unheardof");
      lines[k] = (StreamLyricLine){.start_ms = roll(9) ? (int64_t)roll(300000) * (i % 2 ? 1 : 10) : -1, .text = line.length ? aza_put_text(&arena, aza_all(&line)) : ""};
      aza_free(&line);
    }
    all[i] = (StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = STREAM_LINES, .line_count = n, .lines = lines, .source = "Spotify"};
    char name[32];
    snprintf(name, sizeof name, "local:track:%d", i);
    verses_put(v, aza_str(name), &all[i], 0);
    if (i == 900) verses_close(v), v = verses_open(path);
  }
  int wrong = 0;
  for (int i = 0; i < SONGS; i++) {
    char name[32];
    AzaArena its = {0};
    StreamLyrics out;
    snprintf(name, sizeof name, "local:track:%d", i);
    bool bad = verses_get(v, aza_str(name), &its, &out, NULL) != VERSES_FOUND || !same(&all[i], &out);
    if (bad && !wrong)
      for (uint32_t k = 0; k < out.line_count && k < all[i].line_count; k++)
        if (strcmp(out.lines[k].text, all[i].lines[k].text) || out.lines[k].start_ms != all[i].lines[k].start_ms) {
          fprintf(stderr, "  %s, line %u: [%s] %lld, not [%s] %lld\n", name, k, out.lines[k].text, out.lines[k].start_ms, all[i].lines[k].text, all[i].lines[k].start_ms);
          break;
        }
    wrong += bad;
    Verse found[4];
    if (i % 40 == 0 && all[i].line_count) verses_find(v, &its, all[i].lines[0].text, found, 4);
    aza_arena_free(&its);
  }
  CHECK_INT(wrong, 0);
  verses_close(v);
  // Cut short anywhere, it opens, with what is whole.
  char tail[300];
  snprintf(tail, sizeof tail, "%s.new", path);
  for (int i = 0; i < 24; i++) {
    const char *file = i % 2 ? path : tail;
    int64_t size = aza_file_size(file);
    if (size > 0) truncate(file, (off_t)roll((uint32_t)size));
    v = verses_open(path);
    verses_put(v, AZA_STR("local:track:1"), &all[1], 0);
    StreamLyrics out;
    AzaArena its = {0};
    CHECK(verses_get(v, AZA_STR("local:track:1"), &its, &out, NULL) == VERSES_FOUND && same(&all[1], &out));
    aza_arena_free(&its);
    if (i % 5 == 0) verses_pack(v);
    verses_close(v);
  }
  aza_arena_free(&arena);
  gone(path);
}

int main(void) {
  all_of_it_comes_back();
  a_line_is_found();
  made_up_songs_come_back();
  return DONE();
}
