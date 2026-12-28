// Songs being brought here to keep, one at a time, and how far along that is. What's asked for is noted in the
// library, so it goes on after the app was gone.
#include "core.h"

#include <math.h>
#include <stdlib.h>
#include <unistd.h>

// The songs asked for, in order, and where each is among them: shared by the snapshots while no more are added or
// taken out.
typedef struct {
  const StreamId *ids;
  uint32_t count;
  uint32_t room;           // of `places`, a power of two
  const uint32_t *places;  // by id: its place, and 1 more
} Line;

typedef struct {
  StreamDownloads shown;
  const Line *line;  // held
  uint32_t first;    // of the line, that still waits
} Held;

struct StreamQueueing {
  StreamCore *core;
  pthread_mutex_t lock;
  const Line *line;
  uint32_t first;
  StreamId current;
  bool cancelled;  // the current one was taken off while on its way
  float progress;
  uint32_t done;
  uint32_t total;
  uint64_t started;  // in ticks
  bool running;
  AzaSignal *go_on;
  AzaPlace place;
};

// ---- the line -------------------------------------------------------------------------------------

static uint32_t place_in(const Line *line, StreamId id) {
  uint32_t at = (uint32_t)(id * 0x9e3779b97f4a7c15u >> 32) & (line->room - 1);
  while (line->places[at] && line->ids[line->places[at] - 1] != id) at = (at + 1) & (line->room - 1);
  return at;
}

static bool waits(const Line *line, uint32_t first, StreamId id) {
  uint32_t place = line->places[place_in(line, id)];
  return place > first;
}

// Each once, whatever is given. Takes over `ids`.
static const Line *make_line(StreamIds *ids) {
  AzaArena *arena;
  Line *line = aza_snap_with_arena(sizeof *line, &arena);
  StreamId *all = AZA_PUTS(arena, StreamId, ids->count + 1);
  line->room = 8;
  while (line->room < ids->count * 2) line->room *= 2;
  uint32_t *places = AZA_PUTS(arena, uint32_t, line->room);
  line->ids = all;
  line->places = places;
  for (size_t i = 0; i < ids->count; i++) {
    uint32_t at = place_in(line, ids->items[i]);
    if (places[at]) continue;
    all[line->count++] = ids->items[i];
    places[at] = line->count;
  }
  free(ids->items);
  return line;
}

static StreamIds waiting(const StreamQueueing *q) {
  StreamIds ids = {0};
  for (uint32_t i = q->first; i < q->line->count; i++) AZA_PUSH(&ids, q->line->ids[i]);
  return ids;
}

static void put_line(StreamQueueing *q, StreamIds *ids) {  // with the lock held
  aza_snap_drop(q->line);
  q->line = make_line(ids);
  q->first = 0;
}

// ---- how far along it is --------------------------------------------------------------------------

static uint32_t seconds_left(const StreamQueueing *q) {
  float done = (float)q->done + q->progress;
  uint64_t gone = q->started ? aza_ticks_ms() - q->started : 0;
  if (done <= 0 || gone < 1000) return 0;
  float left = (float)gone / 1000 / done * ((float)q->total - done);
  return left > 0 ? (uint32_t)ceilf(left) : 0;
}

static void tell(StreamQueueing *q) {
  Held *held = aza_snap_new(sizeof *held, NULL);
  pthread_mutex_lock(&q->lock);
  held->line = aza_snap_hold(q->line);
  held->first = q->first;
  held->shown = (StreamDownloads){
      .current = q->current,
      .progress = q->progress,
      .queued = q->line->count > q->first ? q->line->ids + q->first : NULL,
      .queued_count = q->line->count - q->first,
      .done = q->done,
      .total = q->total,
      .seconds_left = seconds_left(q),
  };
  aza_snap_also(held, held->line);
  aza_publish(&q->place, held);
  pthread_mutex_unlock(&q->lock);
  stream_tell(q->core, STREAM_DOWNLOADS);
}

