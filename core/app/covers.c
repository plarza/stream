// Covers for songs that come without one: files with no picture in them or beside them, and uploads that show only whoever put them there.
// Deezer, iTunes and SoundCloud are asked, none of which wants a key, one song after the other and quietly. A cover is only taken where title,
// artist and length are all the song's: a wrong one is worse than none. It is kept with the library, a file's goes to the other devices too,
// and what nobody has is asked for again after a month.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>

enum {
  MONTH_S = 30 * 86400,
  PACE_MS = 1024,          // between two songs
  REFUSED = 4,             // in a row: another time
  MOST_BYTES = 1 << 24,    // of a picture
  LEAST_BYTES = 1024,
};
static const char DEEZER[] = "https://api.deezer.com";
static const char ITUNES[] = "https://itunes.apple.com";
static const float SURE = 0.9f;  // of `stream_score`: the same words, the same names, and within five seconds

// What an upload has in place of a cover.
bool stream_is_only_a_face(const char *art) {
  return art && strstr(art, "sndcdn.com/") && (strstr(art, "/avatars-") || strstr(art, "/default_avatar"));
}

typedef struct {
  StreamCore *core;
  AzaArena *arena;
  AzaCancel *cancel;
  const StreamPrepared *wanted;
  const char *art;         // the best so far
  float score;
} Finding;

static void weigh(Finding *f, StreamSong song, const char *art) {
  if (!art || !*art) return;
  float score = stream_score(f->wanted, stream_prepare(f->arena, &song));
  if (score >= SURE && score > f->score) f->score = score, f->art = art;
}
static const char *text_at(Finding *f, const AzaJson *v, const char *path) {
  const char *text = aza_put_text(f->arena, aza_json_str_at(v, path));
  return text ? text : "";
}

// False when it couldn't be asked.
static bool ask(Finding *f, const char *name, const char *address, const char *path, AzaStr words, const char *key, const AzaJson **found) {
  const char *instead = stream_instead(f->core, name);
  AzaBuf url = {0};
  aza_add_format(&url, "%s%s", instead ? instead : address, path);
  aza_add_pair(&url, key, words);
  AzaAnswer answer;
  AzaError error = {0};
  bool good = aza_http_good(f->core->http, &(AzaAsk){.url = url.at, .quiet_ms = 8000, .connect_ms = 4000, .cancel = f->cancel}, &answer, &error);
  *found = good ? aza_json_read(f->arena, aza_put_str(f->arena, aza_all(&answer.body)), &error) : NULL;
  aza_answer_free(&answer);
  aza_free(&url);
  return *found != NULL;
}

static bool ask_deezer(Finding *f, AzaStr words) {
  const AzaJson *v;
  if (!ask(f, "deezer", DEEZER, "/search?limit=16&", words, "q", &v)) return false;
  const AzaJson *all = aza_json_get(v, "data");             // without it: too many questions for now
  if (!aza_json_is(all, AZA_LISTED)) return false;
  AZA_EACH(one, all) {
    const char *art = text_at(f, one, "album.cover_xl");
    if (strstr(art, "/cover//")) continue;                    // it has none either
    weigh(f, (StreamSong){.title = text_at(f, one, "title"), .artist = text_at(f, one, "artist.name"), .duration_ms = (uint32_t)(aza_json_number(aza_json_get(one, "duration"), 0) * 1000)}, art);
  }
  return true;
}

static bool ask_itunes(Finding *f, AzaStr words) {
  const AzaJson *v;
  if (!ask(f, "itunes", ITUNES, "/search?entity=song&limit=16&", words, "term", &v)) return false;
  AZA_EACH(one, aza_json_is(aza_json_get(v, "results"), AZA_LISTED) ? aza_json_get(v, "results") : NULL) {
    AzaStr art = stream_replace(f->arena, aza_json_str(aza_json_get(one, "artworkUrl100")), AZA_STR("100x100bb"), AZA_STR("1200x1200bb"));
    weigh(f, (StreamSong){.title = text_at(f, one, "trackName"), .artist = text_at(f, one, "artistName"), .duration_ms = (uint32_t)aza_json_number(aza_json_get(one, "trackTimeMillis"), 0)}, aza_put_text(f->arena, art));
  }
  return true;
}

// Songs that were never brought out are there, and what they go by has a cover.
static bool ask_soundcloud(Finding *f, AzaStr words) {
  AzaBuf path = {0};
  aza_add_text(&path, "/search/tracks?limit=20&");
  aza_add_pair(&path, "q", words);
  AzaError error = {0};
  const AzaJson *v = stream_cloud_get(f->core->cloud, f->arena, path.at, f->cancel, &error);
  aza_free(&path);
  AZA_EACH(one, aza_json_is(aza_json_get(v, "collection"), AZA_LISTED) ? aza_json_get(v, "collection") : NULL) {
    StreamStreamed song;
    if (!stream_cloud_track(f->arena, one, &song) || stream_is_only_a_face(song.art)) continue;
    weigh(f, (StreamSong){.title = song.title, .artist = song.artist, .duration_ms = song.duration_ms}, song.art);
  }
  return v != NULL;
}

