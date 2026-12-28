// The core itself: what the apps open, and what ties the rest together.
#include "core.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

enum {
  WORKERS = 64,
  READERS = 4,
  LEAVING_MS = 8000,    // the longest leaving the app sends what's waiting
  NEARLY_MS = 15000,    // an episode with less than this left counts as heard
};
static const char OLD_NODE[] = "https://stream.aza.network";

const char *stream_instead(const StreamCore *core, const char *name) {
  for (uint32_t i = 0; i < core->config.instead_count; i++) {
    if (strcmp(core->config.instead[i].name, name) == 0) return core->config.instead[i].address;
  }
  return NULL;
}

// ---- a song's sound, wherever it is ---------------------------------------------------------------

static void put_extension(StreamOpened *opened, const char *path) {
  const char *slash = strrchr(path, '/');
  const char *dot = strrchr(slash ? slash : path, '.');
  AzaStr extension = aza_upto(aza_str(dot ? dot + 1 : ""), sizeof opened->extension - 1);
  memcpy(opened->extension, extension.at, extension.length);
  opened->extension[extension.length] = 0;
}

static bool open_path(const char *path, StreamGain gain, StreamOpened *opened, AzaError *error) {
  opened->bytes = stream_open_file(path, error);
  opened->gain = gain;
  put_extension(opened, path);
  return opened->bytes != NULL;
}

static bool open_local(StreamCore *core, const StreamTrack *track, const StreamWhere *where, const char *kept, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  StreamGain gain = stream_switch_normalization(core) ? stream_gain_replay(where->gain, where->peak) : stream_gain_none;
  const char *path = where->path ? where->path : kept;
  if (path) return open_path(path, gain, opened, NULL) || aza_fail(error, AZA_FAILED, "the file of “%s” isn't there", track->title);
  if (!where->hash) return aza_fail(error, AZA_FAILED, "the file of “%s” is missing", track->title);
  const char *rel = where->rel ? where->rel : "";
  opened->bytes = stream_open_arriving(core, where->hash, rel, where->size, cancel, error);
  opened->gain = gain;
  put_extension(opened, rel);
  return opened->bytes != NULL;
}

// Spotify's session, waiting a while for one that's connecting. One whose connection broke is let go and another
// made: until then the way to the song is broken.
static StreamSession *session_soon(StreamCore *core, const StreamTrack *track, AzaCancel *cancel, AzaError *error) {
  StreamSession *session = NULL;
  if (!stream_has_login(core)) {
    aza_fail(error, AZA_FAILED, "sign in to Spotify to play “%s”", track->title);
    return NULL;
  }
  stream_reconnect(core);
  for (int i = 0; i < 128; i++) {
    // Whether it's still connecting is asked first: it may be done just after.
    bool coming = stream_is_reconnecting(core);
    session = stream_session_held(core);
    if (session && session->is_live(session)) return session;
    if (session) session->drop(session);
    if (!coming || !aza_sleep(cancel, 64)) break;
  }
  if (aza_cancelled(cancel)) aza_fail(error, AZA_CANCELLED, "called off");
  else if (stream_has_login(core)) aza_fail(error, AZA_NO_NETWORK, "no connection to Spotify");
  else aza_fail(error, AZA_FAILED, "sign in to Spotify to play “%s”", track->title);
  return NULL;
}

static bool open_spotify(StreamCore *core, const StreamTrack *track, const StreamWhere *where, const char *kept, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  bool loudness = stream_switch_normalization(core);
  if (kept) {
    StreamGain gain = loudness && !isnan(where->gain) ? stream_gain_spotify(where->gain, isnan(where->peak) ? 1 : where->peak) : stream_gain_none;
    return open_path(kept, gain, opened, error);
  }
  StreamSession *session = session_soon(core, track, cancel, error);
  if (!session) return false;
  bool good = session->open(session, track->id, loudness, opened, cancel, error);
  session->drop(session);
  return good;
}

static bool open_song(StreamCore *core, const StreamTrack *track, bool elsewhere, StreamOpened *opened, AzaCancel *cancel, AzaError *error);

static bool open_cloud(StreamCore *core, const StreamTrack *track, bool elsewhere, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  char path[1024];
  char extension[8];
  bool encrypted = false;
  AzaError why = {0};
  if (stream_cloud_audio(core->cloud, track->id, path, extension, &encrypted, cancel, &why)) {
    opened->bytes = stream_open_used(path, error);
    opened->gain = stream_gain_none;
    memcpy(opened->extension, extension, sizeof extension);
    return opened->bytes != NULL;
  }
  if (why.problem == AZA_NO_NETWORK) return aza_fail(error, AZA_NO_NETWORK, "no connection to SoundCloud");
  if (!encrypted || !elsewhere) return aza_failed_with(error, why);
  // Another copy of it will do.
  AzaArena arena = {0};
  StreamTrack other;
  bool found = stream_elsewhere(core, &arena, track, &other, cancel);
  bool good = found ? open_song(core, &other, false, opened, cancel, error) : aza_fail(error, AZA_FAILED, "SoundCloud only has “%s” encrypted", track->title);
  aza_arena_free(&arena);
  return good;
}