const StreamDownloads *stream_downloads(const StreamCore *core) {
  return aza_look(&core->queueing->place);
}

uint64_t stream_downloads_generation(const StreamQueueing *q) {
  return aza_generation(&q->place);
}

float stream_download_of(const StreamCore *core, StreamId track) {
  const Held *held = aza_look(&core->queueing->place);
  float part = -1;
  if (held && track) {
    if (held->shown.current == track) part = held->shown.progress;
    else if (waits(held->line, held->first, track)) part = 0;
  }
  aza_snap_drop(held);
  return part;
}

StreamId stream_downloading(StreamCore *core) {
  pthread_mutex_lock(&core->queueing->lock);
  StreamId current = core->queueing->current;
  pthread_mutex_unlock(&core->queueing->lock);
  return current;
}

// ---- one song -------------------------------------------------------------------------------------

static void progressed(void *context, float part) {
  StreamQueueing *q = context;
  pthread_mutex_lock(&q->lock);
  // A notice for each hundredth is plenty to draw a ring.
  bool more = fabsf(part - q->progress) >= 0.01f;
  if (more) q->progress = part < 0 ? 0 : part > 1 ? 1 : part;
  pthread_mutex_unlock(&q->lock);
  if (more) tell(q);
}

static void add_clean(AzaBuf *buf, const char *text) {
  AzaStr rest = aza_str(text);
  while (rest.length) {
    uint32_t c = aza_take_char(&rest);
    bool control = c < 0x20 || (c >= 0x7f && c < 0xa0);
    aza_add_char(buf, c == '/' || c == ':' || control ? '_' : c);
  }
}

static bool save_from_spotify(StreamCore *core, StreamSession *session, const StreamTrack *track, AzaBuf *name, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  AzaBuf rel = {0};
  char *folder = stream_downloads_folder(core);
  AzaStr id = stream_str(track->id);
  AzaStr plain = stream_replace(&arena, id, AZA_STR(":"), AZA_STR("-"));
  const char *part = aza_put_format(&arena, "%s/.%s.part", folder, plain.at).at;
  float gain = NAN;
  float peak = NAN;
  aza_add_text(&rel, "Spotify/");
  add_clean(&rel, track->artist);
  aza_add_text(&rel, " - ");
  add_clean(&rel, track->title);
  aza_add_format(&rel, " [%s].ogg", stream_id_rest(id).at);
  bool good = aza_make_folders(folder, error) && session->save(session, track->id, part, progressed, core->queueing, &gain, &peak, cancel, error);
  if (good) {
    LIBRARY_RUN(core->lib, "UPDATE tracks SET gain = ?2, peak = ?3 WHERE id = ?1", v_id(track->id), v_real(gain), v_real(peak));
    good = stream_keep_file(core, part, rel.at, name, error);
  }
  unlink(part);
  aza_free(&rel);
  free(folder);
  aza_arena_free(&arena);
  return good;
}

static bool take_from_account(StreamCore *core, AzaArena *arena, StreamId id, AzaBuf *name, AzaCancel *cancel, AzaError *error) {
  StreamWhere where = stream_library_where(core->lib, arena, id);
  const char *rel = where.rel ? where.rel : "";
  AzaBuf path = {0};
  if (!where.hash) return aza_fail(error, AZA_FAILED, "the song isn't in your account");
  bool good = stream_take_file(core, where.hash, rel, where.size, progressed, core->queueing, &path, cancel, error) && stream_keep_file(core, path.at, rel, name, error);
  aza_free(&path);
  return good;
}

