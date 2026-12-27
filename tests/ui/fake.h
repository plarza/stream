#pragma once
#include "stream_core.h"
extern double fake_now;        // the player's clock
extern long fake_held;         // snapshots not yet released
extern int fake_playlists;     // how many there are; below 0 no albums either
void fake_open(void);
void fake_play(int album, int song, uint32_t ms);