static bool open_song(StreamCore *core, const StreamTrack *track, bool elsewhere, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  StreamWhere where = stream_library_where(core->lib, &arena, track->id);
  char *kept = stream_kept_path(core, where.kept);
  bool good = false;
  switch (track->source) {
    case STREAM_LOCAL: good = open_local(core, track, &where, kept, opened, cancel, error); break;
    case STREAM_SPOTIFY: good = open_spotify(core, track, &where, kept, opened, cancel, error); break;
    default: good = open_cloud(core, track, elsewhere, opened, cancel, error); break;
  }
  free(kept);
  aza_arena_free(&arena);
  return good;
}

static bool supply_open(void *context, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  return open_song(context, track, true, opened, cancel, error);
}

typedef struct {
  const StreamTrack *track;  // held, until the work is done
  int64_t began;
  uint32_t ms;
  bool played;
} Heard;

static StreamAsk *about(StreamCore *core, const StreamTrack *track) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Heard));
  ask->quiet = true;
  STREAM_WITH(Heard, ask)->track = aza_snap_hold(track);
  return ask;
}

static bool prepare(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  const StreamTrack *track = STREAM_WITH(Heard, ask)->track;
  StreamWhere where = stream_library_where(core->lib, &ask->arena, track->id);
  char *kept = where.path ? NULL : stream_kept_path(core, where.kept);
  bool good = true;
  if (where.path || kept) {
    // It's here.
  } else if (track->source == STREAM_LOCAL) {
    if (where.hash) stream_prepare_arriving(core, where.hash, where.rel ? where.rel : "", where.size);
  } else if (track->source == STREAM_SPOTIFY) {
    StreamSession *session = stream_session_held(core);
    if (session) session->prepare(session, track->id);
    if (session) session->drop(session);
  } else {
    char path[1024];
    char extension[8];
    bool encrypted;
    good = stream_cloud_audio(core->cloud, track->id, path, extension, &encrypted, ask->cancel, error);
  }
  free(kept);
  aza_snap_drop(track);
  return good;
}

static bool expect(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  StreamId id = *STREAM_WITH(StreamId, ask);
  StreamWhere where = stream_library_where(core->lib, &ask->arena, id);
  char *kept = where.path ? NULL : stream_kept_path(core, where.kept);
  StreamSession *session = where.path || kept ? NULL : stream_session_held(core);
  if (session && session->expect && session->is_live(session)) session->expect(session, id);
  if (session) session->drop(session);
  free(kept);
  return true;
}

void stream_expect(StreamCore *core, StreamId track) {
  // Spotify counts how often it is asked for a song's key: so at most once a second, and never twice for one.
  static _Atomic uint64_t last;
  static _Atomic StreamId last_id;
  uint64_t now = aza_ticks_ms();
  if (!track || stream_source_of(track) != STREAM_SPOTIFY || atomic_load(&last_id) == track || now - atomic_load(&last) < 1024) return;
  atomic_store(&last, now);
  atomic_store(&last_id, track);
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(StreamId));
  ask->quiet = true;
  *STREAM_WITH(StreamId, ask) = track;
  stream_ask_go(ask, expect);
}

bool stream_open_song(StreamCore *core, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  return open_song(core, track, false, opened, cancel, error);
}

static void supply_prepare(void *context, const StreamTrack *track) {
  stream_ask_go(about(context, track), prepare);
}

bool stream_song_is_here(StreamCore *core, const StreamTrack *track) {
  AzaArena arena = {0};
  StreamWhere where = stream_library_where(core->lib, &arena, track->id);
  char *kept = where.path ? NULL : stream_kept_path(core, where.kept);
  const char *path = where.path ? where.path : kept;
  bool here = path && access(path, R_OK) == 0;
  if (!path && track->source == STREAM_SOUNDCLOUD) here = stream_cloud_here(core->cloud, track->id);
  if (!path && track->source == STREAM_SPOTIFY) {
    StreamSession *session = stream_session_held(core);
    here = session && session->here && session->here(session, track->id);
    if (session) session->drop(session);
  }
  free(kept);
  aza_arena_free(&arena);
  return here;
}

static bool supply_here(void *context, const StreamTrack *track) {
  return stream_song_is_here(context, track);
}

static uint32_t supply_starts_at(void *context, const StreamTrack *track) {
  StreamCore *core = context;
  uint32_t ms;
  bool played;
  if (!stream_is_episode(track) || !stream_library_episode(core->lib, track->id, &ms, &played)) return 0;
  return !played && ms + NEARLY_MS < track->duration_ms ? ms : 0;
}

