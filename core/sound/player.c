// The transport: what plays, and where it is.
//
// One thread decodes the queue into the output, song after song, about ten seconds ahead of what is heard;
// another sleeps until the next thing that matters (a song begins, counts as heard, ends) and tells the app.
// Which song is audible, and where, comes from the device's own count of frames. While music plays neither
// wakes more than once every few seconds, and paused never.
//
// What the app asks for is done on its own thread, under a lock that is never held for long: what a hundred
// thousand songs make long is done by the second thread, with a piece of the queue nobody changes meanwhile.
#include <os/lock.h>
#include <stdlib.h>

#include "hand.h"
#include "inside.h"
#include "mix.h"
#include "output.h"
#include "queue.h"

enum {
  PREPARE_MS = 1 << 17,  // so long before a song ends the next is fetched
  PATIENCE_MS = 512,     // silence for so long is said to be waiting
  GIVE_UP_MS = 1 << 15,  // without a way to the song and with nothing left to hear, it's paused after this
  MIX_MS = 40000,        // so much of a song's end, and of the next one's start, is looked at to put them together
  MIX_LEAST_MS = 90000,  // a song shorter than this is played as it is
  FAILURES = 5,          // songs in a row that can't be played before it stops
};

// Sound from `frame` on is this song, from `ms`.
typedef struct {
  uint64_t frame;
  uint32_t key;
  uint32_t ms;
  bool whole;  // all of it is decoded: what comes after this means it was heard to its end
  uint64_t song;  // `ms`, to the frame, in frames of the device's
  bool resumed;  // it's the song before going on, after what followed was changed
  uint64_t mixed;  // written behind a song whose end was kept: until here there's only that song. 0: it isn't
} Segment;

// The end of a song, kept until it was heard: when what follows is changed, the song goes on from here, and nobody has to be asked
// for it again. Counted.
typedef struct {
  uint32_t key;
  uint64_t song;  // where in it this begins
  size_t count;
  double beat;
  float *stereo;
} Tail;

// What was heard of the song playing, over jumps and pauses.
typedef struct {
  uint32_t key;  // 0: none
  uint64_t before;  // in earlier segments, and in this one
  uint64_t here;
  int64_t began;
  bool counted;
  bool scrobbled;
  uint32_t prepared;  // the key of the next song, once it was fetched; another may take its place
} Heard;

// What the decoder is to do next.
typedef struct {
  bool there;
  uint64_t generation;
  uint32_t key;
  uint32_t ms;
  AzaCancel *cancel;
  const Tail *tail;  // the song's end is here: from `from` on
  size_t from;
} Job;

// What the clock's thread has to tell of when it next wakes.
typedef struct {
  bool songs;    // the queue's songs changed
  bool shown;    // or only which of them are next
  bool place;
  bool changed;
} Todo;

struct StreamPlaying {
  Output output;
  Hand *hand;
  StreamSupply supply;
  void (*tell)(void *context, const StreamEvent *event);
  void *context;
  _Atomic bool mixing;       // songs into each other
  uint64_t resumed;  // the frame a pause ended at
  _Atomic uint32_t latency;  // from the device's buffers to the ear, in ms: long over AirPlay
  AzaPlace player;
  AzaPlace shown;

  os_unfair_lock lock;  // for all that follows
  Queue queue;
  StreamStatus status;
  AZA_LIST(Segment) segments;
  uint32_t rest;      // where it stands while nothing of it is buffered
  uint32_t feeding;   // the song being decoded, by its key; 0 when there's nobody decoding
  bool over;          // that is the next, and the song last written is decoded to its end: also when it is the same again
  bool done;          // everything there is has been decoded
  bool held;          // the end of the last song written is kept back to be mixed
  const Tail *tail;   // of the song last written, once all of it is
  uint32_t resumes;   // the song that goes on when it's fed next, or 0
  bool again;         // the queue was changed where it can't be followed yet
  uint32_t told_key;  // the segment last told of
  uint64_t told_frame;
  Heard heard;
  bool waiting;
  uint64_t sleeps_at;  // in ticks, or 0
  int64_t sleeps_when; // the same as Unix time, to be shown
  uint32_t sleeps_after;  // the song it pauses after, or 0
  bool sleeps_now;        // which is over
  Job job;
  AzaCancel *cancel;             // of what's being decoded
  AZA_LIST(AzaCancel *) stale;   // to be cancelled once the lock is let go of
  Todo todo;
  AZA_LIST(StreamEvent) events;  // in order; their songs held, their texts ours

  _Atomic bool closing;
  AzaSignal *work;  // for the decoder
  AzaSignal *bell;  // for the clock
  AzaThread *decoder;
  AzaThread *clock;
};

// ---- the lock -------------------------------------------------------------------------------------

static void enter(StreamPlaying *playing) {
  os_unfair_lock_lock(&playing->lock);
}

// What waits for the network may do anything when it's told to stop, so it's told without the lock.
static void leave(StreamPlaying *playing) {
  AzaCancel **stale = playing->stale.items;
  size_t count = playing->stale.count;
  playing->stale.items = NULL;
  playing->stale.count = 0;
  playing->stale.room = 0;
  os_unfair_lock_unlock(&playing->lock);
  for (size_t i = 0; i < count; i++) {
    aza_cancel(stale[i]);
    aza_cancel_drop(stale[i]);
  }
  free(stale);
}

// ---- where it is ----------------------------------------------------------------------------------

static const Segment *audible(const StreamPlaying *playing, uint64_t played) {
  for (size_t i = playing->segments.count; i-- > 0;) {
    if (playing->segments.items[i].frame <= played) return &playing->segments.items[i];
  }
  return NULL;
}

static uint32_t position(StreamPlaying *playing) {
  uint64_t played = output_played(&playing->output);
  const Segment *segment = audible(playing, played);
  if (!segment) return playing->rest;
  uint64_t ms = segment->ms + (played - segment->frame) * 1000 / output_rate(&playing->output);
  const Entry *entry = queue_current(&playing->queue);
  uint32_t end = entry && entry->track->duration_ms ? entry->track->duration_ms : UINT32_MAX;
  return ms < end ? (uint32_t)ms : end;
}

// What reaches the ear now. The device takes sound in pieces, some time before it's heard: of the last piece only as much is counted as there was time
// for since, so that the place moves evenly. It never goes back behind where playing was taken up, by a pause that ended or a jump.
static uint32_t position_heard(StreamPlaying *playing) {
  uint32_t ms = position(playing);
  uint64_t late = atomic_load_explicit(&playing->latency, memory_order_relaxed);
  if (playing->status != STREAM_PLAYING || !late) return ms;
  uint64_t played = output_played(&playing->output), rate = output_rate(&playing->output);
  late += output_piece_left(&playing->output) * 1000 / rate;
  uint64_t since = played > playing->resumed ? (played - playing->resumed) * 1000 / rate : 0;
  if (late > since) late = since;
  const Segment *segment = audible(playing, played);
  uint32_t least = segment && segment->ms < ms ? segment->ms : ms;  // nothing of it was taken yet: where it was asked to be
  return ms > late && ms - late > least ? (uint32_t)(ms - late) : least;
}

uint32_t stream_playing_position(const StreamPlaying *constant) {
  StreamPlaying *playing = (StreamPlaying *)constant;
  enter(playing);
  uint32_t ms = position_heard(playing);
  leave(playing);
  return ms;
}

const AzaPlace *stream_playing_state(const StreamPlaying *playing) {
  return &playing->player;
}

const AzaPlace *stream_playing_queue(const StreamPlaying *playing) {
  return &playing->shown;
}

static const StreamTrack *shown_track(StreamPlayer *player, const Entry *entry) {
  if (!entry) return NULL;
  aza_snap_also(player, aza_snap_hold(entry->track));
  return entry->track;
}

