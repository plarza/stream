#include "hand.h"

#include <math.h>
#include <stdlib.h>
#include <sys/mman.h>

#include "inside.h"

#define RELAXED memory_order_relaxed
#define ACQUIRE memory_order_acquire
#define RELEASE memory_order_release

enum {
  BLOCK = 1 << 15,   // frames: two thirds of a second
  BLOCKS = 32,       // that are here at once: 8 MB, given back when it is let go of
  NEAR = 8,          // so far from where it is read one is never taken away
  FADE = 512,        // frames in which one place goes over into another
  PATH = 64,         // where the hand lately was
  STEP = 64,         // frames between two looks at where it is
};
#define FASTEST 8.0  // times as fast as it plays: beyond, a record only squeaks

typedef struct {
  _Atomic int64_t index;   // which piece of the song; -1: none
  _Atomic float *stereo;
} Block;

typedef struct {
  _Atomic uint64_t at;     // nanoseconds
  _Atomic double frame;
} Been;

typedef enum : uint8_t { AWAY, HELD, LEAVING } Holding;

struct Hand {
  StreamSupply supply;
  _Atomic Holding holding;
  _Atomic bool ready;       // the song is here, and open
  _Atomic uint32_t rate;    // the song's own
  _Atomic float gain;
  _Atomic StreamGrip how;
  _Atomic double target;    // in the song's frames
  _Atomic uint32_t moves;
  _Atomic uint32_t takes;   // each time it is taken
  _Atomic double heard;     // where the device's thread has got to
  _Atomic uint32_t ms;      // as it was last told
  _Atomic bool anew;
  Been path[PATH];
  _Atomic uint32_t been;
  Block blocks[BLOCKS];
  _Atomic float *memory;

  // The device's thread's.
  struct {
    uint32_t take, move;
    double pos, old;
    double speed;
    uint32_t since;         // frames since it last went to another place
    uint32_t fade;          // frames left of the old place
    float level;            // of the record: still, it is silent
    float in;               // 0: the ring is heard, 1: the hand
    bool drained;
  } ear;

  // The reader's.
  pthread_mutex_t lock;     // for `track`
  const StreamTrack *track;
  uint32_t asked;           // which take `track` is of
  _Atomic bool closing;
  AzaSignal *work;
  AzaThread *reader;
};