// ---- what the player says -------------------------------------------------------------------------

static bool note_episode(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Heard *heard = STREAM_WITH(Heard, ask);
  stream_library_set_episode(ask->core->lib, heard->track->id, heard->ms, heard->played);
  aza_snap_drop(heard->track);
  return true;
}

static void left_at(StreamCore *core, const StreamTrack *track, uint32_t ms, bool played) {
  if (!track || !stream_is_episode(track)) return;
  StreamAsk *ask = about(core, track);
  STREAM_WITH(Heard, ask)->ms = ms;
  STREAM_WITH(Heard, ask)->played = played;
  stream_ask_in_order(ask, note_episode);
}

// The place in the queue changes every few seconds while music plays: it's in a file of its own, which outlives the
// app and costs the disk nothing until the system writes it.
static void set_place(StreamCore *core, uint32_t index, uint32_t ms) {
  uint8_t bytes[8];
  aza_put_le32(bytes, index);
  aza_put_le32(bytes + 4, ms);
  pwrite(core->place, bytes, sizeof bytes, 0);
}

static bool tell_lastfm(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  const StreamTrack *track = STREAM_WITH(Heard, ask)->track;
  StreamLastFm lastfm;
  AzaStr json = stream_setting(core, &ask->arena, "lastfm");
  const char *session = json.at ? aza_json_str_at(aza_json_read(&ask->arena, json, NULL), "key").at : NULL;
  StreamScrobble song = {.artist = track->artist, .track = track->title, .album = track->album, .seconds = track->duration_ms / 1000};
  bool good = !session || !stream_lastfm_held(core, &ask->arena, &lastfm) || stream_lastfm_now_playing(core->http, &lastfm, session, &song, ask->cancel, error);
  aza_snap_drop(track);
  return good;
}

static bool scrobble(StreamAsk *ask, AzaError *error) {
  (void)error;
  const Heard *heard = STREAM_WITH(Heard, ask);
  const StreamTrack *t = heard->track;
  LIBRARY_RUN(ask->core->lib, "INSERT INTO scrobbles (artist, track, album, at, seconds) VALUES (?1, ?2, ?3, ?4, ?5)", v_text(t->artist), v_text(t->title), v_text(t->album),
              v_int(heard->began), v_int(t->duration_ms / 1000));
  aza_snap_drop(t);
  stream_send_scrobbles(ask->core);
  return true;
}

// Asks Spotify what follows on from the queue's last song, as its own apps do. Where it can't be asked, or doesn't know the song: what stands with it here.
static bool follow_on(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  StreamLast *last = STREAM_WITH(StreamLast, ask);
  StreamSession *session = stream_session_held(core);
  StreamStreamedList rows = {0};
  bool its = last->recent_count && last->recent[0] == last->heard[0];
  if (session && its) session->follow_on(session, &ask->arena, last->context, last->recent, last->recent_count, &rows, ask->cancel, NULL);
  StreamIds ids = {0};
  if (rows.count) {
    stream_library_streamed(core->lib, rows.items, rows.count);
    for (size_t i = 0; i < rows.count; i++) AZA_PUSH(&ids, rows.items[i].id);
  } else {
    stream_alike(core, last, session && session->is_live(session), &ids);   // without a connection only what is here
  }
  if (session) session->drop(session);
  StreamTrackList songs = {0};
  StreamLast now;
  StreamPlaying *playing = atomic_load(&core->playing);
  stream_library_tracks(core->lib, ids.items, ids.count, &songs);
  if (songs.count && stream_playing_last(playing, &now) && now.key == last->key) stream_playing_add_autoplay(playing, songs.items, songs.count);
  // Nothing yet: it may be the network, and is asked again when the song is taken up again.
  if (!songs.count) atomic_store(&core->autoplay_after, 0);
  stream_drop_tracks(&songs);
  free(ids.items);
  return true;
}

static void autoplay_if_last(StreamCore *core) {
  StreamLast last;
  if (!stream_switch_autoplay(core) || !stream_playing_last(atomic_load(&core->playing), &last)) return;
  if (!aza_starts(stream_str(last.context), AZA_STR("spotify:"))) last.context = last.recent_count ? last.recent[0] : 0;
  if (atomic_exchange(&core->autoplay_after, last.key) == last.key) return;
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof last);
  *STREAM_WITH(StreamLast, ask) = last;
  ask->quiet = true;
  stream_ask_go(ask, follow_on);
}

static void player_changed(StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  const StreamPlayer *player = playing ? aza_look(stream_playing_state(playing)) : NULL;
  stream_tell(core, STREAM_PLAYER);
  stream_tell(core, STREAM_QUEUE);
  if (player && player->status != STREAM_STOPPED) {
    stream_look_for_lyrics(core, player->track);
    stream_look_for_lyrics(core, player->after);
  }
  aza_snap_drop(player);
  stream_share_playing(core);
}

