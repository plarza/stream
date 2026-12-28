// The songs of a list, and playing them.
#include "core.h"

#include <stdlib.h>

StreamList stream_put_list(AzaArena *arena, StreamList list) {
  if (list.kind != STREAM_THESE || !list.count) return list;
  StreamId *ids = AZA_PUTS(arena, StreamId, list.count);
  memcpy(ids, list.ids, list.count * sizeof *ids);
  list.ids = ids;
  return list;
}

StreamOrder stream_put_order(AzaArena *arena, StreamOrder order) {
  order.find = aza_put_text(arena, aza_str(order.find));
  return order;
}

const StreamItem *stream_put_item_of(AzaArena *arena, const StreamItem *item) {
  if (!item) return NULL;
  StreamItem *copy = AZA_PUT(arena, StreamItem);
  *copy = stream_put_item(arena, item);
  return copy;
}

// ---- reading --------------------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  const StreamListing *listing;
  const StreamRows *rows;
} Reading;

static bool read_rows(AzaDb *db, void *context) {
  Reading *its = context;
  its->rows = stream_read_rows(db, its->core->lib, its->listing, NULL);
  return aza_db_good(db);
}

void stream_all_songs(StreamCore *core, const StreamList *list, const StreamOrder *order, StreamTrackList *songs, StreamIds *keys) {
  StreamListing listing;
  stream_list_songs(&listing, list, order, stream_off(core));
  Reading its = {.core = core, .listing = &listing};
  bool good = stream_library_read(core->lib, read_rows, &its);
  for (uint32_t i = 0; good && i < its.rows->count; i++) {
    AZA_PUSH(songs, aza_snap_hold(its.rows->rows[i].track));
    if (keys) AZA_PUSH(keys, its.rows->rows[i].key);
  }
  aza_snap_drop(its.rows);
  stream_listing_free(&listing);
}

static void own_order(StreamCore *core, const StreamList *list, StreamTrackList *songs) {
  // Nothing to join, and the same song may be there twice.
  if (list->kind == STREAM_THESE) stream_library_tracks(core->lib, list->ids, list->count, songs);
  else stream_all_songs(core, list, &(StreamOrder){0}, songs, NULL);
}

bool stream_songs_or_fetch(StreamCore *core, const StreamList *list, StreamTrackList *songs, AzaCancel *cancel, AzaError *error) {
  own_order(core, list, songs);
  if (list->kind != STREAM_SONGS_OF || (songs->count && stream_library_is_whole(core->lib, list->of))) return true;
  AzaError why = {0};
  // Without a network, what's known of it is what there is.
  if (!stream_fetch_page(core, list->of, cancel, &why)) return (songs->count && why.problem == AZA_NO_NETWORK) || aza_failed_with(error, why);
  stream_drop_tracks(songs);
  own_order(core, list, songs);
  return true;
}

// ---- playing --------------------------------------------------------------------------------------

typedef struct {
  StreamList list;
  StreamOrder order;
  StreamId key;
  const StreamItem *from;  // or NULL
  bool shuffle;
  StreamId id;
  uint32_t ms;
  StreamId context;
} Playing;

static bool play_list(StreamCore *core, const Playing *p, AzaCancel *cancel, AzaError *error) {
  StreamTrackList songs = {0};
  StreamIds keys = {0};
  stream_all_songs(core, &p->list, &p->order, &songs, &keys);
  if (!songs.count && p->list.kind == STREAM_SONGS_OF) {
    if (!stream_fetch_page(core, p->list.of, cancel, error)) return false;
    stream_all_songs(core, &p->list, &p->order, &songs, &keys);
  }
  // Shuffled without a song picked, any may be first.
  size_t start = !p->key && p->shuffle && songs.count ? (size_t)aza_random_below(songs.count) : 0;
  for (size_t i = 0; p->key && i < keys.count; i++) {
    if (keys.items[i] != p->key) continue;
    start = i;
    break;
  }
  bool good = !aza_cancelled(cancel) && songs.count;
  if (good) {
    if (p->from) stream_library_add_recent(core->lib, p->from);
    stream_playing_play(atomic_load(&core->playing), songs.items, songs.count, start, p->from ? p->from->title : NULL, p->from ? p->from->id : 0, p->shuffle);
  }
  bool none = !songs.count;
  stream_drop_tracks(&songs);
  free(keys.items);
  return good || (none ? stream_fail_not_found(error) : aza_fail(error, AZA_CANCELLED, "called off"));
}

static bool play(StreamAsk *ask, AzaError *error) {
  return play_list(ask->core, STREAM_WITH(Playing, ask), ask->cancel, error);
}

