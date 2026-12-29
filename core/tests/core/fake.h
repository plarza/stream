// The outside world, faked: Spotify's Web API, soundcloud.com, SoundCloud's API and its CDN, Last.fm, LRCLIB and the
// Stream node of before, on one local port. Each test gets its own, with its own catalogue.
#pragma once

#include "app/core.h"

#define SOUNDCLOUD_TOKEN "2-123456-7-abcdef"  // what a SoundCloud sign-in hands over

typedef struct {
  char id[64];
  char name[128];
  StreamTexts songs;  // from malloc
} FakeList;

typedef struct {
  char hash[65];
  AzaBuf bytes;
} FakeFile;

// Texts are JSON, from malloc.
typedef struct {
  pthread_mutex_t lock;
  int port;
  char url[64];
  StreamTexts spotify;            // its catalogue: what its search finds
  StreamTexts spotify_artists;    // which its search finds by name, as the next two
  StreamTexts spotify_found;
  StreamTexts spotify_shows;
  StreamTexts spotify_albums;     // whole, as their page has them
  StreamTexts spotify_saved;      // the albums saved in your library, and the artists followed
  StreamTexts spotify_followed;
  StreamTexts episodes;
  AZA_LIST(FakeList) spotify_lists;
  char closed[64];                // a playlist Spotify keeps from its Web API
  StreamTexts saved;              // what was saved or taken out: "DELETE spotify:album:dusk"
  StreamTexts soundcloud;
  StreamTexts soundcloud_users;
  AZA_LIST(FakeList) soundcloud_lists;
  AZA_LIST(FakeFile) node_files;
  char client_id[64];             // the web player's right now: SoundCloud turns it over now and then
  bool offline;                   // nothing answers: the connection is closed
  size_t lastfm;                  // calls that aren't a sign-in
  char *lyrics;                   // LRCLIB's one song
  char *deezer, *itunes;          // what either finds, whatever it is asked
  StreamTexts requests;           // "GET /sc-api/search/tracks"
} World;

World *world_new(void);  // never freed: its threads end with the process
void world_add(World *world, StreamTexts *list, const char *format, ...) __attribute__((format(printf, 3, 4)));
void world_song(World *world, const char *id, const char *title, const char *artist, uint32_t ms, const char *isrc);  // on Spotify
// A SoundCloud upload. `encrypted`: only offered as DRM, like most major-label releases. `extra`: more fields, or "".
void world_upload(World *world, uint64_t n, const char *title, const char *user, uint32_t ms, const char *isrc, bool encrypted, const char *extra);
FakeList *world_list(World *world, bool spotify, const char *id, const char *name, const char *songs);  // its songs, by spaces
char *world_list_text(World *world, bool spotify, size_t at);  // "name: song song", or NULL
size_t world_requests(World *world, const char *part);
void world_offline(World *world, bool offline);