static void on_event(void *context, const StreamEvent *event) {
  StreamCore *core = context;
  if (!atomic_load(&core->playing)) return;  // it's being put as it was
  switch (event->kind) {
    case STREAM_EVENT_CHANGED: player_changed(core); break;
    case STREAM_EVENT_BEGAN:
      autoplay_if_last(core);
      if (stream_switch_scrobbling(core)) stream_ask_go(about(core, event->track), tell_lastfm);
      break;
    case STREAM_EVENT_COUNTED: stream_add_play(core, event->track, event->began); break;
    case STREAM_EVENT_HEARD:
      if (stream_switch_scrobbling(core)) {
        StreamAsk *ask = about(core, event->track);
        STREAM_WITH(Heard, ask)->began = event->began;
        stream_ask_in_order(ask, scrobble);
      }
      break;
    case STREAM_EVENT_QUEUE: stream_library_set_soon(core->lib, "queue", event->saved); break;
    case STREAM_EVENT_PLACE:
      set_place(core, event->index, event->ms);
      if (event->ms) left_at(core, event->track, event->ms, event->track && event->ms + NEARLY_MS >= event->track->duration_ms);
      break;
    case STREAM_EVENT_FINISHED: left_at(core, event->track, 0, true); break;
    case STREAM_EVENT_FAILED: stream_say(core, "%s", event->message); break;
  }
}

// ---- where it was left ----------------------------------------------------------------------------

static const StreamTrack *find_restored(void *context, StreamId id) {
  const StreamTrackList *songs = context;
  for (size_t i = 0; i < songs->count; i++) {
    if (songs->items[i]->id == id) return aza_snap_hold(songs->items[i]);
  }
  return NULL;
}

typedef struct {
  StreamTrackList songs;
  size_t next;
} Restoring;

// The songs are in the order they're asked for, but for those that are gone.
static const StreamTrack *next_restored(void *context, StreamId id) {
  Restoring *its = context;
  if (its->next < its->songs.count && its->songs.items[its->next]->id == id) return aza_snap_hold(its->songs.items[its->next++]);
  return find_restored(&its->songs, id);
}

static void restore(StreamCore *core, StreamPlaying *playing) {
  char *saved = stream_library_get(core->lib, "queue");
  if (!saved) return;
  AzaArena arena = {0};
  uint8_t place[8] = {0};
  StreamIds ids = {0};
  Restoring its = {0};
  pread(core->place, place, sizeof place, 0);
  AZA_EACH(id, aza_json_get(aza_json_read(&arena, aza_str(saved), NULL), "ids")) AZA_PUSH(&ids, stream_id_str(aza_json_str(id)));
  stream_library_tracks(core->lib, ids.items, ids.count, &its.songs);
  stream_playing_restore(playing, aza_str(saved), aza_le32(place), aza_le32(place + 4), next_restored, &its);
  stream_drop_tracks(&its.songs);
  free(ids.items);
  aza_arena_free(&arena);
  free(saved);
}

// ---- opening --------------------------------------------------------------------------------------

static char *kept_get(void *context, const char *key) {
  return stream_library_get(((StreamCore *)context)->lib, key);
}

static void kept_set(void *context, const char *key, const char *value) {
  stream_library_set(((StreamCore *)context)->lib, key, value);
}

static const char *in_cache(StreamCore *core, AzaArena *arena, const char *name) {
  return aza_put_format(arena, "%s/%s", core->config.cache, name).at;
}

static bool open_library(StreamCore *core, AzaError *error) {
  AzaBuf database = {0};
  AzaBuf files = {0};
  bool good = aza_make_folders(core->config.data, error) && aza_make_folders(core->config.cache, error);
  if (good) {
    stream_library_place(core->config.data, &database, &files);
    core->lib = stream_library_open(database.at, files.at);
    good = aza_sync_ready(core->lib->sync, error);
  }
  aza_free(&database);
  aza_free(&files);
  return good;
}

static void name_device(StreamCore *core) {
  char *known = stream_library_get(core->lib, "device.id");
  if (known) {
    snprintf(core->device, sizeof core->device, "%s", known);
  } else {
    snprintf(core->device, sizeof core->device, "%016llx", aza_random_u64());
    stream_library_set(core->lib, "device.id", core->device);
  }
  free(known);
}