static bool bring(StreamCore *core, StreamId id, AzaBuf *name, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  StreamTrack track;
  bool good = stream_library_track(core->lib, &arena, id, &track) || aza_fail(error, AZA_FAILED, "an unknown song");
  if (good && track.source == STREAM_LOCAL) {
    good = take_from_account(core, &arena, id, name, cancel, error);
  } else if (good) {
    StreamSession *session = stream_session_held(core);
    if (session && session->is_live(session)) {
      good = save_from_spotify(core, session, &track, name, cancel, error);
    } else {
      stream_reconnect(core);
      good = aza_fail(error, AZA_NO_NETWORK, "not connected to Spotify");
    }
    if (session) session->drop(session);
  }
  aza_arena_free(&arena);
  return good;
}

static bool is_cancelled(StreamQueueing *q) {
  pthread_mutex_lock(&q->lock);
  bool cancelled = q->cancelled;
  pthread_mutex_unlock(&q->lock);
  return cancelled;
}

// Where there's no way to a song, or Spotify turns down its key as it does after many in a row, it waits, about a
// quarter of an hour in all, rather than fail it and everything behind it.
static bool bring_patiently(StreamCore *core, StreamId id, AzaBuf *name, AzaCancel *cancel) {
  static const uint32_t seconds[] = {1, 32, 64, 128, 256, 512};
  StreamQueueing *q = core->queueing;
  for (size_t wait = 0;; wait++) {
    AzaError error = {0};
    if (bring(core, id, name, cancel, &error)) return true;
    bool later = error.problem == AZA_REFUSED || error.problem == AZA_NO_NETWORK;
    aza_log("a download failed (%d, %d)", error.problem, error.status);
    if (!later || wait == sizeof seconds / sizeof *seconds) return false;
    // A new session, or the app coming forward, ends the wait.
    for (uint32_t s = 0; s < seconds[wait]; s++) {
      if (is_cancelled(q) || aza_cancelled(cancel)) return false;
      if (aza_wait(q->go_on, cancel, 1000)) break;
    }
  }
}

// ---- one after the other --------------------------------------------------------------------------

static StreamId take_next(StreamQueueing *q) {
  pthread_mutex_lock(&q->lock);
  q->progress = 0;
  q->current = q->first < q->line->count ? q->line->ids[q->first++] : 0;
  q->cancelled = false;
  if (!q->started) q->started = aza_ticks_ms();
  if (!q->current) {
    q->done = q->total = 0;
    q->started = 0;
    q->running = false;
    put_line(q, &(StreamIds){0});
  }
  StreamId next = q->current;
  pthread_mutex_unlock(&q->lock);
  return next;
}

static bool run_downloads(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  StreamQueueing *q = core->queueing;
  for (;;) {
    StreamId id = take_next(q);
    tell(q);
    stream_feeds_moved(core, STREAM_FEEDS_COMING);
    if (!id) return true;
    AzaBuf name = {0};
    bool good = bring_patiently(core, id, &name, ask->cancel);
    // The app is going: it's fetched the next time.
    if (aza_cancelled(ask->cancel) && !good) return true;
    pthread_mutex_lock(&q->lock);
    bool cancelled = q->cancelled;
    q->current = 0;
    q->progress = 0;
    q->done++;
    pthread_mutex_unlock(&q->lock);
    if (cancelled) {
      if (good) stream_drop_kept(core, name.at);
    } else {
      stream_library_keep(core->lib, id, good ? name.at : NULL);
    }
    if (!good && !cancelled) {
      AzaArena arena = {0};
      StreamTrack track;
      bool known = stream_library_track(core->lib, &arena, id, &track);
      stream_say(core, "Couldn’t download “%s”", known ? track.title : "");
      aza_arena_free(&arena);
    }
    aza_free(&name);
  }
}

static void enqueue(StreamCore *core, const StreamId *ids, size_t count) {
  StreamQueueing *q = core->queueing;
  pthread_mutex_lock(&q->lock);
  StreamIds all = waiting(q);
  size_t had = all.count;
  for (size_t i = 0; i < count; i++) {
    if (ids[i] == q->current) q->cancelled = false;
    else AZA_PUSH(&all, ids[i]);
  }
  put_line(q, &all);
  q->total += q->line->count - (uint32_t)had;
  bool start = q->line->count && !q->running;
  if (start) q->running = true;
  pthread_mutex_unlock(&q->lock);
  tell(q);
  if (start) stream_go(core, run_downloads);
}

