// A song's words: from Spotify, the file's own tags or the .lrc beside it, and LRCLIB, the best timed first. What was
// found, or that nothing was, is kept (verses/), for good and in little room, and can be searched. Those of the songs that
// are played or in a list are looked for ahead, quietly, one after the other.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>

#include "verses/verses.h"

enum {
  SONGS = 64,            // those lately asked about
  WEEK_S = 7 * 86400,    // lyrics that weren't there are looked for again after that
  AGAIN_MS = 4096,       // and those nobody could be asked for
  PACE_MS = 1024,        // between two that are looked for ahead
  A_DAY = 128,           // so many of them on a battery
};
static const char LRCLIB[] = "https://lrclib.net/api";
// The source, as it is kept, of words that were looked for before anyone played the song: the others are asked too once it is.
static const char AHEAD[] = "LRCLIB ahead";
static const char ALSO_AHEAD[] = " ahead";  // after the source of what is in the song's own file, and not timed by the word

typedef struct {
  StreamId id;
  const StreamLyrics *lyrics;  // held
  uint64_t unsure;             // when nobody could be asked, in ticks; or 0
  bool later;                  // Spotify couldn't be asked: again once it may be
} Sung;

struct StreamSinging {
  pthread_mutex_t lock;
  AZA_LIST(Sung) songs;        // the last asked about last
  const StreamLyrics *looking;
  const StreamLyrics *none;
  _Atomic uint64_t generation;
  pthread_mutex_t opening;
  Verses *verses;              // opened by the first who wants it
  atomic_bool ahead;
  uint64_t day;                // since when `asked` counts, in ticks
  uint32_t asked;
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
  pthread_mutex_init(&singing->opening, NULL);
  singing->looking = in_state(STREAM_LYRICS_LOOKING);
  singing->none = in_state(STREAM_LYRICS_NONE);
  return singing;
}

void stream_singing_free(StreamSinging *singing) {
  for (size_t i = 0; i < singing->songs.count; i++) aza_snap_drop(singing->songs.items[i].lyrics);
  aza_snap_drop(singing->looking);
  aza_snap_drop(singing->none);
  free(singing->songs.items);
  verses_close(singing->verses);
  pthread_mutex_destroy(&singing->opening);
  pthread_mutex_destroy(&singing->lock);
  free(singing);
}

// ---- kept -----------------------------------------------------------------------------------------

Verses *stream_verses(StreamCore *core) {
  StreamSinging *singing = core->singing;
  pthread_mutex_lock(&singing->opening);
  if (!singing->verses) {
    AzaBuf path = {0};
    aza_add_format(&path, "%s/lyrics", core->config.data);
    singing->verses = verses_open(path.at);
    aza_free(&path);
    if (core->lyrics) aza_remove_tree(core->lyrics);  // a file for each, before
  }
  Verses *verses = singing->verses;
  pthread_mutex_unlock(&singing->opening);
  return verses;
}

typedef enum { SURE, OF_LRCLIB, OF_ITS_FILE } Rough;  // where what was found ahead is from