static bool open_place(StreamCore *core, AzaArena *arena, AzaError *error) {
  core->place = open(aza_put_format(arena, "%s/place", core->config.data).at, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
  return core->place >= 0 || aza_fail(error, AZA_FAILED, "Stream's folder can't be written to");
}

static void open_keeping(StreamCore *core, AzaArena *arena) {
  char *chosen = stream_library_get(core->lib, "downloads.folder");
  const char *folder = chosen ? chosen : core->config.downloads ? core->config.downloads : aza_put_format(arena, "%s/Downloads", core->config.data).at;
  core->keeping = stream_keeping_new(core, folder, in_cache(core, arena, "stream"));
  free(chosen);
  core->kept = (StreamKept){.context = core, .get = kept_get, .set = kept_set};
  core->cloud = stream_cloud_new(core->http, &core->kept, stream_instead(core, "soundcloud"), stream_instead(core, "soundcloud-api"), in_cache(core, arena, "soundcloud-audio"));
}

static void open_player(StreamCore *core) {
  StreamSupply supply = {.context = core, .open = supply_open, .prepare = supply_prepare, .starts_at = supply_starts_at, .here = supply_here};
  StreamPlaying *playing = stream_playing_new(&supply, on_event, core);
  restore(core, playing);
  atomic_store(&core->playing, playing);
  stream_playing_set_mixing(playing, stream_switch_mixing(core));
  // What the audio device said before there was a player.
  if (atomic_load(&core->device_rate)) stream_playing_set_device(playing, atomic_load(&core->device_rate), atomic_load(&core->device_latency));
  uint32_t volume = atomic_load(&core->volume);
  if (volume) stream_set_volume(core, (float)(volume - 1) / 65536);
  if (atomic_load(&core->watched)) stream_playing_watch(playing, true);
  stream_tell(core, STREAM_PLAYER);
  stream_tell(core, STREAM_QUEUE);
}

static void open_all(void *context) {
  StreamAsk *opening = context;
  StreamCore *core = opening->core;
  AzaError error = {0};
  AzaArena arena = {0};
  bool good = open_library(core, &error);
  if (good) {
    stream_begin_library(core->config.data, core->lib);
    good = stream_bring_in(core, &error) && open_place(core, &arena, &error);
  }
  if (good) {
    name_device(core);
    open_keeping(core, &arena);
    stream_shared_begin(core);
    open_player(core);
    stream_watch_picked(core);
    stream_feeds_begin(core->feeds);
  }
  AzaError why = error;
  stream_ask_end(opening, good, &error);
  stream_delivery_begin(core, good ? NULL : &why);
  aza_arena_free(&arena);
}

static const char *put_text(StreamCore *core, const char *text) {
  return aza_put_text(&core->strings, aza_str(text));
}

static void copy_config(StreamCore *core, const StreamConfig *config) {
  core->config = *config;
  core->config.data = put_text(core, config->data);
  core->config.cache = put_text(core, config->cache);
  core->config.downloads = put_text(core, config->downloads);
  core->config.old_music = put_text(core, config->old_music);
  StreamInstead *instead = AZA_PUTS(&core->strings, StreamInstead, config->instead_count + 1);
  for (uint32_t i = 0; i < config->instead_count; i++) instead[i] = (StreamInstead){put_text(core, config->instead[i].name), put_text(core, config->instead[i].address)};
  core->config.instead = instead;
  core->lyrics = aza_text(aza_str(in_cache(core, &core->strings, "lyrics")));
}

StreamCore *stream_open_with(const StreamConfig *config, const StreamListener *listener, StreamConnect connect, StreamDone done, void *context) {
  StreamCore *core = AZA_NEW(StreamCore);
  copy_config(core, config);
  core->listener = *listener;
  core->place = -1;
  core->http = aza_http_new("Stream/2.0");
  core->connect = connect.connect ? connect : stream_librespot(core->http, in_cache(core, &core->strings, "spotify-audio"), STREAM_CACHE, stream_instead(core, "spotify-ap"));
  core->pool = aza_pool_new("stream", WORKERS);
  core->readers = aza_pool_new("stream-read", READERS);
  core->life = aza_cancel_new(NULL);
  core->delivery = stream_delivery_new();
  core->feeds = stream_feeds_new(core);
  core->shared = stream_shared_new(core);
  core->links = stream_links_new();
  core->queueing = stream_queueing_new(core);
  core->copying = stream_copying_new();
  core->singing = stream_singing_new();
  core->shapes = stream_shapes_new();
  core->searching = stream_searching_new();
  core->held = stream_held_new();
  core->scan = stream_scan_new(core);
  stream_again_init(&core->scrobbles_again, core, 0, stream_scrobble_all);
  aza_run(core->pool, open_all, stream_ask_new(core, done, context, 0));
  return core;
}

StreamCore *stream_open(const StreamConfig *config, const StreamListener *listener, StreamDone done, void *context) {
  return stream_open_with(config, listener, (StreamConnect){0}, done, context);
}

// ---- going to work --------------------------------------------------------------------------------

static bool finish_moving(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_finish_moving(ask->core);
  return true;
}

static bool start(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  stream_date_old_playlists(core);
  stream_shared_watch(core);
  stream_restore_accounts(core);
  stream_rescan(core);
  StreamAsk *moving = stream_ask_new(core, NULL, NULL, 0);
  moving->quiet = true;
  stream_ask_in(STREAM_ACCOUNTS, moving, finish_moving);
  stream_resume_downloads(core);
  stream_feeds_warm(core->feeds);
  stream_begin_held(core);
  return true;
}

static StreamAsk *quiet(StreamCore *core, size_t with) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, with);
  ask->quiet = true;
  return ask;
}

