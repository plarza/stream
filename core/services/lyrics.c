#include "inside.h"

#include <math.h>

typedef AZA_LIST(StreamLyricWord) Words;
typedef AZA_LIST(StreamLyricLine) Lines;

// ---- LRC ------------------------------------------------------------------------------------------------------------------------

// A number as Rust reads one, where C's would take more: no hexadecimal, no payload in a NaN.
static bool read_seconds(AzaStr text, double *seconds) {
  char plain[64];
  if (text.length >= sizeof plain) return false;
  for (size_t i = 0; i < text.length; i++) {
    char c = text.at[i];
    if (c == 'x' || c == 'X' || c == '(' || c == 0) return false;
    plain[i] = c == ':' ? '.' : c;
  }
  return aza_double(aza_bytes(plain, text.length), seconds);
}

// "mm:ss.xx"
static bool read_stamp(AzaStr tag, uint32_t *ms) {
  AzaStr rest = tag;
  AzaStr minutes = aza_trim(aza_split(&rest, AZA_STR(":")));
  uint64_t m;
  double s;
  if (!rest.at) return false;
  if (minutes.length && minutes.at[0] == '+') minutes = aza_from(minutes, 1);
  if (!aza_uint(minutes, &m) || m > UINT32_MAX || !read_seconds(aza_trim(rest), &s)) return false;
  s = round(s * 1000);
  uint32_t whole = !(s > 0) ? 0 : s >= UINT32_MAX ? UINT32_MAX : (uint32_t)s;
  *ms = (uint32_t)m * 60000 + whole;
  return true;
}

static size_t next_bracket(AzaStr text, size_t from) {
  while (from < text.length && text.at[from] != '<') from++;
  return from;
}

// The words of a line, each with its time before it: `<mm:ss.xx>word`. Answers the line without the times.
static const char *read_words(AzaArena *arena, AzaStr text, StreamLyricLine *line) {
  if (aza_find(text, AZA_STR("<")) < 0) return aza_put_text(arena, text);
  AzaBuf plain = {0};
  AZA_LIST(AzaBuf) texts = {0};
  Words words = {0};
  bool timed = false;
  uint32_t at = 0;
  while (text.length) {
    if (text.at[0] == '<') {
      AzaStr after = aza_from(text, 1);
      AzaStr stamp = aza_split(&after, AZA_STR(">"));
      if (after.at && read_stamp(stamp, &at)) {
        timed = true;
        text = after;
        continue;
      }
    }
    AzaStr piece = aza_upto(text, next_bracket(text, 1));
    aza_add(&plain, piece);
    if (timed && aza_trim(piece).length) {
      AzaBuf word = {0};
      aza_add(&word, piece);
      AZA_PUSH(&texts, word);
      AZA_PUSH(&words, ((StreamLyricWord){.start_ms = at}));
    } else if (!timed && texts.count) {
      aza_add(&texts.items[texts.count - 1], piece);
    }
    timed = false;
    text = aza_from(text, piece.length);
  }
  for (size_t i = 0; i < words.count; i++) {
    words.items[i].text = aza_put_text(arena, aza_all(&texts.items[i]));
    aza_free(&texts.items[i]);
  }
  free(texts.items);
  STREAM_KEEP(arena, &words);
  line->words = words.count ? words.items : NULL;
  line->word_count = (uint32_t)words.count;
  const char *all = aza_put_text(arena, aza_trim(aza_all(&plain)));
  aza_free(&plain);
  return all;
}

// The times a line begins with. False for one that says something of the song, such as [ar:…].
static bool read_stamps(AzaStr *line, uint32_t **stamps, size_t *count) {
  AZA_LIST(uint32_t) all = {0};
  bool lyric = true;
  while (line->length && line->at[0] == '[') {
    AzaStr after = aza_from(*line, 1);
    AzaStr tag = aza_split(&after, AZA_STR("]"));
    uint32_t ms;
    if (!after.at) break;
    if (!read_stamp(tag, &ms)) {
      lyric = all.count;
      break;
    }
    AZA_PUSH(&all, ms);
    *line = after;
  }
  *stamps = all.items;
  *count = all.count;
  return lyric;
}

static int by_time(const void *a, const void *b) {
  int64_t x = ((const StreamLyricLine *)a)->start_ms;
  int64_t y = ((const StreamLyricLine *)b)->start_ms;
  return (x > y) - (x < y);
}