static void publish(StreamPlaying *playing) {
  const Queue *queue = &playing->queue;
  StreamPlayer *player = aza_snap_new(sizeof(StreamPlayer), NULL);
  player->status = playing->status;
  player->waiting = playing->waiting;
  player->shuffle = queue->shuffle;
  player->repeat = queue->repeat;
  player->track = shown_track(player, queue_current(queue));
  player->before = shown_track(player, queue->current ? queue_entry(queue, queue->current - 1) : NULL);
  player->after = shown_track(player, queue_entry(queue, queue_skip(queue)));
  player->position_ms = position_heard(playing);
  player->at_ms = aza_now_ms();
  player->context_title = queue->title;
  player->context_id = queue->context;
  player->sleeps_at = playing->sleeps_after ? STREAM_AFTER_SONG : playing->sleeps_when;
  aza_snap_also(player, aza_snap_hold(queue->title));
  aza_publish(&playing->player, player);
}

// Shows how it is now, and has the clock tell the rest.
static void changed(StreamPlaying *playing) {
  publish(playing);
  playing->todo.shown = true;
  playing->todo.place = true;
  playing->todo.changed = true;
  aza_raise(playing->bell);
}

// ---- what was heard --------------------------------------------------------------------------------

static void note(StreamPlaying *playing, StreamEventKind kind, const StreamTrack *track) {
  StreamEvent event = {.kind = kind, .track = aza_snap_hold(track), .began = playing->heard.began};
  AZA_PUSH(&playing->events, event);
}

static void forget_tail(StreamPlaying *playing) {
  aza_snap_drop(playing->tail);
  playing->tail = NULL;
}

static void sooner(uint64_t *due, uint64_t frames) {
  if (frames < *due) *due = frames;
}

// Answers whether so much was heard for the first time; if not yet, `due` is when.
static bool reaches(bool *done, uint64_t heard, uint64_t at, uint64_t rate, uint64_t *due) {
  if (*done) return false;
  if (heard < at) {
    sooner(due, (at - heard) * rate / 1000);
    return false;
  }
  *done = true;
  return true;
}

static void note_finished(StreamPlaying *playing, const Segment *segment) {
  const Entry *entry = queue_entry(&playing->queue, queue_index(&playing->queue, segment->key));
  if (segment->whole && entry) note(playing, STREAM_EVENT_FINISHED, entry->track);
}

// Another song is heard, or the same from another place.
static void begin_hearing(StreamPlaying *playing, Segment now) {
  Heard *heard = &playing->heard;
  // From one song into the next, or into itself again, and not by a jump.
  if (playing->told_key && !now.resumed && playing->sleeps_after) playing->sleeps_now = true;
  if (playing->tail && playing->tail->key != now.key) forget_tail(playing);
  playing->told_key = now.key;
  playing->told_frame = now.frame;
  // The same song from its start again, once it counted, is another play.
  bool again = heard->key == now.key && !(now.ms <= 1 && heard->counted);
  if (again) {
    heard->before += heard->here;
    heard->here = 0;
  } else {
    *heard = (Heard){.key = now.key, .began = aza_now_ms() / 1000};
  }
  size_t index = queue_index(&playing->queue, now.key);
  if (index != QUEUE_NONE) playing->queue.current = index;
  size_t past = 0;
  while (past < playing->segments.count && playing->segments.items[past].frame < now.frame) note_finished(playing, &playing->segments.items[past++]);
  playing->segments.count -= past;
  memmove(playing->segments.items, playing->segments.items + past, playing->segments.count * sizeof(Segment));
  const Entry *entry = queue_current(&playing->queue);
  if (entry && !again) note(playing, STREAM_EVENT_BEGAN, entry->track);
  playing->todo.shown = true;
  playing->todo.changed = true;
}

// Counts what was heard of the song up to now. Answers where that is, or NULL when it's none; `due` is when
// more is to be told.
static const Segment *listen(StreamPlaying *playing, uint64_t *due) {
  uint64_t rate = output_rate(&playing->output);
  uint64_t played = output_played(&playing->output);
  const Segment *segment = audible(playing, played);
  if (!segment) return NULL;
  if (playing->told_key != segment->key || playing->told_frame != segment->frame) begin_hearing(playing, *segment);
  segment = audible(playing, played);
  const Entry *entry = queue_current(&playing->queue);
  Heard *heard = &playing->heard;
  heard->here = (played - segment->frame) * 1000 / rate;
  if (!entry) return NULL;
  uint64_t length = entry->track->duration_ms;
  uint64_t all = heard->before + heard->here;
  uint64_t enough = length / 2 + 1 < 10000 ? length / 2 + 1 : 10000;
  uint64_t half = length / 2 < 240000 ? length / 2 : 240000;
  if (reaches(&heard->counted, all, enough, rate, due)) note(playing, STREAM_EVENT_COUNTED, entry->track);
  if (length > 30000 && reaches(&heard->scrobbled, all, half, rate, due)) note(playing, STREAM_EVENT_HEARD, entry->track);
  return segment;
}

// ---- transport ------------------------------------------------------------------------------------

static void stop_decoding(StreamPlaying *playing) {
  if (playing->cancel) AZA_PUSH(&playing->stale, playing->cancel);
  playing->cancel = NULL;
  playing->job.there = false;
  aza_snap_drop(playing->job.tail);
  playing->job.tail = NULL;
}

static void feed(StreamPlaying *playing, uint64_t generation, uint32_t key, uint32_t ms) {
  stop_decoding(playing);
  playing->held = false;
  playing->resumes = 0;
  playing->again = false;
  playing->over = false;
  playing->feeding = key;
  playing->done = false;
  output_set_complete(&playing->output, false);
  playing->cancel = aza_cancel_new(NULL);
  playing->job = (Job){.there = true, .generation = generation, .key = key, .ms = ms, .cancel = playing->cancel};
  aza_raise(playing->work);
}

static void stay_awake(StreamPlaying *playing) {
  playing->sleeps_at = 0;
  playing->sleeps_when = 0;
  playing->sleeps_after = 0;
  playing->sleeps_now = false;
}

// Starts a song at `ms`, throwing away what's buffered.
static void start(StreamPlaying *playing, size_t index, uint32_t ms, bool on) {
  // Up to here it was heard, also when the clock didn't look since.
  listen(playing, &(uint64_t){0});
  uint64_t generation = output_flush(&playing->output);
  forget_tail(playing);
  playing->segments.count = 0;
  playing->queue.current = index;
  playing->rest = ms;
  playing->waiting = false;
  playing->told_key = 0;
  playing->sleeps_now = false;
  if (on && playing->sleeps_at && aza_ticks_ms() >= playing->sleeps_at) stay_awake(playing);
  if (playing->sleeps_after) playing->sleeps_after = queue_entry(&playing->queue, index)->key;  // whichever is this song now
  playing->status = on ? STREAM_PLAYING : STREAM_PAUSED;
  feed(playing, generation, queue_entry(&playing->queue, index)->key, ms);
  output_set_playing(&playing->output, on);
}

static void stop(StreamPlaying *playing) {
  stay_awake(playing);
  forget_tail(playing);
  output_flush(&playing->output);
  output_set_playing(&playing->output, false);
  stop_decoding(playing);
  playing->segments.count = 0;
  playing->status = STREAM_STOPPED;
  playing->rest = 0;
  playing->feeding = 0;
  playing->done = false;
  playing->waiting = false;
}

// Where a song starts when nothing says otherwise. The app is asked without the lock; `index` is where the song
// is after that, or `QUEUE_NONE` if somebody took it out meanwhile.
static uint32_t left_at(StreamPlaying *playing, size_t *index) {
  if (!playing->supply.starts_at) return 0;
  const Entry *entry = queue_entry(&playing->queue, *index);
  const StreamTrack *track = aza_snap_hold(entry->track);
  uint32_t key = entry->key;
  leave(playing);
  uint32_t ms = playing->supply.starts_at(playing->supply.context, track);
  enter(playing);
  aza_snap_drop(track);
  *index = queue_index_near(&playing->queue, key, *index);
  return ms;
}

static void go(StreamPlaying *playing, size_t index, uint32_t ms, bool on) {
  if (!queue_entry(&playing->queue, index)) return stop(playing);
  if (ms == 0) ms = left_at(playing, &index);
  if (index != QUEUE_NONE) start(playing, index, ms, on);
}

