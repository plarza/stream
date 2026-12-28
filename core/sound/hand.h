// The song playing, in the hand: moved along its line, or turned as a record. What is under the hand is heard at once, from pieces of the
// song that are decoded round it. The queue, the ring and all that is told of them know nothing of it: they go on where they were, or
// from where it is let go of.
#pragma once

#include "output.h"

typedef struct Hand Hand;
Hand *hand_new(const StreamSupply *supply);
void hand_free(Hand *hand);  // nobody renders any more

// Not from the device's thread, by one at a time.
void hand_take(Hand *hand, const StreamTrack *track, StreamGrip how, uint32_t ms);
uint32_t hand_move(Hand *hand, uint32_t ms);  // answers what is heard
uint32_t hand_at(Hand *hand);
// `anew`: the ring is about to have other sound. Until it does what the hand had goes on.
void hand_let_go(Hand *hand, bool anew);
bool hand_holds(Hand *hand);

// The device's thread. False: there is nothing in the hand, or not yet, and the ring is what is heard.
bool hand_render(Hand *hand, Output *output, float *left, float *right, uint32_t frames, uint32_t *real);
