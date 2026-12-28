#include "output.h"

#include <mach/mach_time.h>
#include <math.h>
#include <stdlib.h>

#define RELAXED memory_order_relaxed
#define ACQUIRE memory_order_acquire
#define RELEASE memory_order_release

// Frames a fade takes, so nothing clicks: pausing, resuming, jumping, the volume.
#define FADE 512.0f

static mach_timebase_info_data_t timebase;

static uint64_t nanoseconds(void) {
  return mach_absolute_time() * timebase.numer / timebase.denom;
}

void output_open(Output *output) {
  mach_timebase_info(&timebase);
  memset((void *)output, 0, sizeof *output);
  output->ring = AZA_ARRAY(float, (size_t)RING * 2);
  output->writing = OS_UNFAIR_LOCK_INIT;
  atomic_init(&output->from, NEVER);
  atomic_init(&output->rate, 48000);
  atomic_init(&output->volume, 1.0f);
  atomic_init(&output->complete, true);
  pthread_mutex_init(&output->sleeping, NULL);
  pthread_cond_init(&output->room, NULL);
}

void output_close(Output *output) {
  free(output->ring);
  pthread_mutex_destroy(&output->sleeping);
  pthread_cond_destroy(&output->room);
}

// ---- how things stand -----------------------------------------------------------------------------

uint32_t output_rate(Output *output) {
  uint32_t rate = atomic_load_explicit(&output->rate, RELAXED);
  return rate ? rate : 1;
}

void output_set_rate(Output *output, uint32_t rate) {
  atomic_store_explicit(&output->rate, rate, RELAXED);
}

void output_set_volume(Output *output, float volume) {
  atomic_store_explicit(&output->volume, volume > 0 ? fminf(volume, 1) : 0, RELAXED);
}

void output_set_playing(Output *output, bool on) {
  atomic_store_explicit(&output->playing, on, RELEASE);
  output_wake(output);
}

void output_set_complete(Output *output, bool on) {
  atomic_store_explicit(&output->complete, on, RELEASE);
}

static uint64_t less(uint64_t a, uint64_t b) {
  return a > b ? a - b : 0;
}

uint64_t output_cut_end(Output *output) {
  return atomic_load_explicit(&output->from, ACQUIRE) == NEVER ? 0 : atomic_load_explicit(&output->to, ACQUIRE);
}

uint64_t output_pending(Output *output) {
  uint64_t written = output_written(output);
  uint64_t played = output_played(output);
  uint64_t from = atomic_load_explicit(&output->from, ACQUIRE);
  uint64_t cut = 0;
  if (from != NEVER) cut = less(atomic_load_explicit(&output->to, ACQUIRE), from > played ? from : played);
  return less(less(written, played), cut);
}

// ---- jumping --------------------------------------------------------------------------------------

// Takes out what a jump made stale. For whoever is `rendering`.
static void leave_out(Output *output, uint64_t from, uint64_t played) {
  uint64_t stale = less(atomic_load_explicit(&output->to, ACQUIRE), played);
  uint64_t there = output_written(output) - played;
  atomic_store_explicit(&output->played, played + (stale < there ? stale : there), RELEASE);
  // Unless it was moved meanwhile, that's done.
  if (atomic_load_explicit(&output->to, ACQUIRE) <= atomic_load_explicit(&output->played, RELAXED)) {
    atomic_compare_exchange_strong(&output->from, &from, NEVER);
  }
}

static uint64_t cut(Output *output, bool all, uint64_t frame) {
  uint64_t generation = atomic_fetch_add(&output->generation, 1) + 1;
  output_wake(output);
  // Whoever holds this has written its last: it looks at the generation first.
  os_unfair_lock_lock(&output->writing);
  uint64_t at = output_written(output);
  uint64_t pending = atomic_load_explicit(&output->from, ACQUIRE);
  bool leaving = pending != NEVER && atomic_load_explicit(&output->now, ACQUIRE);
  atomic_store_explicit(&output->to, at, RELEASE);
  // An earlier cut that wasn't reached yet stays where it was.
  uint64_t from = all ? 0 : frame < pending ? frame : pending;
  atomic_store_explicit(&output->now, all || leaving, RELEASE);
  atomic_store_explicit(&output->from, at > output_played(output) ? from : NEVER, RELEASE);
  atomic_store_explicit(&output->complete, false, RELEASE);
  // Stopped, the device won't come to take it out, and the new song needs the room.
  if (!output_playing(output) && !atomic_exchange_explicit(&output->rendering, true, ACQUIRE)) {
    from = atomic_load_explicit(&output->from, ACQUIRE);
    uint64_t played = output_played(output);
    if (output->level == 0 && from != NEVER && played >= from) leave_out(output, from, played);
    atomic_store_explicit(&output->rendering, false, RELEASE);
  }
  os_unfair_lock_unlock(&output->writing);
  return generation;
}