void stream_start(StreamCore *core) {
  stream_ask_in_order(quiet(core, 0), start);
}

// ---- closing --------------------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  void (*closed)(void *context);
  void *context;
} Closing;

static void close_library(StreamCore *core) {
  stream_unfollow(core);
  stream_shared_unwatch(core);
  aza_watch_free(core->picked_watch);
  aza_watch_free(core->held_watch);
  stream_feeds_stop(core->feeds);
  if (core->cloud) stream_cloud_free(core->cloud);
}

static void *close_all(void *context) {
  Closing *its = context;
  StreamCore *core = its->core;
  aza_cancel(core->life);
  // The player and the library go on asking them until they're gone, and hear no.
  aza_pool_stop(core->pool);
  aza_pool_stop(core->readers);
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_free(playing);
  if (core->lib) close_library(core);
  stream_keeping_free(core->keeping);
  stream_links_free(core->links);
  stream_queueing_free(core->queueing);
  stream_copying_free(core->copying);
  stream_singing_free(core->singing);
  stream_shapes_free(core->shapes);
  stream_searching_free(core->searching);
  stream_held_free(core->held);
  stream_scan_free(core->scan);
  stream_shared_free(core->shared);
  stream_feeds_free(core->feeds);
  aza_publish(&core->picked, NULL);
  if (core->lib) stream_library_close(core->lib);
  if (core->place >= 0) close(core->place);
  stream_delivery_free(core->delivery);
  aza_pool_close(core->pool);
  aza_pool_close(core->readers);
  aza_http_free(core->http);
  aza_cancel_drop(core->life);
  aza_arena_free(&core->strings);
  free(core->lyrics);
  free(core);
  if (its->closed) its->closed(its->context);
  free(its);
  return NULL;
}

void stream_close(StreamCore *core, void (*closed)(void *context), void *context) {
  Closing *its = AZA_NEW(Closing);
  *its = (Closing){.core = core, .closed = closed, .context = context};
  stream_delivery_close(core);
  pthread_t thread;
  if (pthread_create(&thread, NULL, close_all, its) != 0) abort();
  pthread_detach(thread);
}

// ---- has it changed? ------------------------------------------------------------------------------

uint64_t stream_generation(const StreamCore *core, StreamTopic topic) {
  StreamPlaying *playing = atomic_load(&core->playing);
  switch (topic) {
    case STREAM_PLAYER: return playing ? aza_generation(stream_playing_state(playing)) : 0;
    case STREAM_QUEUE: return playing ? aza_generation(stream_playing_queue(playing)) : 0;
    case STREAM_HOME: return stream_home_generation(core->feeds);
    case STREAM_DOWNLOADS: return stream_downloads_generation(core->queueing);
    case STREAM_FILES: return aza_generation(stream_files_place(core));
    case STREAM_ACCOUNT: return aza_generation(stream_account_place(core));
    case STREAM_PREFERENCES: return aza_generation(stream_preferences_place(core));
    case STREAM_FOLDERS: return aza_generation(stream_folders_place(core));
    case STREAM_PICKED: return aza_generation(&core->picked);
    case STREAM_LYRICS: return stream_lyrics_generation(core->singing);
    case STREAM_SHAPES: return stream_shapes_generation(core->shapes);
    default: return stream_lists_generation(core->feeds);
  }
}

// ---- the player -----------------------------------------------------------------------------------

const StreamPlayer *stream_player(const StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  return playing ? aza_look(stream_playing_state(playing)) : NULL;
}

const StreamQueue *stream_queue(const StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  return playing ? aza_look(stream_playing_queue(playing)) : NULL;
}

uint32_t stream_position_ms(const StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  return playing ? stream_playing_position(playing) : 0;
}

typedef enum { TOGGLE, PAUSE, RESUME, NEXT, PREVIOUS, BACK, SEEK, SHUFFLE, REPEAT, REMOVE, MOVE, CLEAR, JUMP, SLEEP } Control;

typedef struct {
  Control control;
  uint64_t a;
  uint64_t b;
  const uint64_t *keys;
} Controlled;