StreamTicket stream_play(StreamCore *core, StreamList list, StreamOrder order, StreamId key, const StreamItem *from, bool shuffle, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  *STREAM_WITH(Playing, ask) = (Playing){
      .list = stream_put_list(&ask->arena, list),
      .order = stream_put_order(&ask->arena, order),
      .key = key,
      .from = stream_put_item_of(&ask->arena, from),
      .shuffle = shuffle,
  };
  return stream_ask_go(ask, play);
}

// Of a podcast, the newest episode not heard to its end.
static bool next_episode(StreamCore *core, StreamId show, StreamId *next, AzaCancel *cancel, AzaError *error) {
  StreamTrackList songs = {0};
  StreamList list = stream_songs_of(show);
  if (!stream_songs_or_fetch(core, &list, &songs, cancel, error)) return false;
  *next = songs.count ? songs.items[0]->id : 0;
  for (size_t i = 0; i < songs.count; i++) {
    uint32_t ms;
    bool played = false;
    stream_library_episode(core->lib, songs.items[i]->id, &ms, &played);
    if (played) continue;
    *next = songs.items[i]->id;
    break;
  }
  stream_drop_tracks(&songs);
  return *next || stream_fail_not_found(error);
}

static bool play_item(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  Playing p = *STREAM_WITH(Playing, ask);
  StreamId one = p.id;
  if (stream_kind_of(p.id) == STREAM_TRACK) {
    p.list = stream_these(&one, 1);
    p.shuffle = false;
    return play_list(core, &p, ask->cancel, error);
  }
  StreamItem from;
  p.list = stream_songs_of(p.id);
  if (stream_kind_of(p.id) == STREAM_SHOW) {
    if (!next_episode(core, p.id, &one, ask->cancel, error)) return false;
    p.list = stream_these(&one, 1);
    p.shuffle = false;
  } else {
    StreamTrackList known = {0};
    bool good = stream_songs_or_fetch(core, &p.list, &known, ask->cancel, error);
    stream_drop_tracks(&known);
    if (!good) return false;
  }
  if (stream_library_item(core->lib, &ask->arena, p.id, &from)) p.from = &from;
  return play_list(core, &p, ask->cancel, error);
}

StreamTicket stream_play_item(StreamCore *core, StreamId id, bool shuffle, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  *STREAM_WITH(Playing, ask) = (Playing){.id = id, .shuffle = shuffle};
  return stream_ask_go(ask, play_item);
}

static bool queue_is_empty(StreamCore *core) {
  const StreamPlayer *player = aza_look(stream_playing_state(atomic_load(&core->playing)));
  bool empty = !player || !player->track;
  aza_snap_drop(player);
  return empty;
}

static bool add(StreamAsk *ask, AzaError *error, void (*put)(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count)) {
  StreamTrackList songs = {0};
  if (!stream_songs_or_fetch(ask->core, &STREAM_WITH(Playing, ask)->list, &songs, ask->cancel, error)) return false;
  StreamPlaying *playing = atomic_load(&ask->core->playing);
  if (songs.count && queue_is_empty(ask->core)) stream_playing_play(playing, songs.items, songs.count, 0, NULL, 0, false);
  else if (songs.count) put(playing, songs.items, songs.count);
  stream_drop_tracks(&songs);
  return true;
}

static bool add_next(StreamAsk *ask, AzaError *error) {
  return add(ask, error, stream_playing_play_next);
}

static bool add_later(StreamAsk *ask, AzaError *error) {
  return add(ask, error, stream_playing_play_later);
}

static StreamTicket ask_to_add(StreamCore *core, StreamList songs, StreamAskWork work, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  STREAM_WITH(Playing, ask)->list = stream_put_list(&ask->arena, songs);
  // What may have to be fetched first doesn't hold up the others; the rest are added in the order they were asked.
  bool here = songs.kind != STREAM_SONGS_OF || stream_source_of(songs.of) == STREAM_LOCAL;
  return here ? stream_ask_in_order(ask, work) : stream_ask_go(ask, work);
}

StreamTicket stream_play_next(StreamCore *core, StreamList songs, StreamDone done, void *context) {
  return ask_to_add(core, songs, add_next, done, context);
}

StreamTicket stream_play_later(StreamCore *core, StreamList songs, StreamDone done, void *context) {
  return ask_to_add(core, songs, add_later, done, context);
}