static void pause_now(StreamPlaying *playing) {
  if (playing->status != STREAM_PLAYING) return;
  playing->status = STREAM_PAUSED;
  playing->waiting = false;
  output_set_playing(&playing->output, false);
  changed(playing);
}

static void follow(StreamPlaying *playing);

void stream_playing_sleep_in(StreamPlaying *playing, uint32_t ms) {
  enter(playing);
  const Entry *entry = queue_current(&playing->queue);
  stay_awake(playing);
  if (ms == STREAM_AFTER_SONG) {
    playing->sleeps_after = entry ? entry->key : 0;
    if (entry && playing->status != STREAM_STOPPED) follow(playing);  // it is to be heard out, not mixed
  } else if (ms) {
    playing->sleeps_at = aza_ticks_ms() + ms;
    playing->sleeps_when = aza_now_ms() + ms;
  }
  changed(playing);
  leave(playing);
}

static void resume_now(StreamPlaying *playing) {
  if (playing->status == STREAM_PLAYING) return;
  // It fell asleep already, while it was paused.
  if (playing->sleeps_at && aza_ticks_ms() >= playing->sleeps_at) stay_awake(playing);
  bool paused = playing->status == STREAM_PAUSED;
  if (paused && (playing->feeding || output_pending(&playing->output) > 0)) {
    playing->status = STREAM_PLAYING;
    playing->resumed = output_played(&playing->output);
    output_set_playing(&playing->output, true);
  } else if (playing->queue.songs->count == 0) {
    return;
  } else {
    go(playing, playing->queue.current, paused ? position(playing) : 0, true);
  }
  changed(playing);
}

void stream_playing_toggle(StreamPlaying *playing) {
  enter(playing);
  (playing->status == STREAM_PLAYING ? pause_now : resume_now)(playing);
  leave(playing);
}

void stream_playing_pause(StreamPlaying *playing) {
  enter(playing);
  pause_now(playing);
  leave(playing);
}

void stream_playing_resume(StreamPlaying *playing) {
  enter(playing);
  resume_now(playing);
  leave(playing);
}

static void jump_to(StreamPlaying *playing, size_t index) {
  go(playing, index, 0, true);
  changed(playing);
}

void stream_playing_next(StreamPlaying *playing) {
  enter(playing);
  jump_to(playing, queue_skip(&playing->queue));
  leave(playing);
}

// The song before, wherever this one is.
void stream_playing_back(StreamPlaying *playing) {
  enter(playing);
  size_t at = playing->queue.current;
  jump_to(playing, at ? at - 1 : 0);
  leave(playing);
}

// The start of the song, or the one before within its first three seconds.
void stream_playing_previous(StreamPlaying *playing) {
  enter(playing);
  size_t at = playing->queue.current;
  jump_to(playing, at && position(playing) <= 3000 ? at - 1 : at);
  leave(playing);
}

void stream_playing_seek(StreamPlaying *playing, uint32_t ms) {
  enter(playing);
  const Entry *entry = queue_current(&playing->queue);
  if (entry) {
    uint32_t last = entry->track->duration_ms > 1 ? entry->track->duration_ms - 1 : 1;
    if (ms > last) ms = last;
    // Not 0, which means wherever an episode was left.
    start(playing, playing->queue.current, ms ? ms : 1, playing->status == STREAM_PLAYING);
    changed(playing);
  }
  leave(playing);
}

// ---- in the hand

void stream_playing_take(StreamPlaying *playing, StreamGrip how) {
  enter(playing);
  const Entry *entry = playing->status == STREAM_PLAYING ? queue_current(&playing->queue) : NULL;
  const StreamTrack *track = entry ? aza_snap_hold(entry->track) : NULL;
  uint32_t ms = position_heard(playing);
  leave(playing);
  if (track) hand_take(playing->hand, track, how, ms);
  aza_snap_drop(track);
}

uint32_t stream_playing_move_to(StreamPlaying *playing, uint32_t ms) {
  return hand_holds(playing->hand) ? hand_move(playing->hand, ms) : ms;
}

void stream_playing_let_go(StreamPlaying *playing, bool there, uint32_t ms) {
  bool held = hand_holds(playing->hand);
  if (there) stream_playing_seek(playing, held ? hand_at(playing->hand) : ms);
  if (held) hand_let_go(playing->hand, there);
}

void stream_playing_jump(StreamPlaying *playing, uint64_t key) {
  enter(playing);
  size_t index = queue_index(&playing->queue, key);
  if (index != QUEUE_NONE) jump_to(playing, index);
  leave(playing);
}

// What's buffered at another rate is decoded again, so it plays at the right pitch.
void stream_playing_set_device(StreamPlaying *playing, uint32_t rate, uint32_t latency_ms) {
  atomic_store_explicit(&playing->latency, latency_ms, memory_order_relaxed);
  if (rate == 0 || output_rate(&playing->output) == rate) return;
  enter(playing);
  uint32_t ms = position(playing);
  bool buffered = playing->feeding || output_pending(&playing->output) > 0;
  output_set_rate(&playing->output, rate);
  if (buffered && playing->status != STREAM_STOPPED) start(playing, playing->queue.current, ms ? ms : 1, playing->status == STREAM_PLAYING);
  publish(playing);
  leave(playing);
}

// ---- the queue ------------------------------------------------------------------------------------

static uint32_t key_at(const StreamPlaying *playing, size_t index) {
  const Entry *entry = queue_entry(&playing->queue, index);
  return entry ? entry->key : 0;
}

static void go_on(StreamPlaying *playing, uint64_t generation, uint32_t key) {
  if (key) {
    feed(playing, generation, key, 0);
    return;
  }
  stop_decoding(playing);
  playing->held = false;
  playing->feeding = 0;
  playing->done = true;
  output_set_complete(&playing->output, true);
  aza_raise(playing->bell);
}

// A song goes on by itself from its frame `song`, in place of all from `frame` on.
static void go_back_to(StreamPlaying *playing, uint64_t frame, uint32_t key, uint64_t song) {
  uint64_t rate = output_rate(&playing->output);
  uint32_t ms = (uint32_t)(song * 1000 / rate);
  const Tail *tail = playing->tail && playing->tail->key == key && song >= playing->tail->song ? aza_snap_hold(playing->tail) : NULL;
  // Without its end it's decoded once more, from a whole ms on, and a hair earlier: nobody hears where.
  uint64_t early = tail ? 0 : song - (ms * rate + 500) / 1000;
  feed(playing, output_cut_from(&playing->output, frame > early ? frame - early : frame), key, ms ? ms : 1);
  playing->resumes = key;
  playing->job.tail = tail;
  if (tail) playing->job.from = song - tail->song < tail->count ? (size_t)(song - tail->song) : tail->count;
}

// The song last written does.
static void go_back(StreamPlaying *playing, uint64_t frame) {
  Segment last = playing->segments.items[playing->segments.count - 1];
  go_back_to(playing, frame, last.key, last.song + (frame > last.frame ? frame - last.frame : 0));
}

// What comes after a cut the device hasn't reached: another cut takes all of it away, wherever it is meant to begin. So that
// is where the song goes on from then.
static bool cut_again(StreamPlaying *playing, size_t newer) {
  if (newer >= playing->segments.count) return false;
  Segment first = playing->segments.items[newer];
  playing->segments.count = newer;
  if (first.resumed) go_back_to(playing, first.frame, first.key, first.song);
  else feed(playing, output_cut_from(&playing->output, first.frame), first.key, first.ms);
  return true;
}