static void do_control(StreamPlaying *playing, const Controlled *c) {
  switch (c->control) {
    case TOGGLE: return stream_playing_toggle(playing);
    case PAUSE: return stream_playing_pause(playing);
    case RESUME: return stream_playing_resume(playing);
    case NEXT: return stream_playing_next(playing);
    case PREVIOUS: return stream_playing_previous(playing);
    case BACK: return stream_playing_back(playing);
    case SEEK: return stream_playing_seek(playing, (uint32_t)c->a);
    case SHUFFLE: return stream_playing_set_shuffle(playing, c->a != 0);
    case REPEAT: return stream_playing_set_repeat(playing, c->a != 0);
    case REMOVE: return stream_playing_remove(playing, c->keys, (size_t)c->a);
    case MOVE: return stream_playing_move(playing, c->a, c->b);
    case CLEAR: return stream_playing_clear_added(playing);
    case SLEEP: return stream_playing_sleep_in(playing, (uint32_t)c->a);
    case JUMP: return stream_playing_jump(playing, c->a);
  }
}

static bool control_later(StreamAsk *ask, AzaError *error) {
  (void)error;
  do_control(atomic_load(&ask->core->playing), STREAM_WITH(Controlled, ask));
  return true;
}

// At once, or in its turn while there is no player yet.
static void control(StreamCore *core, Controlled c) {
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) return do_control(playing, &c);
  StreamAsk *ask = quiet(core, sizeof c);
  if (c.control == REMOVE) {
    uint64_t *keys = AZA_PUTS(&ask->arena, uint64_t, c.a + 1);
    memcpy(keys, c.keys, c.a * sizeof *keys);
    c.keys = keys;
  }
  *STREAM_WITH(Controlled, ask) = c;
  stream_ask_in_order(ask, control_later);
}

void stream_toggle(StreamCore *core) { control(core, (Controlled){.control = TOGGLE}); }
void stream_pause(StreamCore *core) { control(core, (Controlled){.control = PAUSE}); }
void stream_resume(StreamCore *core) { control(core, (Controlled){.control = RESUME}); }
void stream_next(StreamCore *core) { control(core, (Controlled){.control = NEXT}); }
void stream_previous(StreamCore *core) { control(core, (Controlled){.control = PREVIOUS}); }
void stream_back(StreamCore *core) { control(core, (Controlled){.control = BACK}); }
void stream_seek(StreamCore *core, uint32_t ms) { control(core, (Controlled){.control = SEEK, .a = ms}); }
void stream_take(StreamCore *core, StreamGrip how) {
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_take(playing, how);
}
uint32_t stream_move(StreamCore *core, uint32_t ms) {
  StreamPlaying *playing = atomic_load(&core->playing);
  return playing ? stream_playing_move_to(playing, ms) : ms;
}
void stream_let_go(StreamCore *core, bool there, uint32_t ms) {
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_let_go(playing, there, ms);
}
void stream_set_shuffle(StreamCore *core, bool on) { control(core, (Controlled){.control = SHUFFLE, .a = on}); }
void stream_set_repeat(StreamCore *core, bool on) { control(core, (Controlled){.control = REPEAT, .a = on}); }
void stream_queue_remove(StreamCore *core, const uint64_t *keys, uint32_t count) { control(core, (Controlled){.control = REMOVE, .a = count, .keys = keys}); }
void stream_queue_move(StreamCore *core, uint64_t key, uint64_t before) { control(core, (Controlled){.control = MOVE, .a = key, .b = before}); }
void stream_sleep_in(StreamCore *core, uint32_t ms) { control(core, (Controlled){.control = SLEEP, .a = ms}); }
void stream_queue_clear(StreamCore *core) { control(core, (Controlled){.control = CLEAR}); }
void stream_queue_jump(StreamCore *core, uint64_t key) { control(core, (Controlled){.control = JUMP, .a = key}); }

// ---- the audio device -----------------------------------------------------------------------------

uint32_t stream_render(StreamCore *core, float *left, float *right, uint32_t frames) {
  StreamPlaying *playing = atomic_load_explicit(&core->playing, memory_order_acquire);
  if (playing) return stream_playing_render(playing, left, right, frames);
  memset(left, 0, frames * sizeof *left);
  memset(right, 0, frames * sizeof *right);
  return 0;
}

void stream_set_device(StreamCore *core, uint32_t rate, uint32_t latency_ms) {
  atomic_store(&core->device_latency, latency_ms);
  atomic_store(&core->device_rate, rate);
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_set_device(playing, rate, latency_ms);
}

void stream_set_volume(StreamCore *core, float volume) {
  float within = volume > 0 ? (volume < 1 ? volume : 1) : 0;
  atomic_store(&core->volume, (uint32_t)(within * 65536) + 1);
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_set_volume(playing, volume);
}

void stream_watch(StreamCore *core, bool on) {
  atomic_store(&core->watched, on);
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_watch(playing, on);
}

void stream_heard(const StreamCore *core, float out[STREAM_HEARD]) {
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_heard(playing, out);
  else memset(out, 0, STREAM_HEARD * sizeof *out);
}