static uint64_t nanoseconds(void) {
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

// ---- pieces of the song, read ahead of the hand on both sides ---------------------------------------

typedef struct {
  Hand *hand;
  uint32_t take;
  StreamDecoder *decoder;
  AzaCancel *cancel;
  uint32_t channels;
  uint64_t next;            // the frame that comes out of the decoder next
  const float *rest;        // some that came too soon
  size_t rest_count;
} Pages;

static void close_song(Pages *reading) {
  if (reading->decoder) stream_decoder_close(reading->decoder);
  if (reading->cancel) aza_cancel_drop(reading->cancel);
  Hand *hand = reading->hand;
  *reading = (Pages){.hand = hand, .take = reading->take};
}

static void open_song(Pages *reading) {
  Hand *hand = reading->hand;
  pthread_mutex_lock(&hand->lock);
  const StreamTrack *track = aza_snap_hold(hand->track);
  reading->take = hand->asked;
  pthread_mutex_unlock(&hand->lock);
  AzaError error = {0};
  StreamOpened opened = {.gain = stream_gain_none};
  const StreamSupply *supply = &hand->supply;
  // Nothing is fetched for it: a song that is still on its way is moved through in silence.
  if (track && supply->here && supply->here(supply->context, track)) {
    reading->cancel = aza_cancel_new(NULL);
    if (supply->open(supply->context, track, &opened, reading->cancel, &error)) reading->decoder = stream_decoder_open(opened.bytes, opened.extension, &error);
  }
  aza_snap_drop(track);
  if (!reading->decoder) return;
  reading->channels = stream_decoder_channels(reading->decoder);
  atomic_store(&hand->gain, opened.gain.factor);
  atomic_store(&hand->rate, stream_decoder_rate(reading->decoder));
}

static Block *block_of(Hand *hand, int64_t index) {
  for (int i = 0; i < BLOCKS; i++) {
    if (atomic_load_explicit(&hand->blocks[i].index, ACQUIRE) == index) return &hand->blocks[i];
  }
  return NULL;
}

static void put(Block *block, size_t at, const float *samples, size_t frames, uint32_t channels) {
  for (size_t i = 0; i < frames; i++) {
    atomic_store_explicit(&block->stereo[(at + i) * 2], samples[i * channels], RELAXED);
    atomic_store_explicit(&block->stereo[(at + i) * 2 + 1], samples[i * channels + (channels > 1)], RELAXED);
  }
}

static void read_block(Pages *reading, int64_t index, int64_t near, int64_t also) {
  Hand *hand = reading->hand;
  // In place of the one that is furthest away.
  Block *block = NULL;
  int64_t most = -1;
  for (int i = 0; i < BLOCKS && most < INT64_MAX; i++) {
    int64_t has = atomic_load_explicit(&hand->blocks[i].index, RELAXED);
    int64_t a = has < near ? near - has : has - near, b = has < also ? also - has : has - also;
    int64_t far = has < 0 ? INT64_MAX : a < b ? a : b;
    if (far > most) most = far, block = &hand->blocks[i];
  }
  if (most < NEAR) return;
  atomic_store_explicit(&block->index, -1, RELEASE);
  uint64_t from = (uint64_t)index * BLOCK;
  AzaError error = {0};
  size_t done = 0;
  bool good = reading->next == from;
  if (!good) {
    reading->rest_count = 0;
    good = stream_decoder_seek_frame(reading->decoder, from, &error);
    reading->next = from;
  }
  while (good && done < BLOCK) {
    if (!reading->rest_count) reading->rest = stream_decoder_next(reading->decoder, &reading->rest_count, &error);
    if (!reading->rest) reading->rest_count = 0;
    if (!reading->rest_count) break;
    size_t some = reading->rest_count < BLOCK - done ? reading->rest_count : BLOCK - done;
    put(block, done, reading->rest, some, reading->channels);
    reading->rest += some * reading->channels;
    reading->rest_count -= some;
    done += some;
  }
  reading->next = done == BLOCK ? from + BLOCK : UINT64_MAX;  // after its end it starts by looking for a place
  static const float silence[2];
  for (; done < BLOCK; done++) put(block, done, silence, 1, 2);
  atomic_store_explicit(&block->index, index, RELEASE);
}

// The next piece there should be: under the hand, then before and after it, on the side a record is turned to as on the other.
static bool read_on(Pages *reading) {
  Hand *hand = reading->hand;
  int64_t target = (int64_t)(atomic_load(&hand->target) / (double)BLOCK), heard = (int64_t)(atomic_load(&hand->heard) / (double)BLOCK);
  const int64_t wanted[] = {target, target + 1, heard, heard + 1, target - 1, target - 2, target + 2, target + 3, target - 3};
  for (size_t i = 0; i < sizeof wanted / sizeof *wanted; i++) {
    if (wanted[i] < 0 || block_of(hand, wanted[i])) continue;
    read_block(reading, wanted[i], target, heard);
    return block_of(hand, wanted[i]) != NULL;
  }
  return false;
}

static void read_all(void *context) {
  Hand *hand = context;
  Pages reading = {.hand = hand};
  while (!atomic_load(&hand->closing)) {
    // The device's thread wakes nobody: what it needs next, and that it is done, is looked for.
    aza_wait(hand->work, NULL, atomic_load(&hand->holding) == AWAY ? AZA_FOREVER : 64);
    while (!atomic_load(&hand->closing) && atomic_load(&hand->holding) != AWAY) {
      if (reading.take != atomic_load(&hand->takes)) {
        close_song(&reading);
        for (int i = 0; i < BLOCKS; i++) atomic_store_explicit(&hand->blocks[i].index, -1, RELEASE);
        open_song(&reading);
        if (reading.decoder) {
          // Only now is it known how many frames a second has.
          double frame = (double)atomic_load(&hand->ms) * atomic_load(&hand->rate) / 1000;
          atomic_store(&hand->target, frame);
          atomic_store(&hand->heard, frame);
          read_on(&reading);
          if (reading.take == atomic_load(&hand->takes)) atomic_store_explicit(&hand->ready, true, RELEASE);
        }
      }
      if (!reading.decoder || !read_on(&reading)) break;
    }
    if (atomic_load(&hand->holding) == AWAY && reading.decoder) {
      close_song(&reading);
      madvise((void *)hand->memory, sizeof(float) * 2 * BLOCK * BLOCKS, MADV_FREE);
    }
  }
  close_song(&reading);
}

// ---- the hand ---------------------------------------------------------------------------------------

Hand *hand_new(const StreamSupply *supply) {
  Hand *hand = AZA_NEW(Hand);
  hand->supply = *supply;
  hand->memory = mmap(NULL, sizeof(float) * 2 * BLOCK * BLOCKS, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
  if ((void *)hand->memory == MAP_FAILED) abort();
  for (int i = 0; i < BLOCKS; i++) {
    hand->blocks[i].stereo = hand->memory + (size_t)i * BLOCK * 2;
    atomic_init(&hand->blocks[i].index, -1);
  }
  pthread_mutex_init(&hand->lock, NULL);
  hand->work = aza_signal_new();
  return hand;
}

void hand_free(Hand *hand) {
  atomic_store(&hand->closing, true);
  aza_raise(hand->work);
  if (hand->reader) aza_thread_join(hand->reader);
  aza_signal_free(hand->work);
  aza_snap_drop(hand->track);
  pthread_mutex_destroy(&hand->lock);
  munmap((void *)hand->memory, sizeof(float) * 2 * BLOCK * BLOCKS);
  free(hand);
}

static void note(Hand *hand, double frame) {
  uint32_t n = atomic_load_explicit(&hand->been, RELAXED);
  Been *been = &hand->path[n % PATH];
  atomic_store_explicit(&been->frame, frame, RELAXED);
  atomic_store_explicit(&been->at, nanoseconds(), RELAXED);
  atomic_store_explicit(&hand->been, n + 1, RELEASE);
}

void hand_take(Hand *hand, const StreamTrack *track, StreamGrip how, uint32_t ms) {
  atomic_store_explicit(&hand->ready, false, RELEASE);
  pthread_mutex_lock(&hand->lock);
  const StreamTrack *before = hand->track;
  hand->track = aza_snap_hold(track);
  hand->asked = atomic_load(&hand->takes) + 1;
  pthread_mutex_unlock(&hand->lock);
  aza_snap_drop(before);
  atomic_store(&hand->how, how);
  atomic_store(&hand->ms, ms);
  atomic_store(&hand->anew, false);
  atomic_store(&hand->been, 0);
  atomic_fetch_add(&hand->takes, 1);
  atomic_store(&hand->holding, HELD);
  if (!hand->reader) hand->reader = aza_thread_new("stream-hand", AZA_PLAYING, read_all, hand);
  aza_raise(hand->work);
}

uint32_t hand_at(Hand *hand) {
  uint32_t rate = atomic_load(&hand->rate);
  if (!atomic_load_explicit(&hand->ready, ACQUIRE) || !rate) return atomic_load(&hand->ms);
  double ms = atomic_load(&hand->heard) * 1000 / rate;
  return ms > 0 ? (uint32_t)ms : 0;
}

uint32_t hand_move(Hand *hand, uint32_t ms) {
  bool moved = atomic_exchange(&hand->ms, ms) != ms;
  if (!atomic_load_explicit(&hand->ready, ACQUIRE)) return ms;
  double frame = (double)ms * atomic_load(&hand->rate) / 1000;
  if (atomic_load(&hand->how) == STREAM_BY_RECORD) note(hand, frame);
  if (moved || atomic_load(&hand->target) != frame) {
    atomic_store(&hand->target, frame);
    atomic_fetch_add_explicit(&hand->moves, 1, RELEASE);
  }
  aza_raise(hand->work);
  return hand_at(hand);
}

void hand_let_go(Hand *hand, bool anew) {
  if (!atomic_load_explicit(&hand->ready, ACQUIRE)) {
    atomic_store(&hand->holding, AWAY);
  } else {
    atomic_store(&hand->anew, anew);
    Holding was = HELD;
    atomic_compare_exchange_strong(&hand->holding, &was, LEAVING);
  }
  aza_raise(hand->work);
}

bool hand_holds(Hand *hand) {
  return atomic_load(&hand->holding) == HELD;
}

// ---- the device's side --------------------------------------------------------------------------------

// Between four frames of the song, on both channels. False where it isn't here.
static bool sound_at(Hand *hand, double pos, Block **last, float out[2]) {
  int64_t base = (int64_t)floor(pos);
  float t = (float)(pos - (double)base);
  float p[4][2];
  for (int64_t k = 0; k < 4; k++) {
    int64_t frame = base + k - 1;
    if (frame < 0) {
      p[k][0] = p[k][1] = 0;
      continue;
    }
    int64_t index = frame / BLOCK;
    if (!*last || atomic_load_explicit(&(*last)->index, RELAXED) != index) *last = block_of(hand, index);
    if (!*last) return false;
    size_t at = (size_t)(frame % BLOCK) * 2;
    p[k][0] = atomic_load_explicit(&(*last)->stereo[at], RELAXED);
    p[k][1] = atomic_load_explicit(&(*last)->stereo[at + 1], RELAXED);
  }
  for (int c = 0; c < 2; c++) {
    float a = p[0][c], b = p[1][c], d = p[2][c], e = p[3][c];
    out[c] = b + 0.5f * t * (d - a + t * (2 * a - 5 * b + 4 * d - e + t * (3 * (b - d) + e - a)));
  }
  return true;
}

// Where the hand was at a time: between two places it was seen at, on the line from one to the other.
static double hand_then(Hand *hand, uint64_t when, double otherwise) {
  uint32_t n = atomic_load_explicit(&hand->been, ACQUIRE);
  uint32_t many = n < PATH - 4 ? n : PATH - 4;   // the oldest may be written over just now
  uint64_t later_at = 0;
  double later = otherwise;
  for (uint32_t i = 1; i <= many; i++) {
    const Been *been = &hand->path[(n - i) % PATH];
    uint64_t at = atomic_load_explicit(&been->at, RELAXED);
    double frame = atomic_load_explicit(&been->frame, RELAXED);
    if (at <= when) return later_at > at ? frame + (later - frame) * (double)(when - at) / (double)(later_at - at) : frame;
    later_at = at;
    later = frame;
  }
  return many ? later : otherwise;
}

static void by_line(Hand *hand, float *left, float *right, uint32_t frames, double step, uint32_t rate, bool held) {
  typeof(hand->ear) *ear = &hand->ear;
  Block *here = NULL, *there = NULL;
  for (uint32_t i = 0; i < frames; i++) {
    if (i % STEP == 0 && held && !ear->fade && ear->since >= rate / 16) {
      uint32_t moves = atomic_load_explicit(&hand->moves, ACQUIRE);
      double target = atomic_load(&hand->target);
      float seen[2];
      if (moves != ear->move && sound_at(hand, target, &there, seen)) {
        ear->move = moves;
        ear->old = ear->pos;
        ear->pos = target;
        ear->fade = FADE;
        ear->since = 0;
      }
    }
    float now[2] = {0}, was[2] = {0};
    sound_at(hand, ear->pos, &here, now);
    if (ear->fade) {
      float k = (float)ear->fade / (float)FADE;
      sound_at(hand, ear->old, &there, was);
      now[0] = now[0] * (1 - k) + was[0] * k;
      now[1] = now[1] * (1 - k) + was[1] * k;
      ear->old += step;
      ear->fade--;
    }
    left[i] = now[0];
    right[i] = now[1];
    ear->pos += step;
    ear->since++;
  }
}

// As fast as the hand goes, on or back. The device takes its sound all at once, so it is given what the hand did in the time since it last did.
static void by_record(Hand *hand, float *left, float *right, uint32_t frames, double step, uint32_t rate) {
  typeof(hand->ear) *ear = &hand->ear;
  Block *here = NULL;
  uint64_t long_ = (uint64_t)frames * 1000000000 / rate, begins = nanoseconds() - long_ - 16000000;
  for (uint32_t i = 0; i < frames; i++) {
    if (i % STEP == 0) {
      double goal = hand_then(hand, begins + (uint64_t)(i + STEP) * 1000000000 / rate, ear->pos);
      double wanted = (goal - ear->pos) / (double)STEP;
      wanted = fmax(-FASTEST * step, fmin(FASTEST * step, wanted));
      ear->speed += (wanted - ear->speed) * 0.25;
    }
    float now[2] = {0};
    bool good = sound_at(hand, ear->pos, &here, now);
    float to = good ? fminf((float)(fabs(ear->speed) / step) * 8, 1) : 0;
    ear->level += (to - ear->level) * (1.0f / 128);
    left[i] = now[0] * ear->level;
    right[i] = now[1] * ear->level;
    ear->pos = fmax(ear->pos + ear->speed, 0);
  }
}

bool hand_render(Hand *hand, Output *output, float *left, float *right, uint32_t frames, uint32_t *real) {
  Holding holding = atomic_load(&hand->holding);
  if (holding == AWAY || !atomic_load_explicit(&hand->ready, ACQUIRE)) return false;
  typeof(hand->ear) *ear = &hand->ear;
  if (!output_playing(output)) {
    if (holding == LEAVING) atomic_store(&hand->holding, AWAY);
    return false;
  }
  uint32_t rate = output_rate(output), take = atomic_load(&hand->takes);
  double step = (double)atomic_load(&hand->rate) / rate;
  if (ear->take != take) {
    double pos = atomic_load(&hand->target);
    memset(ear, 0, sizeof *ear);
    ear->take = take;
    ear->move = atomic_load(&hand->moves);
    ear->pos = pos;
    ear->speed = step;
    ear->level = 1;
    ear->since = rate;
  }
  float other_l[STEP * 8], other_r[STEP * 8];
  bool leaves = holding == LEAVING, back = false;
  if (leaves && atomic_load(&hand->anew) && !ear->drained) {
    output_render(output, other_l, other_r, FADE);            // what the ring still had of before goes out unheard
    ear->drained = true;
  }
  if (leaves) back = !atomic_load(&hand->anew) || output_pending(output) >= frames || atomic_load_explicit(&output->complete, RELAXED);
  if (atomic_load(&hand->how) == STREAM_BY_RECORD && !leaves) by_record(hand, left, right, frames, step, rate);
  else by_line(hand, left, right, frames, step, rate, !leaves);
  atomic_store(&hand->heard, ear->pos);
  float loud = atomic_load(&hand->gain) * atomic_load_explicit(&output->volume, RELAXED);
  // It comes out of what the ring had, and goes back into it.
  uint32_t some = frames < FADE ? frames : FADE;
  bool enters = ear->in < 1;
  for (uint32_t i = 0; i < frames; i++) {
    left[i] = fmaxf(-1, fminf(1, left[i] * loud));
    right[i] = fmaxf(-1, fminf(1, right[i] * loud));
  }
  if (enters || back) {
    for (uint32_t done = 0; done < (back ? frames : some);) {
      uint32_t n = (back ? frames : some) - done;
      if (n > STEP * 8) n = STEP * 8;
      output_render(output, other_l, other_r, n);
      for (uint32_t i = 0; i < n; i++) {
        float k = fminf((float)(done + i) / (float)some, 1);
        if (back) k = 1 - k;
        left[done + i] = left[done + i] * k + other_l[i] * (1 - k);
        right[done + i] = right[done + i] * k + other_r[i] * (1 - k);
      }
      done += n;
    }
    ear->in = 1;
  }
  if (back && atomic_load(&hand->takes) == take) {
    Holding was = LEAVING;
    atomic_compare_exchange_strong(&hand->holding, &was, AWAY);
  }
  *real = frames;
  return true;
}
