// A song's words: from Spotify, the file's own tags or the .lrc beside it, and LRCLIB, the best timed first. What was
// found, or that nothing was, is kept in a file for each song.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#include "crypto/blake3.h"

enum {
  SONGS = 64,            // those lately asked about
  WEEK_S = 7 * 86400,    // lyrics that weren't there are looked for again after that
  AGAIN_MS = 4096,       // and those nobody could be asked for
};
static const char LRCLIB[] = "https://lrclib.net/api";

typedef struct {
  StreamId id;
  const StreamLyrics *lyrics;  // held
  uint64_t unsure;             // when nobody could be asked, in ticks; or 0
} Sung;

struct StreamSinging {
  pthread_mutex_t lock;
  AZA_LIST(Sung) songs;        // the last asked about last
  const StreamLyrics *looking;
  const StreamLyrics *none;
  _Atomic uint64_t generation;
};

uint64_t stream_lyrics_generation(const StreamSinging *singing) {
  return atomic_load(&singing->generation);
}

static const StreamLyrics *in_state(StreamLyricState state) {
  StreamLyrics *lyrics = aza_snap_new(sizeof *lyrics, NULL);
  *lyrics = (StreamLyrics){.state = state, .source = ""};
  return lyrics;
}

StreamSinging *stream_singing_new(void) {
  StreamSinging *singing = AZA_NEW(StreamSinging);
  pthread_mutex_init(&singing->lock, NULL);
  singing->looking = in_state(STREAM_LYRICS_LOOKING);
  singing->none = in_state(STREAM_LYRICS_NONE);
  return singing;
}

void stream_singing_free(StreamSinging *singing) {
  for (size_t i = 0; i < singing->songs.count; i++) aza_snap_drop(singing->songs.items[i].lyrics);
  aza_snap_drop(singing->looking);
  aza_snap_drop(singing->none);
  free(singing->songs.items);
  pthread_mutex_destroy(&singing->lock);
  free(singing);
}

// ---- on the disk ----------------------------------------------------------------------------------

static AzaStr cache_path(StreamCore *core, AzaArena *arena, StreamId id) {
  uint8_t hash[32];
  AzaBuf hex = {0};
  aza_blake3(stream_str(id), hash);
  aza_add_hex(&hex, aza_bytes(hash, 32));
  AzaStr path = aza_put_format(arena, "%s/%s.json", core->lyrics, hex.at);
  aza_free(&hex);
  return path;
}

// {"sync": 0 to 2, "source": …, "lines": [[start or null, text, [[start, text], …]], …]}
static bool read_lines(AzaArena *arena, const AzaJson *json, StreamLyrics *lyrics) {
  const AzaJson *lines = aza_json_get(json, "lines");
  int64_t sync = aza_json_int(aza_json_get(json, "sync"), 0);
  AzaStr source = aza_json_str(aza_json_get(json, "source"));
  if (!aza_json_is(lines, AZA_LISTED) || !source.at) return false;
  StreamLyricLine *all = AZA_PUTS(arena, StreamLyricLine, lines->count + 1);
  *lyrics = (StreamLyrics){.state = STREAM_LYRICS_FOUND, .sync = sync == 2 ? STREAM_WORDS : sync == 1 ? STREAM_LINES : STREAM_UNSYNCED, .lines = all, .source = source.at};
  AZA_EACH(one, lines) {
    StreamLyricLine *line = &all[lyrics->line_count++];
    AzaStr text = aza_json_str(aza_json_at(one, 1));
    const AzaJson *words = aza_json_at(one, 2);
    line->start_ms = aza_json_int(aza_json_at(one, 0), -1);
    line->text = text.at ? text.at : "";
    if (!aza_json_is(words, AZA_LISTED) || !words->count) continue;
    StreamLyricWord *kept = AZA_PUTS(arena, StreamLyricWord, words->count);
    AZA_EACH(word, words) {
      AzaStr sung = aza_json_str(aza_json_at(word, 1));
      kept[line->word_count].start_ms = (uint32_t)aza_json_int(aza_json_at(word, 0), 0);
      kept[line->word_count++].text = sung.at ? sung.at : "";
    }
    line->words = kept;
  }
  return true;
}

// Whether it's known; `lyrics` in STREAM_LYRICS_NONE when that's what is known.
static bool read_cache(AzaArena *arena, const char *path, StreamLyrics *lyrics) {
  AzaBuf text = {0};
  struct stat its;
  bool known = stat(path, &its) == 0 && aza_read_file(&text, path, NULL);
  if (known && aza_same(aza_all(&text), AZA_STR("null"))) {
    *lyrics = (StreamLyrics){.state = STREAM_LYRICS_NONE, .source = ""};
    known = stream_now() - its.st_mtimespec.tv_sec < WEEK_S;
  } else if (known) {
    known = read_lines(arena, aza_json_read(arena, aza_all(&text), NULL), lyrics);
  }
  aza_free(&text);
  return known;
}

