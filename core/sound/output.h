// The way from the decoder to the device.
//
// The decoder writes interleaved stereo at the device's rate into a ring without locks. The device's own
// thread takes it out: it never waits, allocates or asks the system for anything. Frames are counted at both
// ends, so what is heard, and where it is in the song, is known exactly while the next song is already being
// decoded.
//
// The ring holds twice what is kept ahead. The decoder fills it, sleeps until six seconds are left and fills it again: a
// processor that wakes every few seconds instead of a hundred times each.
#pragma once

#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>

#include "sound.h"

enum {
  RING = 1 << 20,        // frames: 21.8 s at 48 kHz, 5.5 s at 192 kHz; 8 MiB, of which only what is ahead is ever touched
  AHEAD_MS = 6000,       // the decoder fills it up, and again once there is no more than this
  HEARD_KEPT = 1 << 14,  // a device may take 4,096 at once, long before they're heard
};
#define NEVER UINT64_MAX

typedef struct {
  float *ring;
  os_unfair_lock writing;
  _Atomic bool rendering;  // someone is in `output_render`: there is one device, but its thread changes with it
  float level;             // theirs who are

  _Atomic uint64_t written;  // frames, ever
  _Atomic uint64_t played;
  // From this frame on, up to `to`, nothing is to be heard any more. The device leaves it out when it gets
  // there; `NEVER` when there's no such place.
  _Atomic uint64_t from;
  _Atomic uint64_t to;
  _Atomic bool now;             // leave now, not at the end of a song: fades out first
  _Atomic uint64_t generation;  // goes up with every jump: what an older one still decodes is thrown away

  _Atomic bool playing;
  _Atomic uint32_t rate;
  _Atomic float volume;
  _Atomic uint64_t missed;  // frames of silence while playing with more to come
  _Atomic bool complete;    // nothing more comes after what's written

  _Atomic bool watched;  // somebody looks at `heard`
  _Atomic float heard[HEARD_KEPT];
  _Atomic uint64_t heard_count;
  _Atomic uint64_t last_took;  // how many frames the device took last, and when, in nanoseconds
  _Atomic uint64_t last_at;

  // The decoder sleeps here while the ring is full or the player is paused.
  pthread_mutex_t sleeping;
  pthread_cond_t room;
} Output;

void output_open(Output *output);
void output_close(Output *output);
uint64_t output_piece_left(Output *output);  // of what the device took last, the frames there wasn't time for since

static inline uint64_t output_generation(Output *output) {
  return atomic_load_explicit(&output->generation, memory_order_acquire);
}
static inline uint64_t output_played(Output *output) {
  return atomic_load_explicit(&output->played, memory_order_acquire);
}
static inline uint64_t output_written(Output *output) {
  return atomic_load_explicit(&output->written, memory_order_acquire);
}
static inline bool output_playing(Output *output) {
  return atomic_load_explicit(&output->playing, memory_order_acquire);
}
uint32_t output_rate(Output *output);
void output_set_rate(Output *output, uint32_t rate);
void output_set_volume(Output *output, float volume);
void output_set_playing(Output *output, bool on);
void output_set_complete(Output *output, bool on);
uint64_t output_cut_end(Output *output);  // up to where a cut goes that the device hasn't come to yet; 0: there is none
uint64_t output_pending(Output *output);  // frames still to be heard

// Throws away what comes from `frame` on: the start of a song that isn't next any more; or, with 0, all that
// wasn't heard yet. Stops who is writing. Answers the new generation.
uint64_t output_cut_from(Output *output, uint64_t frame);
uint64_t output_flush(Output *output);

// Writes frames, sleeping whenever the ring is full until it's half empty. `rested` is called after each sleep:
// the moment to do what can wait. False once a jump made this writer stale.
bool output_write(Output *output, const float *stereo, size_t frames, uint64_t generation, void (*rested)(void *context), void *context);

void output_wake(Output *output);  // whoever sleeps looks at how things stand
// Sleeps until `ready`, or for `ms` at most (`AZA_FOREVER`: never), or until it's woken once.
void output_sleep(Output *output, uint32_t ms, bool (*ready)(void *context), void *context);

uint32_t output_render(Output *output, float *left, float *right, uint32_t frames);
void output_watch(Output *output, bool on);
void output_heard(Output *output, float *out, size_t count);