// In its album or playlist, if that's known and the song is in it.
static bool play_in_context(StreamAsk *ask, const Playing *p) {
  StreamCore *core = ask->core;
  StreamTrackList songs = {0};
  StreamList list = stream_songs_of(p->context);
  if (!aza_starts(stream_str(p->context), AZA_STR("spotify:")) || !stream_songs_or_fetch(core, &list, &songs, ask->cancel, NULL)) return false;
  size_t at = 0;
  while (at < songs.count && songs.items[at]->id != p->id) at++;
  bool there = at < songs.count;
  if (there) {
    StreamItem item;
    const char *title = stream_library_item(core->lib, &ask->arena, p->context, &item) ? item.title : NULL;
    stream_playing_play(atomic_load(&core->playing), songs.items, songs.count, at, title, p->context, false);
  }
  stream_drop_tracks(&songs);
  return there;
}

// The song, asked for from Spotify if it isn't known here.
static bool find_song(StreamAsk *ask, StreamId id, StreamTrack *track, AzaError *error) {
  StreamCore *core = ask->core;
  if (stream_library_track(core->lib, &ask->arena, id, track)) return true;
  if (stream_source_of(id) != STREAM_SPOTIFY) return stream_fail_not_found(error);
  StreamWeb *web = stream_web_needed(core, error);
  if (!web) return false;
  const AzaJson *v = stream_web_get(web, &ask->arena, aza_put_format(&ask->arena, "/tracks/%.*s", AZA_ARG(stream_id_rest(stream_str(id)))).at, ask->cancel, error);
  stream_web_drop(web);
  StreamStreamed row;
  if (!v) return false;
  if (!stream_web_track(&ask->arena, v, NULL, &row)) return stream_fail_not_found(error);
  stream_library_streamed(core->lib, &row, 1);
  return stream_library_track(core->lib, &ask->arena, id, track) || stream_fail_not_found(error);
}

static bool hand_off(StreamAsk *ask, AzaError *error) {
  const Playing *p = STREAM_WITH(Playing, ask);
  StreamPlaying *playing = atomic_load(&ask->core->playing);
  if (!play_in_context(ask, p)) {
    StreamTrack track;
    if (!find_song(ask, p->id, &track, error)) return false;
    const StreamTrack *held = stream_track_copy(&track);
    stream_playing_play(playing, &held, 1, 0, NULL, 0, false);
    aza_snap_drop(held);
  }
  stream_playing_seek(playing, p->ms);
  return true;
}

StreamTicket stream_hand_off(StreamCore *core, StreamId track, uint32_t ms, StreamId context_id, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  *STREAM_WITH(Playing, ask) = (Playing){.id = track, .ms = ms, .context = context_id};
  return stream_ask_go(ask, hand_off);
}

// ---- looking up -----------------------------------------------------------------------------------

static bool look_up(StreamAsk *ask, AzaError *error) {
  StreamId id = STREAM_WITH(Playing, ask)->id;
  StreamItem *item = AZA_PUT(&ask->arena, StreamItem);
  if (!stream_library_item(ask->core->lib, &ask->arena, id, item)) {
    // Nothing here knows it, but its service may: its page says what it is, or that it isn't there.
    StreamKind kind = stream_kind_of(id);
    if (kind == STREAM_TRACK || stream_source_of(id) == STREAM_LOCAL) return stream_fail_not_found(error);
    *item = (StreamItem){.id = id, .kind = kind, .source = stream_source_of(id), .title = "", .subtitle = ""};
  }
  ask->answer.item = item;
  if (item->kind != STREAM_TRACK) return true;
  StreamTrack *track = AZA_PUT(&ask->arena, StreamTrack);
  if (stream_library_track(ask->core->lib, &ask->arena, id, track)) ask->answer.track = track;
  return true;
}

StreamTicket stream_look_up(StreamCore *core, StreamId id, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  STREAM_WITH(Playing, ask)->id = id;
  return stream_ask_go(ask, look_up);
}

static bool find_path(StreamAsk *ask, AzaError *error) {
  StreamWhere where = stream_library_where(ask->core->lib, &ask->arena, STREAM_WITH(Playing, ask)->id);
  char *kept = where.path ? NULL : stream_kept_path(ask->core, where.kept);
  const char *path = where.path ? where.path : aza_put_text(&ask->arena, aza_str(kept));
  free(kept);
  if (!path || !aza_exists(path)) return stream_fail_not_found(error);
  ask->answer.text = path;
  return true;
}

StreamTicket stream_file_path(StreamCore *core, StreamId track, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Playing));
  STREAM_WITH(Playing, ask)->id = track;
  return stream_ask_go(ask, find_path);
}