static void write_cache(const char *path, const StreamLyrics *lyrics) {
  AzaBuf text = {0};
  AzaJsonOut out = {.buf = &text};
  if (!lyrics) {
    aza_json_put_null(&out);
  } else {
    aza_json_open(&out);
    aza_json_key(&out, "sync");
    aza_json_put_int(&out, lyrics->sync);
    aza_json_key(&out, "source");
    aza_json_put_text(&out, lyrics->source);
    aza_json_key(&out, "lines");
    aza_json_open_list(&out);
    for (uint32_t i = 0; i < lyrics->line_count; i++) {
      const StreamLyricLine *line = &lyrics->lines[i];
      aza_json_open_list(&out);
      if (line->start_ms < 0) aza_json_put_null(&out);
      else aza_json_put_int(&out, line->start_ms);
      aza_json_put_text(&out, line->text);
      aza_json_open_list(&out);
      for (uint32_t k = 0; k < line->word_count; k++) {
        aza_json_open_list(&out);
        aza_json_put_uint(&out, line->words[k].start_ms);
        aza_json_put_text(&out, line->words[k].text);
        aza_json_close_list(&out);
      }
      aza_json_close_list(&out);
      aza_json_close_list(&out);
    }
    aza_json_close_list(&out);
    aza_json_close(&out);
  }
  aza_write_file(path, aza_all(&text), NULL);
  aza_free(&text);
}

// ---- looking --------------------------------------------------------------------------------------

// In a local file's tags, or in a .lrc next to it.
static bool in_file(AzaArena *arena, const char *path, StreamLyrics *lyrics) {
  StreamTags tags;
  if (stream_read_tags(path, arena, &tags, NULL) && tags.lyrics.length && stream_parse_lrc(arena, tags.lyrics, "Embedded", lyrics)) return true;
  const char *dot = strrchr(path, '.');
  const char *slash = strrchr(path, '/');
  size_t stem = dot && dot > slash + 1 ? (size_t)(dot - path) : strlen(path);
  AzaBuf text = {0};
  bool good = aza_read_file(&text, aza_put_format(arena, "%.*s.lrc", (int)stem, path).at, NULL) && aza_is_utf8(aza_all(&text)) &&
              stream_parse_lrc(arena, aza_put_str(arena, aza_all(&text)), "LRC file", lyrics);
  aza_free(&text);
  return good;
}

typedef struct {
  StreamCore *core;
  const StreamTrack *track;
  AzaCancel *cancel;
  StreamSession *session;
  AzaArena arena;
  StreamLyrics lyrics;
  bool found;
  bool sure;  // it was asked, and answered
} Asking;

static void ask_session(void *context) {
  Asking *its = context;
  const AzaJson *v = its->session->lyrics(its->session, &its->arena, its->track->id, its->cancel, NULL);
  its->found = v && stream_lyrics_of_spotify(&its->arena, v, &its->lyrics);
}

static void ask_lrclib(void *context) {
  Asking *its = context;
  const char *address = stream_instead(its->core, "lyrics");
  const StreamTrack *t = its->track;
  AzaError error = {0};
  its->sure = stream_lrclib(its->core->http, address ? address : LRCLIB, &its->arena, t->artist, t->title, t->album, t->duration_ms, &its->lyrics, &its->found, its->cancel, &error);
}

static const StreamLyrics *as_snapshot(const StreamLyrics *lyrics) {
  AzaArena *arena;
  StreamLyrics *copy = aza_snap_with_arena(sizeof *copy, &arena);
  StreamLyricLine *lines = AZA_PUTS(arena, StreamLyricLine, lyrics->line_count + 1);
  *copy = *lyrics;
  copy->state = STREAM_LYRICS_FOUND;
  copy->source = aza_put_text(arena, aza_str(lyrics->source));
  copy->lines = lines;
  for (uint32_t i = 0; i < lyrics->line_count; i++) {
    const StreamLyricLine *line = &lyrics->lines[i];
    lines[i] = *line;
    lines[i].text = aza_put_text(arena, aza_str(line->text));
    if (!line->word_count) continue;
    StreamLyricWord *words = AZA_PUTS(arena, StreamLyricWord, line->word_count);
    for (uint32_t k = 0; k < line->word_count; k++) words[k] = (StreamLyricWord){.start_ms = line->words[k].start_ms, .text = aza_put_text(arena, aza_str(line->words[k].text))};
    lines[i].words = words;
  }
  return copy;
}