typedef struct {
  StreamList list;
} Songs;

typedef struct {
  const StreamId *ids;
  size_t count;
  AzaArena arena;
  StreamTexts names;
  bool coming;                 // only those that aren't here yet
} Notes;

static bool note_wanted(AzaDb *db, void *context) {
  const Notes *its = context;
  for (size_t i = 0; i < its->count; i++) SQL_RUN(db, "UPDATE tracks SET kept = '' WHERE id = ?1 AND kept IS NULL", v_id(its->ids[i]));
  return aza_db_good(db);
}

// Queues songs that aren't here yet and can be: Spotify's, and your files on other devices.
static bool download(StreamAsk *ask, AzaError *error) {
  StreamCore *core = ask->core;
  StreamTrackList songs = {0};
  StreamIds ids = {0};
  if (!stream_songs_or_fetch(core, &STREAM_WITH(Songs, ask)->list, &songs, ask->cancel, error)) return false;
  bool only_spotify = true;
  for (size_t i = 0; i < songs.count; i++) {
    const StreamTrack *track = songs.items[i];
    if (track->downloaded || !(track->remote || aza_starts(stream_str(track->id), AZA_STR("spotify:track:")))) continue;
    only_spotify = only_spotify && track->source == STREAM_SPOTIFY;
    AZA_PUSH(&ids, track->id);
  }
  bool good = !ids.count || !only_spotify || stream_has_login(core) || stream_fail_signed_out(error);
  if (good) {
    stream_library_write(core->lib, note_wanted, &(Notes){.ids = ids.items, .count = ids.count});
    enqueue(core, ids.items, ids.count);
  }
  stream_drop_tracks(&songs);
  free(ids.items);
  return good;
}

StreamTicket stream_download(StreamCore *core, StreamList songs, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Songs));
  STREAM_WITH(Songs, ask)->list = stream_put_list(&ask->arena, songs);
  return stream_ask_go(ask, download);
}

static bool forget_kept(AzaDb *db, void *context) {
  Notes *its = context;
  for (size_t i = 0; i < its->count; i++) {
    AzaValue id = v_id(its->ids[i]);
    AzaStr name = aza_one_str(db, &its->arena, "SELECT kept FROM tracks WHERE id = ?1", "s", id.bytes);
    if (its->coming && name.length) continue;  // it came just now
    if (name.length) AZA_PUSH(&its->names, name);
    SQL_RUN(db, "UPDATE tracks SET kept = NULL WHERE id = ?1 AND kept IS NOT NULL", id);
  }
  return aza_db_good(db);
}

// Takes songs off the queue, and off this device; they still stream.
static void remove_downloads(StreamCore *core, const StreamIds *gone, bool coming) {
  StreamQueueing *q = core->queueing;
  StreamIds copy = {0};
  for (size_t i = 0; i < gone->count; i++) AZA_PUSH(&copy, gone->items[i]);
  const Line *those = make_line(&copy);
  pthread_mutex_lock(&q->lock);
  StreamIds all = waiting(q);
  size_t kept = 0;
  for (size_t i = 0; i < all.count; i++) {
    if (!waits(those, 0, all.items[i])) all.items[kept++] = all.items[i];
  }
  q->total -= (uint32_t)(all.count - kept);
  all.count = kept;
  put_line(q, &all);
  if (q->current && waits(those, 0, q->current)) q->cancelled = true;
  pthread_mutex_unlock(&q->lock);
  aza_snap_drop(those);
  Notes notes = {.ids = gone->items, .count = gone->count, .coming = coming};
  stream_library_write(core->lib, forget_kept, &notes);
  for (size_t i = 0; i < notes.names.count; i++) stream_drop_kept(core, notes.names.items[i].at);
  free(notes.names.items);
  aza_arena_free(&notes.arena);
  tell(q);
}

