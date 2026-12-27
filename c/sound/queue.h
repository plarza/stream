// What plays, in what order: the album or playlist, with songs added by Play Next and Play Later right after
// the current one, and autoplay's at the end.
//
// It may have a hundred thousand songs, and whoever changes it may be drawing a frame. So a song is 16 bytes
// here, all of them lie in one piece, and what takes long is done with a piece nobody else changes meanwhile:
// `songs` is copied when somebody still reads it. A song taken out is kept until `queue_take_out` hands it to
// whoever has the time to let go of it.
//
// Everything is for whoever holds the player's lock, but for those functions that say otherwise.
#pragma once

#include "sound.h"

enum {
  NOWHERE = (1u << 30) - 1,  // the order of an added song
  SHOWN = 512,               // upcoming songs shown of the album or playlist
  AT_ONCE = 1 << 8,          // songs that are shuffled or put in order right away
};

typedef struct {
  const StreamTrack *track;  // held
  uint32_t key;
  uint32_t order : 30;  // its place in the album or playlist, unshuffled
  uint32_t user : 1;    // added by Play Next or Play Later
  uint32_t autoplay : 1;
} Entry;

typedef struct {
  uint32_t readers;
  bool leaving;  // it's in a `Gone`, which frees it
  size_t count;
  size_t room;    // from `items` on
  Entry *items;   // in `all`, whose first ones may be gone
  Entry all[];
} Songs;

// Songs that left the queue: `count` of `tracks`; or many at once, from `first` on in a piece that goes with them.
typedef struct Gone {
  struct Gone *next;
  Songs *songs;
  size_t first;
  size_t count;
  const StreamTrack *tracks[];
} Gone;

typedef struct {
  Songs *songs;  // never NULL
  Songs *spare;  // to copy into: memory that was used is quicker than new
  Gone *gone;
  uint32_t reading;  // how many read a piece, this one or one from before
  size_t current;
  bool shuffle;
  bool repeat;  // the current song again, for good
  bool unsorted;  // `shuffle` was changed, and the songs are still in the order from before
  const char *title;  // counted, or NULL
  StreamId context;
  uint32_t next_key;
  uint64_t version;  // goes up whenever anything above but `current` changes
} Queue;

void queue_open(Queue *queue);
void queue_close(Queue *queue);

static inline const Entry *queue_entry(const Queue *queue, size_t at) {
  return at < queue->songs->count ? &queue->songs->items[at] : NULL;
}
static inline const Entry *queue_current(const Queue *queue) {
  return queue_entry(queue, queue->current);
}
#define QUEUE_NONE SIZE_MAX
size_t queue_index(const Queue *queue, uint64_t key);  // or `QUEUE_NONE`, as those below
size_t queue_index_near(const Queue *queue, uint64_t key, size_t at);  // the same, looked for there first
size_t queue_after(const Queue *queue, size_t at);     // what plays after it by itself
size_t queue_skip(const Queue *queue);  // where Next goes: on, whatever repeats; from the last song of a repeating queue, to the top
size_t queue_remaining(const Queue *queue);

// ---- new songs: made without the lock, then put in ---------------------------------------------------

typedef struct {
  Songs *songs;
  Songs *spare;
  size_t current;
  bool shuffle;
  bool repeat;
  const char *title;
  StreamId context;
} Made;

const char *counted_text(const char *text);  // NULL stays NULL
Made made_of(const StreamTrack *const *tracks, size_t count, size_t start, const char *title, StreamId context, bool shuffle);
// False when it isn't a queue. Songs that `track` doesn't find are left out.
bool made_from(AzaStr saved, size_t current, const StreamTrack *(*track)(void *context, StreamId id), void *context, Made *made);
void queue_set(Queue *queue, Made *made);
// Added songs, or autoplay's, made with `made_of`.
void queue_play_next(Queue *queue, Made *made);
void queue_play_later(Queue *queue, Made *made);
void queue_add_autoplay(Queue *queue, Made *made);

// ---- changes --------------------------------------------------------------------------------------

void queue_remove(Queue *queue, const uint64_t *keys, size_t count);  // the current one stays
void queue_clear_added(Queue *queue);
// An upcoming one to before another, or to the end. Among the added songs it becomes one of them, and among
// the rest it stops being one.
void queue_move(Queue *queue, uint64_t key, uint64_t before);
void queue_set_shuffle(Queue *queue, bool on);  // a long queue is only marked `unsorted`

// ---- for a thread with time ------------------------------------------------------------------------

// The songs in the order `shuffle` says, made without the lock from what `queue_read` gave; `queue_sorted` puts
// them in, unless the queue is another by now: then it's to be done again.
typedef struct {
  Songs *songs;
  size_t current;
  bool shuffle;
  uint64_t version;
} Reading;
Reading queue_read(Queue *queue);
void queue_read_done(Queue *queue, Reading *reading);
typedef struct {
  Songs *songs;
  Gone *gone;
} Sorted;
Sorted sorted_songs(const Reading *reading);  // without the lock
bool queue_put_sorted(Queue *queue, const Reading *reading, Sorted *sorted);
void sorted_free(Sorted *sorted);

// How many songs a piece to copy into has to be for, if one is missing: `spare_for` makes it, without the lock.
size_t queue_wants_spare(const Queue *queue);
Songs *spare_for(size_t count);  // NULL for a short queue
void queue_put_spare(Queue *queue, Songs *spare);

Gone *queue_take_gone(Queue *queue);  // NULL while somebody reads
void queue_free_gone(Gone *gone);           // without the lock

// Without the lock, of what was read.
void write_saved(AzaBuf *buf, const Reading *reading, bool repeat, const char *title, StreamId context);
const StreamQueue *make_shown(const Reading *reading, const char *title);