// Checks what's decoded after the audible song against the queue.
static void follow(StreamPlaying *playing) {
  const Queue *queue = &playing->queue;
  Output *output = &playing->output;
  uint64_t played = output_played(output);
  const Segment *now = audible(playing, played);
  size_t at = now ? queue_index(queue, now->key) : queue->current;
  size_t count = playing->segments.count;
  size_t ahead = 0;
  while (ahead < count && playing->segments.items[ahead].frame <= played) ahead++;
  // With nothing audible yet, the first segment is the current song itself.
  if (ahead == 0 && count) ahead = 1;
  uint64_t cut = output_cut_end(output);
  size_t newer = cut ? ahead : count;
  while (newer < count && playing->segments.items[newer].frame < cut) newer++;
  for (size_t i = ahead; i < count; i++) {
    Segment segment = playing->segments.items[i];
    if (segment.resumed) continue;
    size_t next = at == QUEUE_NONE ? QUEUE_NONE : queue_after(queue, at);
    uint32_t key = key_at(playing, next);
    // One that is to be heard out isn't mixed after all, though the next is right.
    bool alone = i > 0 && playing->sleeps_after && playing->segments.items[i - 1].key == playing->sleeps_after && segment.mixed > played && segment.frame > segment.mixed;
    if (key == segment.key && !alone) {
      at = next;
      continue;
    }
    if (newer < i) {
      cut_again(playing, newer);
      return;
    }
    playing->segments.count = i;
    if (segment.mixed > played && i > 0) {
      // Not into this one after all: the song before goes on from where it was still itself.
      uint64_t written = output_written(output);
      go_back(playing, segment.mixed < written ? segment.mixed : written);
      return;
    }
    if (segment.mixed && segment.frame > output_written(output)) {
      // They play together already, and it isn't written yet up to where this one takes over: once it is, this is looked at again.
      playing->segments.count = count;
      playing->again = true;
      return;
    }
    go_on(playing, output_cut_from(output, segment.frame), key);
    return;
  }
  uint32_t next = key_at(playing, at == QUEUE_NONE ? QUEUE_NONE : queue_after(queue, at));
  if (playing->feeding) {
    // The one being fetched, of which there's nothing yet.
    bool begun = count == 0 || (playing->segments.items[count - 1].key == playing->feeding && !playing->over);
    bool alone = playing->held && playing->sleeps_after && count && playing->segments.items[count - 1].key == playing->sleeps_after;
    if (begun || (next == playing->feeding && !alone)) return;
    uint64_t written = output_written(output);
    if (cut_again(playing, newer)) return;
    if (playing->held) go_back(playing, written);
    else go_on(playing, output_cut_from(output, written), next);
  } else if (playing->done && next) {
    go_on(playing, output_generation(output), next);
  }
}

// After every change of the queue: what's decoded already of a song that isn't next any more is left out,
// however close it is.
static void edited(StreamPlaying *playing) {
  if (playing->status != STREAM_STOPPED) follow(playing);
  publish(playing);
  playing->todo.songs = true;
  playing->todo.changed = true;
  aza_raise(playing->bell);
}

void stream_playing_set_shuffle(StreamPlaying *playing, bool on) {
  enter(playing);
  queue_set_shuffle(&playing->queue, on);
  edited(playing);
  leave(playing);
}

void stream_playing_set_repeat(StreamPlaying *playing, bool on) {
  enter(playing);
  playing->queue.repeat = on;
  playing->queue.version++;
  edited(playing);
  leave(playing);
}

void stream_playing_remove(StreamPlaying *playing, const uint64_t *keys, size_t count) {
  enter(playing);
  queue_remove(&playing->queue, keys, count);
  edited(playing);
  leave(playing);
}

void stream_playing_move(StreamPlaying *playing, uint64_t key, uint64_t before) {
  enter(playing);
  queue_move(&playing->queue, key, before);
  edited(playing);
  leave(playing);
}

void stream_playing_clear_added(StreamPlaying *playing) {
  enter(playing);
  queue_clear_added(&playing->queue);
  edited(playing);
  leave(playing);
}

void stream_playing_play(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count, size_t start_at, const char *title, StreamId context, bool shuffle) {
  if (count == 0) return;
  Made made = made_of(tracks, count, start_at, title, context, shuffle);
  enter(playing);
  queue_set(&playing->queue, &made);
  go(playing, playing->queue.current, 0, true);
  playing->todo.songs = true;
  changed(playing);
  leave(playing);
}

static void add(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count, void (*how)(Queue *queue, Made *made)) {
  Made made = made_of(tracks, count, 0, NULL, 0, false);
  enter(playing);
  how(&playing->queue, &made);
  edited(playing);
  leave(playing);
}

void stream_playing_play_next(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count) {
  add(playing, tracks, count, queue_play_next);
}

void stream_playing_play_later(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count) {
  add(playing, tracks, count, queue_play_later);
}

void stream_playing_add_autoplay(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count) {
  add(playing, tracks, count, queue_add_autoplay);
}

// Opens on the song the app was left on, paused where it was.
void stream_playing_restore(StreamPlaying *playing, AzaStr saved, uint32_t index, uint32_t ms, const StreamTrack *(*track)(void *context, StreamId id), void *context) {
  Made made;
  if (!made_from(saved, index, track, context, &made)) return;
  enter(playing);
  queue_set(&playing->queue, &made);
  playing->queue.repeat = made.repeat;
  if (playing->queue.songs->count) {
    playing->rest = ms;
    playing->status = STREAM_PAUSED;
  }
  publish(playing);
  playing->todo.shown = true;
  aza_raise(playing->bell);
  leave(playing);
}

void stream_playing_cue(StreamPlaying *playing, const StreamTrack *track, uint32_t ms) {
  Made made = made_of(&track, 1, 0, NULL, 0, false);
  enter(playing);
  if (playing->status != STREAM_PLAYING) {
    stop(playing);
    queue_set(&playing->queue, &made);
    made = (Made){0};
    playing->status = STREAM_PAUSED;
    playing->rest = ms;
    playing->told_key = 0;
    playing->todo.songs = true;
    changed(playing);
  }
  leave(playing);
  if (made.songs) {
    aza_snap_drop(track);
    free(made.songs);
  }
}

// ---- autoplay -------------------------------------------------------------------------------------

bool stream_playing_last(StreamPlaying *playing, StreamLast *last) {
  *last = (StreamLast){0};
  enter(playing);
  Queue *queue = &playing->queue;
  const Entry *now = queue_current(queue);
  // A podcast ends where it ends.
  if (!now || queue->repeat || queue_remaining(queue) > 0 || stream_is_episode(now->track)) {
    leave(playing);
    return false;
  }
  last->key = now->key;
  if (!now->autoplay && stream_source_of(queue->context) == STREAM_SPOTIFY) last->context = queue->context;
  Reading reading = queue_read(queue);
  leave(playing);
  for (size_t i = reading.current + 1; i-- > 0 && last->heard_count < 20;) {
    const StreamTrack *track = reading.songs->items[i].track;
    last->heard[last->heard_count++] = track->id;
    if (track->source == STREAM_SPOTIFY) last->recent[last->recent_count++] = track->id;
  }
  enter(playing);
  queue_read_done(queue, &reading);
  leave(playing);
  if (!last->context && last->recent_count) last->context = last->recent[0];
  return last->heard_count > 0;
}

// ---- telling --------------------------------------------------------------------------------------

static void say(StreamPlaying *playing, const StreamEvent *event) {
  if (playing->tell) playing->tell(playing->context, event);
}

static void say_events(StreamPlaying *playing) {
  enter(playing);
  StreamEvent *events = playing->events.items;
  size_t count = playing->events.count;
  playing->events.items = NULL;
  playing->events.count = 0;
  playing->events.room = 0;
  leave(playing);
  for (size_t i = 0; i < count; i++) {
    say(playing, &events[i]);
    aza_snap_drop(events[i].track);
    free((char *)events[i].message);
  }
  free(events);
}

// Said to people: which song, then why.
static void say_failed(StreamPlaying *playing, const StreamTrack *track, const char *why) {
  AzaBuf name = {0};
  AzaBuf text = {0};
  aza_add_format(&name, "“%s”", track->title);
  if (strstr(why, name.at)) aza_add_format(&text, "Couldn’t play: %s", why);
  else aza_add_format(&text, "Couldn’t play %s: %s", name.at, why);
  aza_free(&name);
  enter(playing);
  StreamEvent event = {.kind = STREAM_EVENT_FAILED, .track = aza_snap_hold(track), .message = text.at};
  AZA_PUSH(&playing->events, event);
  leave(playing);
  aza_raise(playing->bell);
}

// ---- decoding -------------------------------------------------------------------------------------

// Frames kept back.
typedef struct {
  float *stereo;
  size_t count;
  size_t room;
} Kept;