uint64_t output_cut_from(Output *output, uint64_t frame) {
  return cut(output, false, frame);
}

uint64_t output_flush(Output *output) {
  return cut(output, true, 0);
}

// ---- the decoder's side ---------------------------------------------------------------------------

void output_wake(Output *output) {
  pthread_mutex_lock(&output->sleeping);
  pthread_cond_broadcast(&output->room);
  pthread_mutex_unlock(&output->sleeping);
}

void output_sleep(Output *output, uint32_t ms, bool (*ready)(void *context), void *context) {
  pthread_mutex_lock(&output->sleeping);
  while (!ready(context)) {
    if (ms != AZA_FOREVER) {
      struct timespec time = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000};
      pthread_cond_timedwait_relative_np(&output->room, &output->sleeping, &time);
      break;
    }
    pthread_cond_wait(&output->room, &output->sleeping);
  }
  pthread_mutex_unlock(&output->sleeping);
}

typedef struct {
  Output *output;
  uint64_t generation;
  bool playing;
} Writer;

static uint64_t held(Output *output) {
  return less(output_written(output), output_played(output));
}

static uint64_t ahead(Output *output) {
  uint64_t frames = (uint64_t)output_rate(output) * AHEAD_MS / 1000;
  return frames < RING / 2 ? frames : RING / 2;
}

static bool may_write(void *context) {
  Writer *writer = context;
  Output *output = writer->output;
  return held(output) <= ahead(output) || output_generation(output) != writer->generation || output_playing(output) != writer->playing;
}

static void wait_for_room(Output *output, uint64_t generation) {
  while (held(output) > ahead(output) && output_generation(output) == generation) {
    Writer writer = {.output = output, .generation = generation, .playing = output_playing(output)};
    // Paused, nothing leaves the ring: whoever plays again wakes this.
    uint32_t wait = AZA_FOREVER;
    if (writer.playing) {
      uint64_t frames = less(held(output), ahead(output));
      // What was cut out is still counted until the device comes to it, and gone all at once then.
      uint64_t from = atomic_load_explicit(&output->from, ACQUIRE);
      uint64_t until = from == NEVER ? NEVER : less(from, output_played(output));
      uint64_t ms = (frames < until ? frames : until) * 1000 / output_rate(output);
      wait = ms < 16 ? 16 : (uint32_t)ms;
    }
    output_sleep(output, wait, may_write, &writer);
  }
}

// As much as there's room for.
static size_t write_some(Output *output, const float *stereo, size_t frames) {
  uint64_t written = atomic_load_explicit(&output->written, RELAXED);
  // As much as twice what is kept ahead: what is decoded further is thrown away by a jump.
  uint64_t most = ahead(output) * 2;
  uint64_t there = written - output_played(output);
  size_t room = there < most ? (size_t)(most - there) : 0;
  size_t count = frames < room ? frames : room;
  size_t at = written % RING;
  size_t first = count < RING - at ? count : RING - at;
  memcpy(output->ring + at * 2, stereo, first * 2 * sizeof(float));
  memcpy(output->ring, stereo + first * 2, (count - first) * 2 * sizeof(float));
  atomic_store_explicit(&output->written, written + count, RELEASE);
  return count;
}

bool output_write(Output *output, const float *stereo, size_t frames, uint64_t generation, void (*rested)(void *context), void *context) {
  while (frames) {
    os_unfair_lock_lock(&output->writing);
    bool stale = output_generation(output) != generation;
    size_t wrote = stale ? 0 : write_some(output, stereo, frames);
    os_unfair_lock_unlock(&output->writing);
    if (stale) return false;
    stereo += wrote * 2;
    frames -= wrote;
    if (wrote) continue;
    wait_for_room(output, generation);
    if (rested) rested(context);
  }
  return output_generation(output) == generation;
}

// ---- what moves with the music --------------------------------------------------------------------

void output_watch(Output *output, bool on) {
  atomic_store_explicit(&output->watched, on, RELAXED);
}

// Costs nothing while nobody looks.
static void remember(Output *output, const float *stereo, size_t frames, uint64_t *count) {
  for (size_t i = 0; i < frames; i++) {
    atomic_store_explicit(&output->heard[*count % HEARD_KEPT], (stereo[2 * i] + stereo[2 * i + 1]) * 0.5f, RELAXED);
    ++*count;
  }
}