static bool put_lyrics(AzaArena *arena, Lines *lines, StreamLyricSync sync, const char *source, StreamLyrics *lyrics) {
  STREAM_KEEP(arena, lines);
  *lyrics = (StreamLyrics){
      .state = STREAM_LYRICS_FOUND,
      .sync = sync,
      .lines = lines->count ? lines->items : NULL,
      .line_count = (uint32_t)lines->count,
      .source = aza_put_text(arena, aza_str(source)),
  };
  return true;
}

static bool any_words(const Lines *lines) {
  for (size_t i = 0; i < lines->count; i++) {
    if (lines->items[i].word_count) return true;
  }
  return false;
}

bool stream_parse_lrc(AzaArena *arena, AzaStr text, const char *source, StreamLyrics *lyrics) {
  Lines timed = {0};
  Lines plain = {0};
  while (text.length) {
    AzaStr rest = aza_trim(aza_split(&text, AZA_STR("\n")));
    uint32_t *stamps;
    size_t count;
    bool lyric = read_stamps(&rest, &stamps, &count);
    StreamLyricLine line = {.start_ms = -1, .text = ""};
    if (lyric) line.text = read_words(arena, aza_trim(rest), &line);
    for (size_t i = 0; i < count; i++) {
      line.start_ms = stamps[i];
      AZA_PUSH(&timed, line);
    }
    if (!count && line.text[0]) AZA_PUSH(&plain, ((StreamLyricLine){.start_ms = -1, .text = line.text}));
    free(stamps);
  }
  if (!timed.count) {
    free(timed.items);
    if (plain.count) return put_lyrics(arena, &plain, STREAM_UNSYNCED, source, lyrics);
    free(plain.items);
    return false;
  }
  free(plain.items);
  mergesort(timed.items, timed.count, sizeof *timed.items, by_time);
  // Lines without words are where only instruments play; not at the start.
  size_t empty = 0;
  while (empty < timed.count && !timed.items[empty].text[0]) empty++;
  timed.count -= empty;
  memmove(timed.items, timed.items + empty, timed.count * sizeof *timed.items);
  return put_lyrics(arena, &timed, any_words(&timed) ? STREAM_WORDS : STREAM_LINES, source, lyrics);
}

// ---- Spotify's --------------------------------------------------------------------------------------------------------------------

// A number, or one in a text.
static bool read_ms(const AzaJson *v, uint32_t *ms) {
  uint64_t n;
  AzaStr text = aza_json_str(v);
  if (text.length && text.at[0] == '+') text = aza_from(text, 1);
  if (aza_uint(text, &n) && n <= UINT32_MAX) {
    *ms = (uint32_t)n;
    return true;
  }
  if (!aza_json_is(v, AZA_NUMBER) || !aza_uint(v->text, &n)) return false;
  *ms = (uint32_t)n;
  return true;
}

static void read_syllables(AzaArena *arena, const AzaJson *list, StreamLyricLine *line) {
  if (!aza_json_is(list, AZA_LISTED) || !list->count) return;
  StreamLyricWord *words = AZA_PUTS(arena, StreamLyricWord, list->count);
  AZA_EACH(v, list) {
    StreamLyricWord word = {.text = stream_json_maybe(arena, aza_json_get(v, "chars"))};
    if (word.text && read_ms(aza_json_get(v, "startTimeMs"), &word.start_ms)) words[line->word_count++] = word;
  }
  line->words = line->word_count ? words : NULL;
}

bool stream_lyrics_of_spotify(AzaArena *arena, const AzaJson *v, StreamLyrics *lyrics) {
  const AzaJson *its = aza_json_get(v, "lyrics");
  const AzaJson *list = aza_json_get(its, "lines");
  AzaStr sync = aza_json_str(aza_json_get(its, "syncType"));
  bool synced = aza_same(sync, AZA_STR("LINE_SYNCED")) || aza_same(sync, AZA_STR("SYLLABLE_SYNCED"));
  if (!aza_json_is(list, AZA_LISTED)) return false;
  Lines lines = {0};
  bool all_timed = true;
  AZA_EACH(one, list) {
    AzaStr text = aza_trim(aza_json_str(aza_json_get(one, "words")));
    if (!text.length || aza_same(text, AZA_STR("♪"))) continue;
    StreamLyricLine line = {.start_ms = -1, .text = aza_put_text(arena, text)};
    uint32_t ms;
    if (synced && read_ms(aza_json_get(one, "startTimeMs"), &ms)) line.start_ms = ms;
    else all_timed = false;
    read_syllables(arena, aza_json_get(one, "syllables"), &line);
    AZA_PUSH(&lines, line);
  }
  if (!lines.count) return false;
  return put_lyrics(arena, &lines, any_words(&lines) ? STREAM_WORDS : all_timed ? STREAM_LINES : STREAM_UNSYNCED, "Spotify", lyrics);
}