// ---- kept -------------------------------------------------------------------------------------------

static bool is_picture(AzaStr bytes) {
  return bytes.length >= LEAST_BYTES && (memcmp(bytes.at, "\xff\xd8\xff", 3) == 0 || memcmp(bytes.at, "\x89PNG", 4) == 0);
}

typedef struct { StreamId id; const char *art; } Kept;

static bool write_cover(AzaDb *db, void *context) {
  Kept *its = context;
  SQL_RUN(db, "UPDATE tracks SET art = ?2 WHERE id = ?1", v_id(its->id), v_text(its->art));
  SQL_RUN(db, "UPDATE albums SET art = ?2 WHERE art IS NULL AND id = (SELECT album_id FROM tracks WHERE id = ?1)", v_id(its->id), v_text(its->art));
  return aza_db_good(db);
}

// Of your own file the picture itself is kept, as if it had come with it: so it is there without a network, and on every device.
static bool keep(Finding *f, StreamId id) {
  const char *art = f->art;
  if (stream_source_of(id) == STREAM_LOCAL) {
    AzaAnswer answer;
    AzaError error = {0};
    char hash[65];
    bool good = aza_http_good(f->core->http, &(AzaAsk){.url = art, .quiet_ms = 16000, .connect_ms = 4000, .cancel = f->cancel}, &answer, &error) &&
                answer.body.length <= MOST_BYTES && is_picture(aza_all(&answer.body)) && aza_sync_add_bytes(f->core->lib->sync, aza_all(&answer.body), hash, NULL);
    aza_answer_free(&answer);
    if (!good) return false;
    art = aza_put_text(f->arena, aza_str(hash));
  }
  return stream_library_write(f->core->lib, write_cover, &(Kept){id, art});
}

// ---- one after the other ------------------------------------------------------------------------------

static bool read_bare(AzaDb *db, void *context) {
  AzaQuery *query = aza_query(db,
                              "SELECT t.id FROM tracks t LEFT JOIN misses m ON m.id = 'cover:' || t.id\n"
                              "    WHERE (t.art IS NULL OR t.art LIKE '%sndcdn.com/%avatar%') AND t.title <> '' AND t.artist NOT IN ('', 'Unknown Artist') AND coalesce(m.at, 0) < ?1\n"
                              "      AND (t.source <> 0 OR (SELECT value FROM kv WHERE key = 'scan.version') = ?2)\n"   // what a file has itself comes first
                              "    ORDER BY t.source, t.n DESC",
                              "is", stream_now() - MONTH_S, AZA_STR(SCAN_VERSION));
  while (aza_next(query)) AZA_PUSH((StreamIds *)context, stream_id_str(aza_col_str(query, 0)));
  return aza_db_good(db);
}

static bool look(StreamAsk *asked, AzaError *error) {
  (void)error;
  StreamCore *core = asked->core;
  StreamIds bare = {0};
  stream_library_read(core->lib, read_bare, &bare);
  int refused = 0;
  bool own = false;
  for (size_t i = 0; i < bare.count && refused < REFUSED && !atomic_load(&core->metered) && !aza_cancelled(asked->cancel); i++) {
    AzaArena arena = {0};
    StreamTrack track;
    if (stream_library_track(core->lib, &arena, bare.items[i], &track)) {
      Finding f = {.core = core, .arena = &arena, .cancel = asked->cancel, .wanted = stream_prepare(&arena, &(StreamSong){.title = track.title, .artist = track.artist, .duration_ms = track.duration_ms})};
      AzaStr words = aza_put_format(&arena, "%s %s", stream_primary_artist(&arena, aza_str(track.artist)), track.title);
      bool all = ask_deezer(&f, words);
      if (!f.art) all &= ask_itunes(&f, words);
      if (!f.art) all &= ask_soundcloud(&f, words);
      bool kept = f.art && keep(&f, track.id);
      own |= kept && track.source == STREAM_LOCAL;
      if (all && !f.art) stream_library_miss(core->lib, aza_put_format(&arena, "cover:%s", stream_text(track.id)).at);
      refused = all || kept ? 0 : refused + 1;
      if (!aza_sleep(asked->cancel, PACE_MS)) refused = REFUSED;
    }
    aza_arena_free(&arena);
  }
  free(bare.items);
  if (own) stream_publish_songs(core), stream_send_soon(core);
  atomic_store(&core->covering, false);
  return true;
}

void stream_covers_ahead(StreamCore *core) {
  if (atomic_load(&core->metered) || atomic_exchange(&core->covering, true)) return;
  stream_go(core, look);
}