uint64_t output_piece_left(Output *output) {
  uint64_t took = atomic_load_explicit(&output->last_took, RELAXED);
  uint64_t since = less(nanoseconds(), atomic_load_explicit(&output->last_at, RELAXED));
  return since < 1000000000 ? less(took, since * output_rate(output) / 1000000000) : 0;
}

void output_heard(Output *output, float *out, size_t count) {
  uint64_t all = atomic_load_explicit(&output->heard_count, ACQUIRE);
  uint64_t took = atomic_load_explicit(&output->last_took, RELAXED);
  // Taken all at once, heard one after the other.
  uint64_t since = less(nanoseconds(), atomic_load_explicit(&output->last_at, RELAXED));
  uint64_t rate = output_rate(output);
  uint64_t heard = since < 1000000000 ? since * rate / 1000000000 : rate;
  // `took` may be of a later moment than `all`.
  uint64_t end = less(all, took) + (heard < took ? heard : took);
  for (size_t i = 0; i < count; i++) out[i] = atomic_load_explicit(&output->heard[(end + HEARD_KEPT - count + i) % HEARD_KEPT], RELAXED);
}

// ---- the device's side ----------------------------------------------------------------------------

// Frames from the ring to both channels, the level going towards `target` by a step each.
static void copy_out(Output *output, uint64_t played, size_t frames, float target, float *left, float *right) {
  size_t at = played % RING;
  float level = output->level;
  for (size_t done = 0; done < frames;) {
    size_t some = frames - done < RING - at ? frames - done : RING - at;
    const float *from = output->ring + at * 2;
    float *l = left + done;
    float *r = right + done;
    size_t i = 0;
    for (; i < some && level != target; i++) {
      level = target > level ? fminf(level + 1.0f / FADE, target) : fmaxf(level - 1.0f / FADE, target);
      l[i] = from[2 * i] * level;
      r[i] = from[2 * i + 1] * level;
    }
    for (; i < some; i++) {
      l[i] = from[2 * i] * target;
      r[i] = from[2 * i + 1] * target;
    }
    done += some;
    at = 0;
  }
  output->level = level;
}

static void look_on(Output *output, uint64_t played, size_t frames) {
  uint64_t count = atomic_load_explicit(&output->heard_count, RELAXED);
  size_t at = played % RING;
  size_t first = frames < RING - at ? frames : RING - at;
  remember(output, output->ring + at * 2, first, &count);
  remember(output, output->ring, frames - first, &count);
  atomic_store_explicit(&output->heard_count, count, RELEASE);
}

static uint32_t fill(Output *output, float *left, float *right, uint32_t frames) {
  uint32_t at = 0;
  bool playing = output_playing(output);
  while (at < frames) {
    uint64_t played = atomic_load_explicit(&output->played, RELAXED);
    uint64_t from = atomic_load_explicit(&output->from, ACQUIRE);
    bool leaving = from != NEVER && atomic_load_explicit(&output->now, ACQUIRE);
    if (from != NEVER && played >= from && !(leaving && output->level > 0)) {
      leave_out(output, from, played);
      continue;
    }
    float target = playing && !leaving ? atomic_load_explicit(&output->volume, RELAXED) : 0;
    if (target == 0 && output->level == 0 && !playing) break;
    uint64_t there = output_written(output) - played;
    if (from != NEVER && !leaving && there > from - played) there = from - played;
    if (leaving) {
      uint64_t fade = (uint64_t)ceilf(output->level * FADE);
      if (there > fade) there = fade;
    }
    uint32_t some = there < frames - at ? (uint32_t)there : frames - at;
    if (some == 0 && leaving) {
      // Nothing left to fade.
      output->level = 0;
      continue;
    }
    if (some == 0) break;
    if (atomic_load_explicit(&output->watched, RELAXED)) look_on(output, played, some);
    copy_out(output, played, some, target, left + at, right + at);
    atomic_store_explicit(&output->played, played + some, RELEASE);
    at += some;
  }
  if (at < frames && playing && !atomic_load_explicit(&output->complete, RELAXED)) {
    atomic_fetch_add_explicit(&output->missed, frames - at, RELAXED);
  }
  return at;
}

uint32_t output_render(Output *output, float *left, float *right, uint32_t frames) {
  uint32_t real = 0;
  if (!atomic_exchange_explicit(&output->rendering, true, ACQUIRE)) {
    real = fill(output, left, right, frames);
    if (real) {
      atomic_store_explicit(&output->last_took, real, RELAXED);
      atomic_store_explicit(&output->last_at, nanoseconds(), RELAXED);
    }
    atomic_store_explicit(&output->rendering, false, RELEASE);
  }
  // What isn't there is silence.
  memset(left + real, 0, (frames - real) * sizeof(float));
  memset(right + real, 0, (frames - real) * sizeof(float));
  return real;
}