typedef struct {
  StreamPlaying *playing;
  uint64_t generation;
  AzaCancel *cancel;
  Tone *tone;
  // Mixing. A song's end is kept back, then the start of the next, and what comes of the two is written.
  enum { FEED_THROUGH, FEED_KEEP_END, FEED_KEEP_START } how;
  uint32_t end_at;   // the ms from which this song's end is kept; 0: it isn't
  uint32_t end_key;  // whose it is
  uint64_t end_song; // and where in it that begins
  Kept end;
  const Tail *tail;  // all of it, once it is whole: from `from` on
  size_t from;
  Kept start;
  StreamBytes *bytes;  // of the song being decoded
  double beat;       // the song's own, as it was heard at its start
} Feeder;

// Where decoding got to in a song.
typedef struct {
  bool framed;     // `at` is in the file's frames, not in ms
  uint64_t at;
  uint32_t ms;
  bool begun;      // some of it was written
} Reached;

typedef enum {
  SONG_FINISHED,
  SONG_STALE,   // a jump: something else plays now
  SONG_STUCK,   // no way to the song: it stands where it got to
  SONG_FAILED,
} Ending;

static bool still(const Feeder *feeder) {
  return output_generation(&feeder->playing->output) == feeder->generation;
}

static void keep_place(void *context) {
  StreamPlaying *playing = context;
  enter(playing);
  playing->todo.place = true;
  leave(playing);
  aza_raise(playing->bell);
}

static bool keep(Kept *kept, const float *stereo, size_t frames) {
  if (kept->count + frames > kept->room) {
    kept->room = kept->room ? (kept->count + frames) * 2 : (size_t)1 << 21;
    kept->stereo = realloc(kept->stereo, kept->room * 2 * sizeof(float));
  }
  if (frames) memcpy(kept->stereo + kept->count * 2, stereo, frames * 2 * sizeof(float));
  kept->count += frames;
  return true;
}

static void forget_kept(Feeder *feeder) {
  free(feeder->end.stereo);
  free(feeder->start.stereo);
  feeder->end = feeder->start = (Kept){0};
  aza_snap_drop(feeder->tail);
  feeder->tail = NULL;
  feeder->from = 0;
  feeder->how = FEED_THROUGH;
  feeder->end_key = 0;
}

static bool through(Feeder *feeder, const float *stereo, size_t frames) {
  return output_write(&feeder->playing->output, stereo, frames, feeder->generation, keep_place, feeder->playing);
}

static void free_tail(void *tail) {
  free(((Tail *)tail)->stereo);
}

// All of the song is decoded: its end is there for whoever needs it, until it was heard.
static void end_is_whole(Feeder *feeder) {
  if (feeder->how != FEED_KEEP_END || feeder->tail) return;
  StreamPlaying *playing = feeder->playing;
  Tail *tail = aza_snap_new(sizeof *tail, free_tail);
  *tail = (Tail){.key = feeder->end_key, .song = feeder->end_song, .count = feeder->end.count, .beat = feeder->beat, .stereo = feeder->end.stereo};
  feeder->end = (Kept){0};
  feeder->tail = tail;
  enter(playing);
  if (still(feeder)) {
    forget_tail(playing);
    playing->tail = aza_snap_hold(tail);
  }
  leave(playing);
}

// The end that was kept goes out as it is. That takes as long as it lasts, and until then it's held against a change of the queue.
static bool end_as_it_is(Feeder *feeder) {
  if (feeder->how == FEED_THROUGH) return true;
  end_is_whole(feeder);
  const Tail *tail = feeder->tail;
  bool good = !tail || through(feeder, tail->stereo + feeder->from * 2, tail->count - feeder->from);
  enter(feeder->playing);
  good = good && still(feeder);
  if (good) feeder->playing->held = false;
  leave(feeder->playing);
  forget_kept(feeder);
  return good;
}

// Both are there: puts them together, or one after the other if they're better so.
static bool put_together(Feeder *feeder, uint32_t key, uint32_t ms) {
  StreamPlaying *playing = feeder->playing;
  Output *output = &playing->output;
  uint32_t rate = output_rate(output);
  Kept end = {.stereo = feeder->tail->stereo + feeder->from * 2, .count = feeder->tail->count - feeder->from};
  Kept start = feeder->start;
  Mix mix;
  bool mixed = stream_mix(end.stereo, end.count, start.stereo, start.count, rate, feeder->beat, &mix);
  if (!mixed) mix = (Mix){.from = end.count, .period = mix.period};
  if (mixed) aza_log("one song into the next: %.0f beats together, %.1f s, made %.1f%% faster", mix.beats, (double)mix.frames / rate, (mix.bent - 1) * 100);
  else aza_log("one song after the other");
  feeder->beat = mix.period;
  enter(playing);
  bool good = still(feeder);
  if (good) {
    uint64_t begins = output_written(output) + mix.from;
    uint64_t song = (uint64_t)ms * rate / 1000 + mix.turn_at;
    Segment segment = {.frame = begins + mix.turn, .key = key, .ms = (uint32_t)(song * 1000 / rate), .song = song, .mixed = begins};
    AZA_PUSH(&playing->segments, segment);
    playing->over = false;
    playing->held = false;
  }
  leave(playing);
  aza_raise(playing->bell);
  good = good && through(feeder, end.stereo, mix.from) && through(feeder, mix.sound, mix.turn);
  if (good) {
    enter(playing);
    // Changed since they began to play together: up to here both are heard, and from here on what comes now.
    if (still(feeder) && playing->again) {
      playing->again = false;
      follow(playing);
    }
    leave(playing);
  }
  good = good && through(feeder, mix.sound + mix.turn * 2, mix.frames - mix.turn) && through(feeder, start.stereo + mix.next * 2, start.count - mix.next);
  free(mix.sound);
  forget_kept(feeder);
  return good;
}

// A song's sound, on its way out or kept.
static bool send(Feeder *feeder, const float *stereo, size_t frames) {
  if (feeder->how == FEED_THROUGH) return through(feeder, stereo, frames);
  keep(feeder->how == FEED_KEEP_END ? &feeder->end : &feeder->start, stereo, frames);
  return still(feeder);
}

// Songs that follow each other on their album were put together by whoever made it, and nobody mixes a podcast.
static bool goes_into(const StreamTrack *track, const StreamTrack *next) {
  if (stream_is_episode(track) || stream_is_episode(next)) return false;
  if (track->duration_ms < MIX_LEAST_MS || next->duration_ms < MIX_LEAST_MS) return false;
  bool album = track->album_id ? track->album_id == next->album_id : *track->album && !strcmp(track->album, next->album);
  bool runs_on = track->disc_number == next->disc_number ? next->track_number == track->track_number + 1 : next->track_number <= 1;
  return !(album && runs_on) && track->id != next->id;
}

static bool begin_segment(const Feeder *feeder, uint32_t key, uint32_t ms) {
  StreamPlaying *playing = feeder->playing;
  enter(playing);
  bool good = still(feeder);
  if (good) {
    Segment segment = {.frame = output_written(&playing->output) + tone_behind(feeder->tone), .key = key, .ms = ms};
    segment.song = (uint64_t)ms * output_rate(&playing->output) / 1000;
    segment.resumed = playing->resumes == key;
    playing->resumes = 0;
    AZA_PUSH(&playing->segments, segment);
    playing->over = false;
  }
  leave(playing);
  aza_raise(playing->bell);
  return good;
}

// From here on the song's end is kept. Both songs have to be here whole: nobody waits for the network with the music running out.
static void keep_end(Feeder *feeder, uint32_t key) {
  StreamPlaying *playing = feeder->playing;
  feeder->end_at = 0;
  const StreamTrack *now = NULL;
  const StreamTrack *next = NULL;
  enter(playing);
  size_t index = queue_index(&playing->queue, key);
  const Entry *entry = queue_entry(&playing->queue, index);
  const Entry *after = index == QUEUE_NONE ? NULL : queue_entry(&playing->queue, queue_after(&playing->queue, index));
  bool sleeps = entry && playing->sleeps_after == entry->key;  // it is to be heard out
  if (still(feeder) && entry && after && after != entry && !sleeps) now = aza_snap_hold(entry->track), next = aza_snap_hold(after->track);
  leave(playing);
  bool good = now && goes_into(now, next) && playing->supply.here && (!feeder->bytes->whole || feeder->bytes->whole(feeder->bytes)) && playing->supply.here(playing->supply.context, next);
  aza_snap_drop(now);
  aza_snap_drop(next);
  if (!good) return;
  enter(playing);
  good = still(feeder);
  good = good && playing->segments.count;
  if (good) {
    Segment last = playing->segments.items[playing->segments.count - 1];
    playing->held = true;
    feeder->end_song = last.song + output_written(&playing->output) - last.frame;
  }
  leave(playing);
  if (!good) return;
  feeder->how = FEED_KEEP_END;
  feeder->end_key = key;
}