// Whether it's known; `lyrics` in STREAM_LYRICS_NONE when that's what is known.
static bool read_kept(StreamCore *core, AzaArena *arena, StreamId id, StreamLyrics *lyrics, Rough *rough) {
  int64_t at = 0;
  *rough = SURE;
  VersesState state = verses_get(stream_verses(core), stream_str(id), arena, lyrics, &at);
  if (state == VERSES_NONE) *lyrics = (StreamLyrics){.state = STREAM_LYRICS_NONE, .source = ""};
  if (state == VERSES_FOUND && strcmp(lyrics->source, AHEAD) == 0) *rough = OF_LRCLIB, lyrics->source = "LRCLIB";
  else if (state == VERSES_FOUND && aza_ends(aza_str(lyrics->source), aza_str(ALSO_AHEAD))) {
    *rough = OF_ITS_FILE;
    lyrics->source = aza_put_text(arena, (AzaStr){lyrics->source, strlen(lyrics->source) - sizeof ALSO_AHEAD + 1});
  }
  return state == VERSES_FOUND || (state == VERSES_NONE && stream_now() - at < WEEK_S);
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
  AzaError why = {0};
  const AzaJson *v = its->session->lyrics(its->session, &its->arena, its->track->id, its->cancel, &why);
  its->sure = v || (why.problem != AZA_NO_NETWORK && why.problem != AZA_CANCELLED);  // that it has none is an answer too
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

// What the song's own file says, without asking anyone.
static bool has_own_words(StreamCore *core, AzaArena *arena, StreamId id, StreamLyrics *lyrics) {
  if (stream_source_of(id) != STREAM_LOCAL) return false;
  StreamWhere where = stream_library_where(core->lib, arena, id);
  char *kept = where.path ? NULL : stream_kept_path(core, where.kept);
  const char *file = where.path ? where.path : kept;
  bool has = file && in_file(arena, file, lyrics);
  free(kept);
  return has;
}

static void show(StreamCore *core, StreamId id, const StreamLyrics *found, bool sure, bool later);

// NULL where there are none; `sure` when that's worth remembering.
static const StreamLyrics *find(StreamCore *core, AzaArena *arena, const StreamTrack *track, AzaCancel *cancel, bool *sure, bool *later) {
  StreamLyrics cached = {.source = ""};
  Rough rough;
  *sure = true;
  *later = false;
  if (read_kept(core, arena, track->id, &cached, &rough) && !rough) return cached.state == STREAM_LYRICS_FOUND ? as_snapshot(&cached) : NULL;
  // What was found ahead shows while something better is looked for.
  if (rough) show(core, track->id, as_snapshot(&cached), true, false);
  StreamLyrics own;
  bool has_own = has_own_words(core, arena, track->id, &own);
  // Nothing beats words timed in the file itself.
  if (has_own && own.sync == STREAM_WORDS) {
    verses_put(stream_verses(core), stream_str(track->id), &own, 0);
    return as_snapshot(&own);
  }
  Asking lrclib = {.core = core, .track = track, .cancel = cancel, .sure = rough == OF_LRCLIB, .found = rough == OF_LRCLIB, .lyrics = cached};
  Asking spotify = {.core = core, .track = track, .cancel = cancel, .session = track->source == STREAM_SPOTIFY ? stream_session_held(core) : NULL};
  if (rough == OF_LRCLIB && spotify.session) ask_session(&spotify);
  else if (spotify.session) aza_together(core->pool, (AzaWork[]){ask_session, ask_lrclib}, (void *[]){&spotify, &lrclib}, 2);
  else if (rough != OF_LRCLIB) ask_lrclib(&lrclib);
  if (spotify.session) spotify.session->drop(spotify.session);
  const StreamLyrics *best = stream_best_lyrics((const StreamLyrics *[]){spotify.found ? &spotify.lyrics : NULL, has_own ? &own : NULL, lrclib.sure && lrclib.found ? &lrclib.lyrics : NULL}, 3);
  // "None" is only worth remembering when LRCLIB said so.
  *sure = lrclib.sure || best;
  // A song of Spotify's that it couldn't be asked about stays as it is, for the next time.
  bool stays = rough == OF_LRCLIB && best == &lrclib.lyrics && track->source == STREAM_SPOTIFY && !spotify.sure;
  *later = stays;
  if (*sure && !stays) verses_put(stream_verses(core), stream_str(track->id), best, stream_now());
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

// Takes it over.
static void show(StreamCore *core, StreamId id, const StreamLyrics *found, bool sure, bool later) {
  StreamSinging *singing = core->singing;
  pthread_mutex_lock(&singing->lock);
  Sung *sung = sung_of(singing, id);
  const StreamLyrics *before = found;
  if (sung) {
    before = sung->lyrics;
    sung->lyrics = found;
    sung->unsure = sure ? 0 : aza_ticks_ms();
    sung->later = later;
  }
  pthread_mutex_unlock(&singing->lock);
  aza_snap_drop(before);
  if (!sung) return;
  atomic_fetch_add(&singing->generation, 1);
  stream_tell(core, STREAM_LYRICS);
}

static bool look(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  const StreamTrack *track = STREAM_WITH(StreamTrack, ask);
  bool sure, later;
  const StreamLyrics *found = find(core, &ask->arena, track, ask->cancel, &sure, &later);
  show(core, track->id, found ? found : aza_snap_hold(core->singing->none), sure, later);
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
    if (sung->lyrics->state != STREAM_LYRICS_FOUND) {  // what is there stays while something better is looked for
      aza_snap_drop(sung->lyrics);
      sung->lyrics = aza_snap_hold(singing->looking);
    }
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
    if (singing->songs.items[i].unsure || singing->songs.items[i].later) singing->songs.items[i].unsure = 1;
    singing->songs.items[i].later = false;
  }
  pthread_mutex_unlock(&singing->lock);
}

// ---- ahead ----------------------------------------------------------------------------------------

static bool read_wanted(AzaDb *db, void *context) {
  // What was played, the last first; then what is in your playlists, in those you follow, on albums you saved, and your own files.
  static const char *const WANTED[] = {
      "SELECT DISTINCT track ->> 'id' FROM plays WHERE track ->> 'id' IS NOT NULL ORDER BY at DESC",
      "SELECT song ->> 'spotify' FROM entries WHERE song ->> 'spotify' IS NOT NULL ORDER BY id DESC",
      "SELECT s.track FROM list_songs s JOIN lists l ON l.id = s.list WHERE l.saved = 1 ORDER BY l.position, s.position",
      "SELECT t.id FROM tracks t LEFT JOIN albums a ON a.id = t.album_id WHERE t.source = 0 OR a.saved = 1 ORDER BY t.n DESC",
  };
  StreamIds *ids = context;
  for (size_t i = 0; i < sizeof WANTED / sizeof *WANTED; i++) {
    AzaQuery *query = aza_query(db, WANTED[i], "");
    while (aza_next(query)) {
      AzaStr id = aza_col_str(query, 0);
      if (id.length && aza_find(id, AZA_STR(":track:")) > 0) AZA_PUSH(ids, stream_id_str(id));
    }
  }
  return aza_db_good(db);
}

// On a battery only so many a day: each wakes the radio.
static bool may_ask(StreamCore *core) {
  StreamSinging *singing = core->singing;
  uint64_t now = aza_ticks_ms();
  if (!singing->day || now - singing->day > 86400000) singing->day = now, singing->asked = 0;
  return !atomic_load(&core->metered) && (!atomic_load(&core->on_battery) || singing->asked++ < A_DAY);
}

static bool look_ahead(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  Verses *verses = stream_verses(core);
  StreamIds wanted = {0};
  stream_library_read(core->lib, read_wanted, &wanted);
  const char *address = stream_instead(core, "lyrics");
  int refused = 0;
  for (size_t i = 0; i < wanted.count && refused < 4 && !aza_cancelled(ask->cancel); i++) {
    AzaArena arena = {0};
    StreamTrack track;
    StreamId id = wanted.items[i];
    if (!verses_has(verses, stream_str(id)) && stream_library_track(core->lib, &arena, id, &track) && track.duration_ms >= 30000 && *track.title && *track.artist) {
      StreamLyrics found;
      if (has_own_words(core, &arena, id, &found)) {
        if (found.sync != STREAM_WORDS) found.source = aza_put_format(&arena, "%s%s", found.source, ALSO_AHEAD).at;
        verses_put(verses, stream_str(id), &found, 0);
      }
      else if (!may_ask(core)) refused = 4;
      else {
        bool there = false;
        AzaError why = {0};
        bool answered = stream_lrclib(core->http, address ? address : LRCLIB, &arena, track.artist, track.title, track.album, track.duration_ms, &found, &there, ask->cancel, &why);
        // That there are none is as of long ago: it's asked again when the song is played.
        if (there) found.source = AHEAD;
        if (answered) verses_put(verses, stream_str(id), there ? &found : NULL, 0);
        refused = answered ? 0 : refused + 1;
        if (!aza_sleep(ask->cancel, answered ? PACE_MS : PACE_MS * 16)) refused = 4;
      }
    }
    aza_arena_free(&arena);
  }
  free(wanted.items);
  atomic_store(&core->singing->ahead, false);
  return true;
}

void stream_lyrics_ahead(StreamCore *core) {
  if (atomic_load(&core->metered) || atomic_exchange(&core->singing->ahead, true)) return;
  stream_go(core, look_ahead);
}