// NULL where there are none; `sure` when that's worth remembering.
static const StreamLyrics *find(StreamCore *core, AzaArena *arena, const StreamTrack *track, AzaCancel *cancel, bool *sure) {
  const char *path = cache_path(core, arena, track->id).at;
  StreamLyrics cached;
  *sure = true;
  if (read_cache(arena, path, &cached)) return cached.state == STREAM_LYRICS_FOUND ? as_snapshot(&cached) : NULL;
  StreamLyrics own;
  bool has_own = false;
  if (track->source == STREAM_LOCAL) {
    StreamWhere where = stream_library_where(core->lib, arena, track->id);
    char *kept = where.path ? NULL : stream_kept_path(core, where.kept);
    const char *file = where.path ? where.path : kept;
    has_own = file && in_file(arena, file, &own);
    free(kept);
  }
  // Nothing beats words timed in the file itself.
  if (has_own && own.sync == STREAM_WORDS) {
    write_cache(path, &own);
    return as_snapshot(&own);
  }
  Asking lrclib = {.core = core, .track = track, .cancel = cancel};
  Asking spotify = {.core = core, .track = track, .cancel = cancel, .session = track->source == STREAM_SPOTIFY ? stream_session_held(core) : NULL};
  if (spotify.session) aza_together(core->pool, (AzaWork[]){ask_session, ask_lrclib}, (void *[]){&spotify, &lrclib}, 2);
  else ask_lrclib(&lrclib);
  if (spotify.session) spotify.session->drop(spotify.session);
  const StreamLyrics *best = stream_best_lyrics((const StreamLyrics *[]){spotify.found ? &spotify.lyrics : NULL, has_own ? &own : NULL, lrclib.sure && lrclib.found ? &lrclib.lyrics : NULL}, 3);
  // "None" is only worth remembering when LRCLIB said so.
  *sure = lrclib.sure || best;
  if (*sure) write_cache(path, best);
  const StreamLyrics *snap = best ? as_snapshot(best) : NULL;
  aza_arena_free(&lrclib.arena);
  aza_arena_free(&spotify.arena);
  return snap;
}

static Sung *sung_of(StreamSinging *singing, StreamId id) {
  for (size_t i = 0; i < singing->songs.count; i++) {
    if (singing->songs.items[i].id == id) return &singing->songs.items[i];
  }
  return NULL;
}

static bool look(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  StreamSinging *singing = core->singing;
  const StreamTrack *track = STREAM_WITH(StreamTrack, ask);
  bool sure;
  const StreamLyrics *found = find(core, &ask->arena, track, ask->cancel, &sure);
  if (!found) found = aza_snap_hold(singing->none);
  pthread_mutex_lock(&singing->lock);
  Sung *sung = sung_of(singing, track->id);
  const StreamLyrics *before = found;
  if (sung) {
    before = sung->lyrics;
    sung->lyrics = found;
    sung->unsure = sure ? 0 : aza_ticks_ms();
  }
  pthread_mutex_unlock(&singing->lock);
  aza_snap_drop(before);
  if (sung) {
    atomic_fetch_add(&singing->generation, 1);
    stream_tell(core, STREAM_LYRICS);
  }
  return true;
}

static void forget_oldest(StreamSinging *singing) {
  for (size_t i = 0; i < singing->songs.count && singing->songs.count >= SONGS; i++) {
    if (singing->songs.items[i].lyrics == singing->looking) continue;
    aza_snap_drop(singing->songs.items[i].lyrics);
    singing->songs.count--;
    memmove(singing->songs.items + i, singing->songs.items + i + 1, (singing->songs.count - i) * sizeof *singing->songs.items);
    return;
  }
}

const StreamLyrics *stream_lyrics(StreamCore *core, const StreamTrack *track) {
  StreamSinging *singing = core->singing;
  pthread_mutex_lock(&singing->lock);
  Sung *sung = sung_of(singing, track->id);
  bool start = !sung || (sung->unsure && aza_ticks_ms() - sung->unsure >= AGAIN_MS);
  if (!sung) {
    forget_oldest(singing);
    AZA_PUSH(&singing->songs, ((Sung){.id = track->id, .lyrics = aza_snap_hold(singing->looking)}));
    sung = &singing->songs.items[singing->songs.count - 1];
  } else if (start) {
    aza_snap_drop(sung->lyrics);
    sung->lyrics = aza_snap_hold(singing->looking);
    sung->unsure = 0;
  }
  const StreamLyrics *lyrics = aza_snap_hold(sung->lyrics);
  pthread_mutex_unlock(&singing->lock);
  if (start) {
    StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(StreamTrack));
    *STREAM_WITH(StreamTrack, ask) = stream_put_track(&ask->arena, track);
    ask->quiet = true;
    stream_ask_go(ask, look);
  }
  return lyrics;
}

void stream_look_for_lyrics(StreamCore *core, const StreamTrack *track) {
  if (track && !stream_is_episode(track)) aza_snap_drop(stream_lyrics(core, track));
}

void stream_lyrics_go_on(StreamCore *core) {
  StreamSinging *singing = core->singing;
  pthread_mutex_lock(&singing->lock);
  for (size_t i = 0; i < singing->songs.count; i++) {
    if (singing->songs.items[i].unsure) singing->songs.items[i].unsure = 1;
  }
  pthread_mutex_unlock(&singing->lock);
}
