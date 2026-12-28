// One song into the next, as a DJ would: on the beat, the bass changing hands, the first song's tempo bent to the second's.
#pragma once

#include "sound.h"

// The beat of a stretch of music. `sure` is 0 where there's none to go by.
typedef struct {
  double period;  // frames from beat to beat
  double beat;    // the frame of one that begins a bar
  float sure;
  size_t first;   // where there is sound,
  size_t loud;    // where it was last as loud as the music itself,
  size_t last;    // and where the last of it is
  float chroma[12];
} Pulse;
// `known`: the period it had elsewhere in the same song, or 0.
Pulse stream_pulse(const float *stereo, size_t frames, uint32_t rate, double known);

typedef struct {
  size_t from;     // the first song is as it was up to here
  float *sound;    // what comes then, both in one: stereo, to be freed
  size_t frames;
  size_t turn;     // from here on in it, it's the second song that plays,
  size_t turn_at;  // which is here by then
  size_t next;     // and goes on from here by itself
  float beats;     // so long they play together; 0: there was no beat to go by
  float bent;      // how much faster the first was made to go
  double period;   // the second's beat, for when it is the first; 0: not known
} Mix;
// `end`: the last of a song, whose beat was `known` when it began; `start`: the first of the next. False when they're best played one after the other.
bool stream_mix(const float *end, size_t end_frames, const float *start, size_t start_frames, uint32_t rate, double known, Mix *mix);