uint64_t stream_missed(const StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  return playing ? stream_playing_missed(playing) : 0;
}

// ---- folders --------------------------------------------------------------------------------------

static bool set_folders(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_library_set(ask->core->lib, "folders", ask->with);
  stream_folders_moved(ask->core);
  stream_rescan(ask->core);
  return true;
}

void stream_set_music_folders(StreamCore *core, const char *const *folders, uint32_t count) {
  StreamAsk *ask = quiet(core, 0);
  AzaBuf json = {0};
  AzaJsonOut out = {.buf = &json};
  aza_json_open_list(&out);
  for (uint32_t i = 0; i < count; i++) aza_json_put_text(&out, folders[i]);
  aza_json_close_list(&out);
  ask->with = (void *)aza_put_text(&ask->arena, aza_all(&json));
  aza_free(&json);
  stream_ask_in_order(ask, set_folders);
}

static bool scan(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_rescan(ask->core);
  return true;
}

void stream_scan(StreamCore *core) {
  stream_ask_in_order(quiet(core, 0), scan);
}

static bool set_downloads(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_move_downloads(ask->core, ask->with);
  stream_folders_moved(ask->core);
  // Songs in the old one may be inside a music folder, and the new one may be.
  stream_rescan(ask->core);
  return true;
}

void stream_set_downloads_folder(StreamCore *core, const char *folder) {
  StreamAsk *ask = quiet(core, 0);
  ask->with = (void *)aza_put_text(&ask->arena, aza_str(folder));
  stream_ask_in(STREAM_ACCOUNTS, ask, set_downloads);
}

// ---- the account ----------------------------------------------------------------------------------

static bool prove(void *context, AzaStr challenge, AzaBuf *certificate, AzaBuf *proof, AzaCancel *cancel, AzaError *error) {
  return aza_client_sign_in(context, challenge, certificate, proof, cancel, error);
}

static void drop_client(void *client) {
  aza_client_drop(client);
}

static bool connect_client(StreamCore *core, AzaClient *client, AzaCancel *cancel, AzaError *error) {
  AzaBuf identity = {0};
  AzaLog log;
  bool its = true;
  bool good = aza_client_identity(client, &identity) || aza_fail(error, AZA_FAILED, "not signed in");
  good = good && stream_is_for(core, identity.at, &its, error) && (its || stream_fail_other_account(error)) && aza_client_journal(client, &log, cancel, error);
  if (good) {
    const char *address = stream_instead(core, "old-node");
    stream_bring_back(core);
    // Where your files were before the account had them, until every device was updated.
    stream_set_old_node(core, stream_old_node_new(core->http, address ? address : OLD_NODE, prove, aza_client_hold(client), drop_client));
    stream_follow(core, identity.at, log);
  }
  aza_free(&identity);
  return good;
}

static bool connect_account(StreamAsk *ask, AzaError *error) {
  bool good = connect_client(ask->core, ask->with, ask->cancel, error);
  aza_client_drop(ask->with);
  return good;
}

StreamTicket stream_connect(StreamCore *core, struct AzaClient *client, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, 0);
  ask->with = aza_client_hold(client);
  return stream_ask_in(STREAM_ACCOUNTS, ask, connect_account);
}

static bool disconnect(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_unfollow(ask->core);
  stream_put_away(ask->core);
  stream_set_old_node(ask->core, NULL);
  return true;
}

void stream_disconnect(StreamCore *core) {
  stream_ask_in(STREAM_ACCOUNTS, quiet(core, 0), disconnect);
}

static bool wake(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  aza_sync_wake(core->lib->sync);
  stream_downloads_go_on(core);
  stream_lyrics_go_on(core);
  return stream_fetch_library(core, false, ask->cancel, error);
}

void stream_wake(StreamCore *core) {
  stream_go(core, wake);
}

void stream_set_on_battery(StreamCore *core, bool on) {
  atomic_store(&core->on_battery, on);
}

void stream_set_metered(StreamCore *core, bool on) {
  atomic_store(&core->metered, on);
}

static bool leave(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  // With no account to send to, a flush would wait for one.
  if (stream_is_following(core)) {
    AzaCancel *timed = stream_timed(core, ask->cancel, LEAVING_MS);
    aza_sync_flush(core->lib->sync, timed, NULL);
    aza_cancel(timed);
    aza_cancel_drop(timed);
  }
  const StreamPlayer *player = stream_player(core);
  bool playing = player && player->status == STREAM_PLAYING;
  aza_snap_drop(player);
  if (!playing) aza_store_release(core->lib->store, NULL);
  return true;
}

StreamTicket stream_leave(StreamCore *core, StreamDone done, void *context) {
  return stream_ask_go(stream_ask_new(core, done, context, 0), leave);
}
