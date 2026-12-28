#pragma once
#include "stream_core.h"
extern double fake_now;        // the player's clock
extern long fake_held;         // snapshots not yet released
extern int fake_playlists;     // how many there are; below 0 no albums either
void fake_open(void);
void fake_play(int album, int song, uint32_t ms);
extern char fake_did[256];      // what the core was asked to do: "play next add seek "
extern const char **fake_words; // six other lines to sing, or NULL
extern int fake_lines;         // how many of them there are
extern uint32_t fake_removed;  // how many songs were taken out of a playlist
extern uint64_t fake_before;   // what a song was put before in its playlist
StreamItem fake_playlist(int playlist);
void fake_lose(int playlist);  // its first song is gone
void fake_duet(const char *all, const char *a, const char *b);   // who the song that plays is by
extern uint64_t fake_moved;    // the last song moved in the queue
extern bool fake_silent;       // nothing plays, whatever is asked for