// ---- LRCLIB's -----------------------------------------------------------------------------------------------------------------------

static bool ask(AzaHttp *http, AzaArena *arena, const char *address, const char *path, const AzaBuf *query, AzaAnswer *answer, AzaCancel *cancel, AzaError *error) {
  AzaStr url = aza_put_format(arena, "%s/%s?%s", address ? address : "https://lrclib.net/api", path, query->at);
  AzaAsk asking = {.url = url.at, .quiet_ms = 8000, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  return aza_http(http, &asking, answer, error);
}

static double seconds_off(const AzaJson *v, uint32_t ms) {
  return fabs(aza_json_number(aza_json_get(v, "duration"), 0) - ms / 1000.0);
}

// Of those as long as the song, the nearest, and rather one with times.
static const AzaJson *closest(const AzaJson *all, uint32_t ms) {
  const AzaJson *best = NULL;
  bool best_synced = false;
  AZA_EACH(v, all) {
    double off = seconds_off(v, ms);
    bool synced = aza_json_is(aza_json_get(v, "syncedLyrics"), AZA_STRING);
    if (off >= 15) continue;
    bool better = !best || (synced != best_synced ? synced : off < seconds_off(best, ms));
    if (!better) continue;
    best = v;
    best_synced = synced;
  }
  return best;
}

static bool search(AzaHttp *http, const char *address, AzaArena *arena, const AzaBuf *query, uint32_t ms, const AzaJson **v, AzaCancel *cancel, AzaError *error) {
  AzaAnswer answer;
  bool good = ask(http, arena, address, "search", query, &answer, cancel, error);
  if (good && (answer.status < 200 || answer.status > 299)) {
    if (error && error->problem == AZA_OK) error->status = answer.status;
    good = aza_fail(error, AZA_REFUSED, "the server answered %d", answer.status);
  }
  const AzaJson *all = good ? aza_json_read(arena, aza_all(&answer.body), error) : NULL;
  aza_answer_free(&answer);
  if (!all) return false;
  if (all->kind != AZA_LISTED) return aza_fail(error, AZA_MALFORMED, "not a list of lyrics");
  *v = closest(all, ms);
  return true;
}

static bool lyrics_in(AzaArena *arena, const AzaJson *v, const char *key, StreamLyrics *lyrics) {
  AzaStr text = aza_json_str(aza_json_get(v, key));
  return text.length && stream_parse_lrc(arena, text, "LRCLIB", lyrics);
}

bool stream_lrclib(AzaHttp *http, const char *address, AzaArena *arena, const char *artist, const char *title, const char *album, uint32_t ms, StreamLyrics *lyrics, bool *found,
                   AzaCancel *cancel, AzaError *error) {
  *found = false;
  AzaBuf exact = {0};
  AzaBuf near = {0};
  aza_add_pair(&near, "artist_name", aza_str(artist));
  aza_add_pair(&near, "track_name", aza_str(title));
  aza_add(&exact, aza_all(&near));
  aza_add_pair(&exact, "album_name", aza_str(album));
  aza_add_pair(&exact, "duration", aza_put_format(arena, "%u", ms / 1000));
  AzaAnswer answer;
  const AzaJson *v = NULL;
  bool good = ask(http, arena, address, "get", &exact, &answer, cancel, error);
  bool there = good && answer.status >= 200 && answer.status < 300;
  if (there) {
    v = aza_json_read(arena, aza_all(&answer.body), error);
    good = v;
  }
  aza_answer_free(&answer);
  if (good && !there) good = search(http, address, arena, &near, ms, &v, cancel, error);
  aza_free(&exact);
  aza_free(&near);
  if (good) *found = lyrics_in(arena, v, "syncedLyrics", lyrics) || lyrics_in(arena, v, "plainLyrics", lyrics);
  return good;
}

// Words with their times before lines with theirs before text alone; of two alike, the later.
const StreamLyrics *stream_best_lyrics(const StreamLyrics *const *candidates, size_t count) {
  const StreamLyrics *best = NULL;
  for (size_t i = 0; i < count; i++) {
    if (candidates[i] && (!best || candidates[i]->sync >= best->sync)) best = candidates[i];
  }
  return best;
}
