// One device running Stream, an ear for it, and Spotify's streaming, invented: every song is a short Ogg file, and
// the connection breaks when a test says so.
#pragma once

#include "fake.h"
#include "tests/fake_log.h"
#include "tests/test.h"

// ---- Spotify's streaming --------------------------------------------------------------------------------

typedef struct {
  StreamSession session;  // the connector and every session it makes are one thing here
  _Atomic uint32_t holds;
  _Atomic bool live;
  _Atomic bool shut;             // nobody is let in
  _Atomic uint32_t logins;
  _Atomic uint64_t breaks_after; // bytes a song gives before its connection breaks; 0: it doesn't
  _Atomic uint32_t refusals;     // songs whose key is turned down so many times still
  _Atomic uint32_t opened;
  pthread_mutex_t lock;
  const char *follow_on[4];      // titles, or NULL
  const char *overview;          // the answer to its artist query, JSON, or NULL
} Line;

#define LINE_SOUND "../tests/library/Gapless/ogg1.ogg"

// ---- a device -------------------------------------------------------------------------------------------

typedef struct {
  char key[32];
  char *value;
} Secret;

typedef struct Device {
  StreamCore *core;
  char dir[64];
  World *world;       // or NULL: nothing answers
  Line *line;
  bool phone;
  const char *old_node;
  pthread_mutex_t lock;
  Secret secrets[8];
  char messages[16][256];
  size_t message_count;
  char link[512];
  FakeClient *client;
} Device;

typedef struct {
  World *world;
  bool phone;
  bool spotify;                 // signed in to Spotify's account, and for playback
  void (*before)(Device *device);  // before the core first opens
} Setup;

Device *device_new(Setup setup);
Device *device_mac(void);               // with the test library as its music folder
Device *device_phone(void);
Device *device_online(World *world);    // the same Mac, signed in to the invented Spotify
void device_scan(Device *d);
void device_ends(Device *d);            // the music ends with the last song: autoplay is off
void device_again(Device *d);           // the app is gone and started again
void device_free(Device *d);
void device_join(Device *d, FakeNode *node, uint8_t id);
void device_leave_account(Device *d);
void set_secret(Device *d, const char *key, const char *value);
bool has_secret(Device *d, const char *key);

void pump(Device *d);  // what the main thread does each frame
bool until(Device *d, uint32_t seconds, const char *what, bool (*so)(Device *d, void *context), void *context);

// What came of something asked for.
typedef struct {
  _Atomic bool done;
  StreamError error;
  char message[256];
  char text[1024];
  StreamId item;
  char title[256];
} Got;
void got_it(void *context, const StreamAnswer *answer);
// `GOT(d, stream_refresh_library(d->core, true, got_it, &got))`: asks, and waits for the answer in `got`.
#define GOT(d, ask) \
  ({                \
    Got got = {0};  \
    ask;            \
    wait_for(d, &got, #ask); \
    got;            \
  })
void wait_for(Device *d, Got *got, const char *what);
#define FINE(d, ask)                       \
  do {                                     \
    Got fine_ = GOT(d, ask);               \
    CHECK_STR(aza_str(fine_.message), ""); \
  } while (0)

// ---- what it shows, through the snapshots the app has -----------------------------------------------------
//
// Each waits until it's what it should be, for some seconds, and says what it is when it isn't. Titles are joined
// with "|".

#define SONGS(d, list, want) songs_are(d, list, (StreamOrder){0}, want, __FILE__, __LINE__)
#define SORTED(d, list, order, want) songs_are(d, list, order, want, __FILE__, __LINE__)
#define SHELF(d, kind, want) shelf_is(d, kind, "", want, __FILE__, __LINE__)
#define PINS(d, want) pins_are(d, want, __FILE__, __LINE__)
#define PLAYS(d, want) plays_are(d, want, __FILE__, __LINE__)
#define QUEUE(d, part, want) queue_is(d, part, want, __FILE__, __LINE__)  // 'u'p next, 'c'ontext or 'a'utoplay
#define PLAYING(d, want) CHECK_STR(aza_str(playing(d)), want)
void songs_are(Device *d, StreamList list, StreamOrder order, const char *want, const char *file, int line);
void shelf_is(Device *d, StreamShelfKind kind, const char *find, const char *want, const char *file, int line);
void pins_are(Device *d, const char *want, const char *file, int line);
void queue_is(Device *d, char part, const char *want, const char *file, int line);
void plays_are(Device *d, const char *want, const char *file, int line);
size_t count_songs(Device *d, StreamList list);
StreamItem item_named(Device *d, StreamShelfKind kind, const char *title);  // texts for good
StreamTrack song_named(Device *d, const char *title);                       // of your files
StreamId row_key(Device *d, StreamList list, uint32_t at);
StreamTrack row_track(Device *d, StreamList list, uint32_t at);
const StreamPage *page_of(Device *d, StreamId id);  // a snapshot, once one is known
bool no_page_of(Device *d, StreamId id);             // none is known, or soon none
bool wait_page(Device *d, StreamId id, bool (*so)(const StreamPage *page));
const char *playing(Device *d);  // the title, for good
StreamStatus status(Device *d);
const char *said(Device *d, size_t at);  // a message, or ""
size_t queue_titles(Device *d, char part, char *out, size_t room);  // 'u'p next, 'c'ontext or 'a'utoplay, joined
bool is_sent(Device *d);  // every song's file is here or known to be in the account, and nothing waits
StreamList these(Device *d, const char *titles);  // your files with these titles, by "|"
void play(Device *d, StreamList list, StreamId key);

// ---- an ear ---------------------------------------------------------------------------------------------
//
// The audio device: takes sound out as fast as it comes, and keeps it.
typedef struct {
  Device *device;
  float *left;
  size_t count;
  size_t room;
} Ear;
Ear ear_on(Device *d, uint32_t rate);
size_t ear_pull(Ear *ear, uint32_t frames);  // answers how many were real
void ear_hear(Ear *ear, size_t frames);      // waits for so many
void ear_hear_out(Ear *ear);                 // all there is until the player stops
void ear_free(Ear *ear);