// Decodes on from where it got to. FAILED also when it broke off, with `error`.
static Ending decode_on(Feeder *feeder, StreamDecoder *decoder, StreamGain gain, uint32_t key, Reached *reached, AzaError *error) {
  Output *output = &feeder->playing->output;
  uint64_t first = reached->framed ? reached->at : reached->at * stream_decoder_rate(decoder) / 1000;
  bool there = reached->at == 0;
  if (!there) there = reached->framed ? stream_decoder_seek_frame(decoder, first, error) : stream_decoder_seek(decoder, (uint32_t)reached->at, error);
  if (!there) return SONG_FAILED;
  uint32_t rate = 0;  // that the tone was told of; none before this song's first sound
  uint64_t done = 0;
  size_t frames = 0;
  const float *samples = NULL;
  while ((samples = stream_decoder_next(decoder, &frames, error))) {
    size_t count = 0;
    if (stream_decoder_rate(decoder) != rate) {
      rate = stream_decoder_rate(decoder);
      const float *rest = tone_song(feeder->tone, rate, gain, &count);
      if (!send(feeder, rest, count)) return SONG_STALE;
    }
    if (!reached->begun) {
      reached->begun = true;
      if (feeder->how != FEED_KEEP_START && !begin_segment(feeder, key, reached->ms)) return SONG_STALE;
    }
    // Only with enough on its way to the ear for all that has to happen meanwhile.
    if (feeder->how == FEED_THROUGH && feeder->end_at && reached->ms >= feeder->end_at && output_pending(output) >= (uint64_t)output_rate(output) * (output_rate(output) > 96000 ? 2 : 4)) keep_end(feeder, key);
    const float *sound = tone_push(feeder->tone, samples, frames, stream_decoder_channels(decoder), &count);
    if (!send(feeder, sound, count)) return SONG_STALE;
    if (feeder->how == FEED_KEEP_START && feeder->start.count >= (size_t)output_rate(output) * (MIX_MS / 1000) && !put_together(feeder, key, 0)) return SONG_STALE;
    done += frames;
    // To the frame, so that taking it up again after a break isn't heard.
    reached->framed = true;
    reached->at = first + done;
    reached->ms = (uint32_t)((first + done) * 1000 / rate);
  }
  return error->problem == AZA_OK ? SONG_FINISHED : SONG_FAILED;
}

static Ending open_and_decode(Feeder *feeder, const Entry *entry, Reached *reached, AzaError *error) {
  const StreamSupply *supply = &feeder->playing->supply;
  StreamOpened opened = {.gain = stream_gain_none};
  if (!supply->open(supply->context, entry->track, &opened, feeder->cancel, error)) return SONG_FAILED;
  StreamDecoder *decoder = stream_decoder_open(opened.bytes, opened.extension, error);
  if (!decoder) return SONG_FAILED;
  feeder->bytes = opened.bytes;
  Ending ending = decode_on(feeder, decoder, opened.gain, entry->key, reached, error);
  stream_decoder_close(decoder);
  return ending;
}

static bool may_go_on(void *context) {
  Feeder *feeder = context;
  return !still(feeder) || output_playing(&feeder->playing->output);
}

static bool never(void *context) {
  return !still(context);
}

// Waits before it tries again, and as long as it's paused.
static void wait_to_retry(Feeder *feeder, uint32_t ms) {
  Output *output = &feeder->playing->output;
  uint64_t until = aza_ticks_ms() + ms;
  while (still(feeder)) {
    bool on = output_playing(output);
    uint64_t now = aza_ticks_ms();
    if (on && now >= until) return;
    output_sleep(output, on ? (uint32_t)(until - now) : AZA_FOREVER, on ? never : may_go_on, feeder);
  }
}

// One song into the output. A source that breaks off is opened again where it got to, while what's buffered
// goes on.
static Ending decode_song(Feeder *feeder, const Entry *entry, uint32_t ms, uint32_t *place, AzaError *error) {
  Reached reached = {.at = ms, .ms = ms};
  uint64_t since = 0;
  uint32_t tries = 0;
  for (;;) {
    Reached from = reached;
    *error = (AzaError){0};
    Ending ending = open_and_decode(feeder, entry, &reached, error);
    *place = reached.ms;
    if (ending != SONG_FAILED) return ending;
    if (!still(feeder) || aza_cancelled(feeder->cancel)) return SONG_STALE;
    bool away = error->problem == AZA_NO_NETWORK;
    // A file that isn't there won't be in a second; a read that failed halfway may go.
    bool again = reached.begun && error->problem != AZA_MALFORMED;
    if (!away && !again) return SONG_FAILED;
    // Some of it came: that's a new break, not the same one.
    if (tries == 0 || reached.at != from.at || reached.framed != from.framed) {
      since = aza_ticks_ms();
      tries = 0;
    }
    if (!away && tries >= 3) return SONG_FAILED;
    if (away && output_pending(&feeder->playing->output) == 0 && aza_ticks_ms() - since >= GIVE_UP_MS) return SONG_STUCK;
    wait_to_retry(feeder, 1000u << (tries < 3 ? tries : 3));
    tries++;
  }
}

static bool entry_of(StreamPlaying *playing, uint32_t key, Entry *entry) {
  enter(playing);
  const Entry *found = queue_entry(&playing->queue, queue_index(&playing->queue, key));
  if (found) {
    *entry = *found;
    aza_snap_hold(entry->track);
  }
  leave(playing);
  return found;
}

// It stands where the sound stopped, and Play tries again from there.
static void stand_still(Feeder *feeder, uint32_t key, uint32_t ms) {
  StreamPlaying *playing = feeder->playing;
  enter(playing);
  if (still(feeder)) {
    size_t index = queue_index(&playing->queue, key);
    if (index != QUEUE_NONE) playing->queue.current = index;
    playing->segments.count = 0;
    playing->status = STREAM_PAUSED;
    playing->rest = ms;
    playing->feeding = 0;
    playing->waiting = false;
    output_set_playing(&playing->output, false);
    changed(playing);
  }
  leave(playing);
}

// The song after this one, which is over. 0: none, or something else plays now.
static uint32_t next_song(Feeder *feeder, uint32_t key, Ending ending, uint32_t failures) {
  StreamPlaying *playing = feeder->playing;
  uint32_t next = 0;
  enter(playing);
  if (still(feeder)) {
    for (size_t i = playing->segments.count; ending == SONG_FINISHED && i-- > 0;) {
      if (playing->segments.items[i].key != key) continue;
      playing->segments.items[i].whole = true;
      break;
    }
    size_t index = queue_index(&playing->queue, key);
    if (index != QUEUE_NONE && failures < FAILURES) next = key_at(playing, queue_after(&playing->queue, index));
    if (next) playing->feeding = next, playing->over = true;
  }
  leave(playing);
  return next;
}

// The song before was kept to its end. This is the one it goes into, or, if that was changed meanwhile, one it doesn't.
static bool into_the_next(Feeder *feeder, const Entry *entry) {
  StreamPlaying *playing = feeder->playing;
  const StreamTrack *before = NULL;
  enter(playing);
  const Entry *found = queue_entry(&playing->queue, queue_index(&playing->queue, feeder->end_key));
  bool alone = playing->sleeps_after == feeder->end_key;     // it is to be heard out
  if (found && !alone) before = aza_snap_hold(found->track);
  leave(playing);
  bool good = before && entry->key != feeder->end_key && goes_into(before, entry->track) && playing->supply.here(playing->supply.context, entry->track);
  aza_snap_drop(before);
  if (!good) return end_as_it_is(feeder);
  end_is_whole(feeder);
  tone_free(feeder->tone);
  feeder->tone = tone_new(output_rate(&playing->output));
  feeder->how = FEED_KEEP_START;
  return true;
}