static bool remove_these(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamTrackList songs = {0};
  StreamIds ids = {0};
  stream_all_songs(ask->core, &STREAM_WITH(Songs, ask)->list, &(StreamOrder){0}, &songs, NULL);
  for (size_t i = 0; i < songs.count; i++) AZA_PUSH(&ids, songs.items[i]->id);
  remove_downloads(ask->core, &ids, false);
  stream_drop_tracks(&songs);
  free(ids.items);
  return true;
}

void stream_remove_download(StreamCore *core, StreamList songs) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Songs));
  ask->quiet = true;
  STREAM_WITH(Songs, ask)->list = stream_put_list(&ask->arena, songs);
  stream_ask_in_order(ask, remove_these);
}

static bool stop_these(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamQueueing *q = ask->core->queueing;
  StreamTrackList songs = {0};
  StreamIds ids = {0};
  stream_all_songs(ask->core, &STREAM_WITH(Songs, ask)->list, &(StreamOrder){0}, &songs, NULL);
  pthread_mutex_lock(&q->lock);
  for (size_t i = 0; i < songs.count; i++) {
    StreamId id = songs.items[i]->id;
    if (id == q->current || waits(q->line, q->first, id)) AZA_PUSH(&ids, id);
  }
  pthread_mutex_unlock(&q->lock);
  remove_downloads(ask->core, &ids, true);
  stream_drop_tracks(&songs);
  free(ids.items);
  return true;
}

void stream_stop_download(StreamCore *core, StreamList songs) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Songs));
  ask->quiet = true;
  STREAM_WITH(Songs, ask)->list = stream_put_list(&ask->arena, songs);
  stream_ask_in_order(ask, stop_these);
}

static bool stop_all(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamQueueing *q = ask->core->queueing;
  pthread_mutex_lock(&q->lock);
  StreamIds all = waiting(q);
  if (q->current) AZA_PUSH(&all, q->current);
  pthread_mutex_unlock(&q->lock);
  remove_downloads(ask->core, &all, true);
  free(all.items);
  return true;
}

void stream_stop_downloads(StreamCore *core) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, 0);
  ask->quiet = true;
  stream_ask_in_order(ask, stop_all);
}

static bool read_wanted(AzaDb *db, void *context) {
  StreamIds *ids = context;
  AzaQuery *query = aza_query(db, "SELECT id FROM tracks WHERE kept = '' ORDER BY n", "");
  while (aza_next(query)) AZA_PUSH(ids, stream_id_str(aza_col_str(query, 0)));
  return aza_db_good(db);
}

// Those asked for before the app was gone.
void stream_resume_downloads(StreamCore *core) {
  StreamIds left = {0};
  stream_library_read(core->lib, read_wanted, &left);
  if (left.count) enqueue(core, left.items, left.count);
  free(left.items);
}

void stream_downloads_go_on(StreamCore *core) {
  aza_raise(core->queueing->go_on);
}

StreamQueueing *stream_queueing_new(StreamCore *core) {
  StreamQueueing *q = AZA_NEW(StreamQueueing);
  q->core = core;
  q->go_on = aza_signal_new();
  q->line = make_line(&(StreamIds){0});
  pthread_mutex_init(&q->lock, NULL);
  Held *held = aza_snap_new(sizeof *held, NULL);
  held->line = aza_snap_hold(q->line);
  aza_snap_also(held, held->line);
  aza_publish(&q->place, held);
  return q;
}

void stream_queueing_free(StreamQueueing *q) {
  aza_publish(&q->place, NULL);
  aza_snap_drop(q->line);
  aza_signal_free(q->go_on);
  pthread_mutex_destroy(&q->lock);
  free(q);
}
