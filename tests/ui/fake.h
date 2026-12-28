#pragma once
#include "stream_core.h"
extern double fake_now;        // the player's clock
extern long fake_held;         // snapshots not yet released
extern int fake_playlists;     // how many there are; below 0 no albums either
void fake_open(void);
void fake_play(int album, int song, uint32_t ms);
extern char fake_did[256];      // what the core was asked to do: "play next add seek "
extern uint64_t fake_moved;    // the last song moved in the queue