// A song goes on from its end, which is here already. Answers the one after it.
static uint32_t from_its_end(Feeder *feeder, const Job *job) {
  StreamPlaying *playing = feeder->playing;
  const Tail *tail = job->tail;
  enter(playing);
  bool good = still(feeder);
  if (good && job->from < tail->count) {
    uint64_t song = tail->song + job->from;
    Segment segment = {.frame = output_written(&playing->output), .key = job->key, .ms = (uint32_t)(song * 1000 / output_rate(&playing->output)), .song = song, .resumed = true};
    AZA_PUSH(&playing->segments, segment);
    playing->over = false;
    playing->held = true;
    feeder->how = FEED_KEEP_END;
    feeder->end_key = job->key;
    feeder->tail = aza_snap_hold(tail);
    feeder->from = job->from;
    feeder->beat = tail->beat;
  }
  playing->resumes = 0;
  leave(playing);
  aza_raise(playing->bell);
  if (!good) return 0;
  // First enough of it on its way to the ear for all that has to happen before there's more.
  uint64_t enough = (uint64_t)output_rate(&playing->output) * 4;
  uint64_t there = output_pending(&playing->output);
  if (feeder->tail && there < enough) {
    size_t left = tail->count - feeder->from;
    size_t some = left < enough - there ? left : (size_t)(enough - there);
    if (!through(feeder, tail->stereo + feeder->from * 2, some)) return 0;
    feeder->from += some;
  }
  return next_song(feeder, job->key, SONG_FINISHED, 0);
}

static void decode(Feeder *feeder, const Job *job) {
  StreamPlaying *playing = feeder->playing;
  uint32_t failures = 0;
  uint32_t last = job->tail ? job->key : 0;
  uint32_t key = job->tail ? from_its_end(feeder, job) : job->key;
  uint32_t ms = job->tail ? 0 : job->ms;
  Entry entry;
  for (;;) {
    while (key && entry_of(playing, key, &entry)) {
      if (ms == 0 && playing->supply.starts_at) ms = playing->supply.starts_at(playing->supply.context, entry.track);
      AzaError error = {0};
      uint32_t place = 0;
      if (feeder->how == FEED_KEEP_END && !into_the_next(feeder, &entry)) {
        aza_snap_drop(entry.track);
        return;
      }
      if (feeder->how == FEED_THROUGH && key != last) feeder->beat = 0;
      last = key;
      feeder->end_at = atomic_load(&playing->mixing) && entry.track->duration_ms >= MIX_LEAST_MS ? entry.track->duration_ms - MIX_MS : 0;
      Ending ending = decode_song(feeder, &entry, ms, &place, &error);
      // A short one, or one that broke off: with what there is of it.
      if (feeder->how == FEED_KEEP_START && ending != SONG_STALE) {
        bool begun = feeder->start.count > 0;
        if (begun ? !put_together(feeder, key, 0) : !end_as_it_is(feeder)) ending = SONG_STALE;
      }
      if (ending == SONG_FAILED && !end_as_it_is(feeder)) ending = SONG_STALE;
      if (ending == SONG_FINISHED) end_is_whole(feeder);
      if (ending == SONG_FINISHED) failures = 0;
      if (ending == SONG_FAILED) failures++;
      if (ending == SONG_STUCK) stand_still(feeder, key, place);
      if (ending == SONG_FAILED || ending == SONG_STUCK) say_failed(playing, entry.track, error.message);
      aza_snap_drop(entry.track);
      if (ending == SONG_STALE || ending == SONG_STUCK) return;
      key = next_song(feeder, key, ending, failures);
      ms = 0;
    }
    size_t count = 0;
    const float *rest = NULL;
    bool good = end_as_it_is(feeder);
    if (good) rest = tone_finish(feeder->tone, &count);
    good = good && output_write(&playing->output, rest, count, feeder->generation, NULL, NULL);
    enter(playing);
    good = good && still(feeder);
    // All that takes time, and something may have been put behind it meanwhile.
    size_t index = last ? queue_index(&playing->queue, last) : QUEUE_NONE;
    key = good && index != QUEUE_NONE && failures < FAILURES ? key_at(playing, queue_after(&playing->queue, index)) : 0;
    if (good) playing->feeding = key, playing->over = key != 0;
    if (good && !key) {
      playing->done = true;
      output_set_complete(&playing->output, true);
    }
    leave(playing);
    aza_raise(playing->bell);
    if (!key) return;
    ms = 0;
  }
}

static void run_decoder(void *context) {
  StreamPlaying *playing = context;
  while (!atomic_load(&playing->closing)) {
    aza_wait(playing->work, NULL, AZA_FOREVER);
    enter(playing);
    Job job = playing->job;
    playing->job.there = false;
    playing->job.tail = NULL;
    if (job.there) aza_cancel_hold(job.cancel);
    leave(playing);
    if (!job.there) continue;
    Feeder feeder = {.playing = playing, .generation = job.generation, .cancel = job.cancel, .tone = tone_new(output_rate(&playing->output))};
    if (still(&feeder)) decode(&feeder, &job);
    forget_kept(&feeder);
    aza_snap_drop(job.tail);
    tone_free(feeder.tone);
    aza_cancel_drop(job.cancel);
  }
}

// ---- the clock ------------------------------------------------------------------------------------

// Where it was last time and since when it's there, for a device that isn't taking any.
typedef struct {
  uint64_t generation;
  uint64_t frame;
  uint64_t since;
} Stuck;

// Answers the next song, held, once it's time to fetch it.
static const StreamTrack *look_ahead(StreamPlaying *playing, const Segment *segment, uint64_t *due) {
  Heard *heard = &playing->heard;
  if (!segment || playing->queue.repeat) return NULL;
  uint64_t length = queue_current(&playing->queue)->track->duration_ms;
  uint64_t at = segment->ms + heard->here;
  uint64_t left = length > at ? length - at : 0;
  if (left > PREPARE_MS) {
    sooner(due, (left - PREPARE_MS) * output_rate(&playing->output) / 1000);
    return NULL;
  }
  const Entry *next = queue_entry(&playing->queue, queue_after(&playing->queue, playing->queue.current));
  if (!next || next->key == heard->prepared) return NULL;
  heard->prepared = next->key;
  return aza_snap_hold(next->track);
}

// The queue ran out, and all of it was heard.
static void run_out(StreamPlaying *playing) {
  if (playing->segments.count) note_finished(playing, &playing->segments.items[playing->segments.count - 1]);
  playing->segments.count = 0;
  stay_awake(playing);
  forget_tail(playing);
  playing->status = STREAM_STOPPED;
  playing->rest = 0;
  playing->done = false;
  playing->waiting = false;
  output_set_playing(&playing->output, false);
  playing->todo.changed = true;
}

// Notes what happened, and answers how long until something else can.
static uint32_t look(StreamPlaying *playing, Stuck *stuck, const StreamTrack **prepare) {
  if (playing->status != STREAM_PLAYING) return AZA_FOREVER;
  uint64_t rate = output_rate(&playing->output);
  uint64_t pending = output_pending(&playing->output);
  uint64_t played = output_played(&playing->output);
  uint64_t due = UINT64_MAX;  // frames until something is
  // Also when all is over: the last song may have begun since.
  *prepare = look_ahead(playing, listen(playing, &due), &due);
  bool sleeps = (playing->sleeps_at && aza_ticks_ms() >= playing->sleeps_at) || playing->sleeps_now;
  if (sleeps) {
    stay_awake(playing);
    pause_now(playing);
    return AZA_FOREVER;
  }
  if (playing->sleeps_at) sooner(&due, (playing->sleeps_at - aza_ticks_ms()) * rate / 1000);
  if (playing->done && pending == 0) {
    run_out(playing);
    return AZA_FOREVER;
  }
  for (size_t i = 0; i < playing->segments.count; i++) {
    if (playing->segments.items[i].frame <= played) continue;
    sooner(&due, playing->segments.items[i].frame - played);
    break;
  }
  bool dry = pending == 0;
  if (!dry) sooner(&due, pending);
  if (playing->waiting && !dry) {
    playing->waiting = false;
    playing->todo.changed = true;
  }
  uint64_t wait = due == UINT64_MAX ? 4 : due * 1000 / rate + 4;
  uint64_t now = aza_ticks_ms();
  uint64_t generation = output_generation(&playing->output);
  bool still_there = stuck->frame == played && stuck->generation == generation;
  if (!still_there) *stuck = (Stuck){.generation = generation, .frame = played, .since = now};
  if (dry || still_there) {
    // Nothing moves: the song is on its way, or the device is.
    uint64_t waited = now - stuck->since;
    if (dry && !playing->waiting && waited >= PATIENCE_MS) {
      playing->waiting = true;
      playing->todo.changed = true;
    }
    uint64_t least = waited < 32 ? 32 : waited > 1000 ? 1000 : waited;
    if (dry) wait = playing->waiting ? 1000 : PATIENCE_MS - waited;
    else if (wait < least) wait = least;
  }
  return wait < AZA_FOREVER ? (uint32_t)wait : AZA_FOREVER - 1;
}

// Whoever changes the queue while it's read here copies it, and that's quick only into memory that's ready.
static void make_ready(StreamPlaying *playing) {
  enter(playing);
  size_t wanted = queue_wants_spare(&playing->queue);
  leave(playing);
  if (!wanted) return;
  Songs *spare = spare_for(wanted);
  enter(playing);
  queue_put_spare(&playing->queue, spare);
  leave(playing);
}

static void put_in_order(StreamPlaying *playing) {
  enter(playing);
  while (playing->queue.unsorted) {
    leave(playing);
    make_ready(playing);
    enter(playing);
    Reading reading = queue_read(&playing->queue);
    leave(playing);
    Sorted sorted = sorted_songs(&reading);
    enter(playing);
    queue_read_done(&playing->queue, &reading);
    if (queue_put_sorted(&playing->queue, &reading, &sorted)) edited(playing);
    sorted_free(&sorted);
  }
  leave(playing);
}

static void show_queue(StreamPlaying *playing, bool keep) {
  make_ready(playing);
  enter(playing);
  Queue *queue = &playing->queue;
  const char *title = aza_snap_hold(queue->title);
  StreamId context = queue->context;
  bool repeat = queue->repeat;
  Reading reading = queue_read(queue);
  leave(playing);
  aza_publish(&playing->shown, make_shown(&reading, title));
  AzaBuf saved = {0};
  if (keep) write_saved(&saved, &reading, repeat, title, context);
  enter(playing);
  queue_read_done(queue, &reading);
  leave(playing);
  aza_snap_drop(title);
  if (keep) say(playing, &(StreamEvent){.kind = STREAM_EVENT_QUEUE, .saved = aza_all(&saved)});
  aza_free(&saved);
}

static void say_place(StreamPlaying *playing) {
  enter(playing);
  const Entry *entry = queue_current(&playing->queue);
  StreamEvent event = {.kind = STREAM_EVENT_PLACE, .index = (uint32_t)playing->queue.current, .ms = position(playing)};
  event.track = entry ? aza_snap_hold(entry->track) : NULL;
  leave(playing);
  if (event.track) say(playing, &event);
  aza_snap_drop(event.track);
}

static void let_go(StreamPlaying *playing) {
  enter(playing);
  Gone *gone = queue_take_gone(&playing->queue);
  leave(playing);
  queue_free_gone(gone);
}

static Todo take_todo(StreamPlaying *playing) {
  enter(playing);
  Todo todo = playing->todo;
  playing->todo = (Todo){0};
  leave(playing);
  return todo;
}

// `CHANGED` comes last, and once for all there was.
static void tell_all(StreamPlaying *playing, bool *news) {
  put_in_order(playing);
  Todo todo = take_todo(playing);
  if (todo.songs || todo.shown) show_queue(playing, todo.songs);
  if (todo.place) say_place(playing);
  say_events(playing);
  let_go(playing);
  *news = *news || todo.changed;
}

static uint32_t tick(StreamPlaying *playing, Stuck *stuck) {
  const StreamTrack *prepare = NULL;
  enter(playing);
  uint32_t wait = look(playing, stuck, &prepare);
  if (playing->todo.changed) publish(playing);
  leave(playing);
  if (prepare && playing->supply.prepare) playing->supply.prepare(playing->supply.context, prepare);
  aza_snap_drop(prepare);
  return wait;
}

static void run_clock(void *context) {
  StreamPlaying *playing = context;
  Stuck stuck = {0};
  for (;;) {
    bool last = atomic_load(&playing->closing);
    bool news = false;
    tell_all(playing, &news);
    uint32_t wait = last ? 0 : tick(playing, &stuck);
    tell_all(playing, &news);
    if (news) say(playing, &(StreamEvent){.kind = STREAM_EVENT_CHANGED});
    if (last) return;
    aza_wait(playing->bell, NULL, wait);
  }
}

// ---- the player -----------------------------------------------------------------------------------

StreamPlaying *stream_playing_new(const StreamSupply *supply, void (*tell)(void *context, const StreamEvent *event), void *context) {
  StreamPlaying *playing = AZA_NEW(StreamPlaying);
  output_open(&playing->output);
  playing->hand = hand_new(supply);
  queue_open(&playing->queue);
  playing->lock = OS_UNFAIR_LOCK_INIT;
  playing->supply = *supply;
  playing->tell = tell;
  playing->context = context;
  playing->work = aza_signal_new();
  playing->bell = aza_signal_new();
  enter(playing);
  publish(playing);
  Reading reading = queue_read(&playing->queue);
  aza_publish(&playing->shown, make_shown(&reading, NULL));
  queue_read_done(&playing->queue, &reading);
  leave(playing);
  playing->decoder = aza_thread_new("stream-decode", AZA_PLAYING, run_decoder, playing);
  playing->clock = aza_thread_new("stream-clock", AZA_QUICK, run_clock, playing);
  return playing;
}

void stream_playing_free(StreamPlaying *playing) {
  if (!playing) return;
  enter(playing);
  atomic_store(&playing->closing, true);
  output_flush(&playing->output);
  output_set_playing(&playing->output, false);
  stop_decoding(playing);
  leave(playing);
  aza_raise(playing->work);
  aza_thread_join(playing->decoder);
  aza_raise(playing->bell);
  aza_thread_join(playing->clock);
  aza_publish(&playing->player, NULL);
  aza_publish(&playing->shown, NULL);
  queue_close(&playing->queue);
  hand_free(playing->hand);
  output_close(&playing->output);
  aza_signal_free(playing->work);
  aza_signal_free(playing->bell);
  aza_snap_drop(playing->tail);
  free(playing->segments.items);
  free(playing);
}

// ---- the audio device's end ------------------------------------------------------------------------

uint32_t stream_playing_render(StreamPlaying *playing, float *left, float *right, uint32_t frames) {
  uint32_t real = 0;
  return hand_render(playing->hand, &playing->output, left, right, frames, &real) ? real : output_render(&playing->output, left, right, frames);
}

void stream_playing_set_mixing(StreamPlaying *playing, bool on) {
  atomic_store(&playing->mixing, on);
}

void stream_playing_set_volume(StreamPlaying *playing, float volume) {
  output_set_volume(&playing->output, volume);
}

void stream_playing_watch(StreamPlaying *playing, bool on) {
  output_watch(&playing->output, on);
}

void stream_playing_heard(const StreamPlaying *playing, float out[STREAM_HEARD]) {
  output_heard((Output *)&playing->output, out, STREAM_HEARD);
}

void stream_playing_hurry(StreamPlaying *playing) {
  output_wake(&playing->output);
  aza_raise(playing->bell);
}

uint64_t stream_playing_missed(const StreamPlaying *playing) {
  return atomic_load_explicit(&((StreamPlaying *)playing)->output.missed, memory_order_relaxed);
}
