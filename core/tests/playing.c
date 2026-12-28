// What is heard: gapless, on the frame, and through whatever happens to the queue, the network or the device.
// The songs are the recording in tests/library/Gapless, cut in three; the ear is this program's own.
#include "tests/test.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>

#include "sound/inside.h"

enum { FADE_ = 512, CUT1 = 32003, CUT2 = 60001, CUT3 = 88200 };

// The left channel's frame `i`.
static float wave(double i, double rate) {
  double t = i / rate * 2 * M_PI;
  return (float)(0.3 * sin(443 * t) + 0.2 * sin(997 * t + 0.5));
}

// ---- songs, and where they come from ---------------------------------------------------------------

typedef struct {
  StreamPlaying *playing;
  _Atomic uint32_t breaks_after;  // the next song opened loses its connection after so many bytes
  _Atomic uint32_t opened;
  _Atomic uint32_t left_at;       // where an episode was left
  _Atomic uint32_t prepared;
  pthread_mutex_t lock;
  AzaBuf said;       // the events, a letter each
  AzaBuf failed;     // the last message
  AzaBuf saved;
  uint32_t index;
  uint32_t ms;
  char finished[32];
} Fake;

typedef struct {
  StreamBytes bytes;
  StreamBytes *file;
  uint32_t left;
  bool breaks;
} Breaking;

static ptrdiff_t breaking_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  Breaking *breaking = (Breaking *)bytes;
  if (breaking->breaks && breaking->left == 0) {
    aza_fail(error, AZA_NO_NETWORK, "lost the connection to Spotify");
    return -1;
  }
  if (breaking->breaks && length > breaking->left) length = breaking->left;
  ptrdiff_t got = breaking->file->read(breaking->file, out, length > 4096 ? 4096 : length, error);
  if (breaking->breaks && got > 0) breaking->left -= (uint32_t)got;
  return got;
}

static bool breaking_seek(StreamBytes *bytes, uint64_t to) {
  Breaking *breaking = (Breaking *)bytes;
  return breaking->file->seek(breaking->file, to);
}

static uint64_t breaking_length(StreamBytes *bytes) {
  Breaking *breaking = (Breaking *)bytes;
  return breaking->file->length(breaking->file);
}

static void breaking_close(StreamBytes *bytes) {
  Breaking *breaking = (Breaking *)bytes;
  breaking->file->close(breaking->file);
  free(breaking);
}

// ---- a song of drums, "drums 120 900": so many beats a minute, each with a sound of that pitch -----------------

enum { DRUMS_MS = 96000, DRUMS = DRUMS_MS / 10 * 441 };
typedef struct {
  StreamBytes bytes;
  uint8_t *all;
  size_t length;
  size_t at;
} Drums;

static float drum_at(double t, double bpm, double pitch) {
  double period = 60 / bpm;
  double n = floor(t / period);
  double in = t - n * period;
  return (float)((fmod(n, 4) == 0 ? 0.5 : 0.25) * sin(2 * M_PI * 60 * in) * exp(-in * 14) + (in < .5 ? 0.25 * sin(2 * M_PI * pitch * in) * exp(-in * 30) : 0));
}

static float drum(size_t i, double bpm, double pitch) {
  return drum_at((double)i / 44100, bpm, pitch);
}

static ptrdiff_t drums_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  (void)error;
  Drums *drums = (Drums *)bytes;
  size_t left = drums->at < drums->length ? drums->length - drums->at : 0;
  if (length > left) length = left;
  memcpy(out, drums->all + drums->at, length);
  drums->at += length;
  return (ptrdiff_t)length;
}

static bool drums_seek(StreamBytes *bytes, uint64_t to) {
  ((Drums *)bytes)->at = to;
  return true;
}

static uint64_t drums_length(StreamBytes *bytes) {
  return ((Drums *)bytes)->length;
}

static void drums_close(StreamBytes *bytes) {
  free(bytes);
}

static StreamBytes *drums_open(const char *title) {
  double bpm;
  double pitch;
  sscanf(title, "drums %lf %lf", &bpm, &pitch);
  static struct { char title[32]; uint8_t *all; } made[8];
  static pthread_mutex_t making = PTHREAD_MUTEX_INITIALIZER;
  Drums *drums = AZA_NEW(Drums);
  drums->bytes = (StreamBytes){drums_read, drums_seek, drums_length, drums_close, NULL};
  drums->length = 44 + DRUMS * 4;
  pthread_mutex_lock(&making);
  size_t place = 0;
  while (made[place].all && strcmp(made[place].title, title) != 0) place++;
  drums->all = made[place].all;
  if (drums->all) {
    pthread_mutex_unlock(&making);
    return &drums->bytes;
  }
  strlcpy(made[place].title, title, sizeof made[place].title);
  drums->all = made[place].all = aza_alloc(drums->length);
  uint32_t head[11] = {0x46464952, 36 + DRUMS * 4, 0x45564157, 0x20746d66, 16, 1 << 16 | 3, 44100, 44100 * 4, 32 << 16 | 4, 0x61746164, DRUMS * 4};
  memcpy(drums->all, head, 44);
  for (size_t i = 0; i < DRUMS; i++) {
    float x = drum(i, bpm, pitch);
    memcpy(drums->all + 44 + i * 4, &x, 4);
  }
  pthread_mutex_unlock(&making);
  return &drums->bytes;
}

static bool fake_here(void *context, const StreamTrack *track) {
  (void)context;
  (void)track;
  return true;
}

static bool fake_open(void *context, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  Fake *fake = context;
  atomic_fetch_add(&fake->opened, 1);
  // A song that never comes.
  if (strcmp(track->title, "never") == 0) {
    while (aza_sleep(cancel, 1 << 10)) {
    }
    return aza_fail(error, AZA_CANCELLED, "nobody waits");
  }
  if (strncmp(track->title, "drums", 5) == 0) {
    *opened = (StreamOpened){.bytes = drums_open(track->title), .extension = "wav", .gain = stream_gain_none};
    return true;
  }
  if (strcmp(track->title, "gone") == 0) return aza_fail(error, AZA_MISSING, "the file of “gone” isn't there");
  char path[256];
  const char *dot = strchr(track->title, '.');
  snprintf(path, sizeof path, "../tests/library/%s/%s", dot[1] == ' ' ? "Music" : "Gapless", track->title);
  Breaking *breaking = AZA_NEW(Breaking);
  breaking->bytes = (StreamBytes){breaking_read, breaking_seek, breaking_length, breaking_close, NULL};
  breaking->file = stream_open_file(path, error);
  if (!breaking->file) {
    free(breaking);
    return false;
  }
  breaking->left = atomic_exchange(&fake->breaks_after, 0);
  breaking->breaks = breaking->left > 0;
  strlcpy(opened->extension, strrchr(track->title, '.') + 1, sizeof opened->extension);
  opened->bytes = &breaking->bytes;
  opened->gain = stream_gain_none;
  return true;
}

static void fake_prepare(void *context, const StreamTrack *track) {
  (void)track;
  atomic_fetch_add(&((Fake *)context)->prepared, 1);
}

static uint32_t fake_starts_at(void *context, const StreamTrack *track) {
  return stream_is_episode(track) ? atomic_load(&((Fake *)context)->left_at) : 0;
}

static void fake_tell(void *context, const StreamEvent *event) {
  static const char LETTERS[] = {'.', 'b', 'c', 'h', 'q', 'p', 'f', '!'};
  Fake *fake = context;
  pthread_mutex_lock(&fake->lock);
  if (event->kind != STREAM_EVENT_CHANGED && event->kind != STREAM_EVENT_PLACE) aza_add_byte(&fake->said, (uint8_t)LETTERS[event->kind]);
  if (event->kind == STREAM_EVENT_FAILED) {
    aza_clear(&fake->failed);
    aza_add_text(&fake->failed, event->message);
  }
  if (event->kind == STREAM_EVENT_QUEUE) {
    aza_clear(&fake->saved);
    aza_add(&fake->saved, event->saved);
  }
  if (event->kind == STREAM_EVENT_PLACE) {
    fake->index = event->index;
    fake->ms = event->ms;
  }
  if (event->kind == STREAM_EVENT_FINISHED) strlcpy(fake->finished, event->track->title, sizeof fake->finished);
  pthread_mutex_unlock(&fake->lock);
}

static Fake *fake_new(void) {
  Fake *fake = AZA_NEW(Fake);
  pthread_mutex_init(&fake->lock, NULL);
  StreamSupply supply = {fake, fake_open, fake_prepare, fake_starts_at, fake_here};
  fake->playing = stream_playing_new(&supply, fake_tell, fake);
  return fake;
}

static void fake_free(Fake *fake) {
  stream_playing_free(fake->playing);
  aza_free(&fake->said);
  aza_free(&fake->failed);
  aza_free(&fake->saved);
  pthread_mutex_destroy(&fake->lock);
  free(fake);
}

static bool said(Fake *fake, const char *what) {
  pthread_mutex_lock(&fake->lock);
  bool there = aza_find(aza_all(&fake->said), aza_str(what)) >= 0;
  pthread_mutex_unlock(&fake->lock);
  return there;
}

static const StreamTrack *song_with_id(const char *id, const char *title, uint32_t ms) {
  return stream_track_copy(&(StreamTrack){.id = stream_id(id), .source = stream_source_of(stream_id(id)), .title = title, .artist = "", .album = "", .quality = "", .duration_ms = ms});
}

static const StreamTrack *song(const char *title, uint32_t ms) {
  char id[128];
  snprintf(id, sizeof id, "local:track:%s", title);
  return song_with_id(id, title, ms);
}

// "flac1.flac", and the two after it.
static void three(const char *format, const char *ending, const StreamTrack *out[3]) {
  static const uint32_t LENGTHS[3] = {726, 635, 640};
  for (int i = 0; i < 3; i++) {
    char title[32];
    snprintf(title, sizeof title, "%s%d.%s", format, i + 1, ending);
    out[i] = song(title, LENGTHS[i]);
  }
}

static void let_go(const StreamTrack *const *tracks, size_t count) {
  for (size_t i = 0; i < count; i++) aza_snap_drop(tracks[i]);
}

static void play(Fake *fake, const StreamTrack *const *tracks, size_t count) {
  stream_playing_play(fake->playing, tracks, count, 0, NULL, 0, false);
}

// ---- the ear --------------------------------------------------------------------------------------

typedef AZA_LIST(float) Ear;

static uint32_t pull(Fake *fake, Ear *ear, uint32_t frames) {
  float left[4096];
  float right[4096];
  uint32_t got = stream_playing_render(fake->playing, left, right, frames);
  for (uint32_t i = 0; i < got; i++) AZA_PUSH(ear, left[i]);
  return got;
}

static bool in_time(uint64_t until) {
  aza_sleep(NULL, 1);
  return aza_ticks_ms() < until;
}

// Hears so many frames, waiting for them.
static void hear(Fake *fake, Ear *ear, size_t frames) {
  uint64_t until = aza_ticks_ms() + (16 << 10);
  while (frames) {
    uint32_t got = pull(fake, ear, frames < 512 ? (uint32_t)frames : 512);
    frames -= got;
    if (got || in_time(until)) continue;
    CHECK_STR(AZA_STR("the sound stopped"), "it went on");
    return;
  }
}

static StreamPlayer state(Fake *fake) {
  const StreamPlayer *player = aza_look(stream_playing_state(fake->playing));
  StreamPlayer copy = *player;
  aza_snap_drop(player);
  return copy;
}

// All there is until the player stops.
static void hear_out(Fake *fake, Ear *ear) {
  uint64_t until = aza_ticks_ms() + (32 << 10);
  while (state(fake).status != STREAM_STOPPED) {
    while (pull(fake, ear, 512)) {
    }
    if (in_time(until)) continue;
    CHECK_STR(AZA_STR("the queue goes on"), "it ended");
    return;
  }
}

#define UNTIL(what)                                                    \
  do {                                                                 \
    uint64_t until_ = aza_ticks_ms() + (8 << 10);                      \
    while (!(what) && in_time(until_)) {                               \
    }                                                                  \
    CHECK(what);                                                       \
  } while (0)

static bool plays(Fake *fake, const char *title) {
  const StreamPlayer *player = aza_look(stream_playing_state(fake->playing));
  bool same = player->track && strcmp(player->track->title, title) == 0;
  aza_snap_drop(player);
  return same;
}

static float worst(const Ear *ear, size_t at, size_t from, size_t count) {
  float most = 0;
  for (size_t i = 0; i < count; i++) most = fmaxf(most, fabsf(ear->items[at + i] - wave((double)(from + i), 44100)));
  return most;
}

// ---- what is heard --------------------------------------------------------------------------------

static void an_album_cut_from_one_recording_is_heard_as_the_recording(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("flac", "flac", songs);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 3);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT3);
  if (ear.count == CUT3) CHECK(worst(&ear, 512, 512, CUT3 - 512) < 1.0f / 32000);
  UNTIL(said(fake, "bcf"));
  CHECK_STR(aza_str(fake->finished), "flac3.flac");
  // On a device with another rate the seams are as smooth as the rest, and every frame is at its place.
  ear.count = 0;
  stream_playing_set_device(fake->playing, 48000, 0);
  play(fake, songs, 3);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, 96000);
  float most = 0;
  for (size_t i = 1024; i + 1024 < ear.count; i++) most = fmaxf(most, fabsf(ear.items[i] - wave((double)i, 48000)));
  CHECK(most < 1.0f / 32000);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void songs_change_on_the_frame_and_the_place_is_what_is_heard(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("mp3", "mp3", songs);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 3);
  hear(fake, &ear, 22050);
  uint32_t ms = stream_playing_position(fake->playing);
  CHECK(ms >= 498 && ms <= 502);
  hear(fake, &ear, CUT1 - 22050 - 64);
  CHECK(plays(fake, "mp31.mp3"));
  hear(fake, &ear, 2048);
  UNTIL(plays(fake, "mp32.mp3"));
  CHECK(stream_playing_position(fake->playing) < 60);
  // Over AirPlay it's heard later than it's taken.
  stream_playing_set_device(fake->playing, 44100, 40);
  CHECK(stream_playing_position(fake->playing) < 20);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static uint32_t shown(Fake *fake, char *titles, size_t size, bool added) {
  const StreamQueue *queue = aza_look(stream_playing_queue(fake->playing));
  uint32_t count = added ? queue->up_next_count : queue->context_count;
  const StreamQueued *all = added ? queue->up_next : queue->context;
  titles[0] = 0;
  for (uint32_t i = 0; i < count; i++) {
    strlcat(titles, all[i].track->title, size);
    strlcat(titles, " ", size);
  }
  aza_snap_drop(queue);
  return count;
}

static bool shows(Fake *fake, const char *added, const char *rest) {
  char titles[256];
  shown(fake, titles, sizeof titles, true);
  if (strcmp(titles, added) != 0) return false;
  shown(fake, titles, sizeof titles, false);
  return strcmp(titles, rest) == 0;
}

static void an_album_plays_in_order_and_the_queue_works(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  const StreamTrack *others[3];
  three("flac", "flac", songs);
  three("wav", "wav", others);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_play(fake->playing, songs, 3, 0, "The Recording", stream_id("local:album:1"), false);
  CHECK(plays(fake, "flac1.flac"));
  StreamPlayer now = state(fake);
  CHECK_INT(now.status, STREAM_PLAYING);
  CHECK_INT(now.context_id, stream_id("local:album:1"));
  CHECK(now.before == NULL && now.after == songs[1]);
  hear(fake, &ear, 1000);
  UNTIL(shows(fake, "", "flac2.flac flac3.flac "));
  // Play Next goes before the rest of the album, Play Later after anything added.
  stream_playing_play_later(fake->playing, &others[0], 1);
  stream_playing_play_next(fake->playing, &others[1], 1);
  UNTIL(shows(fake, "wav2.wav wav1.wav ", "flac2.flac flac3.flac "));
  stream_playing_next(fake->playing);
  CHECK(plays(fake, "wav2.wav"));
  stream_playing_pause(fake->playing);
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  stream_playing_resume(fake->playing);
  CHECK_INT(state(fake).status, STREAM_PLAYING);
  stream_playing_previous(fake->playing);
  CHECK(plays(fake, "flac1.flac"));
  stream_playing_toggle(fake->playing);
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  UNTIL(shows(fake, "wav2.wav wav1.wav ", "flac2.flac flac3.flac "));
  // A jump to a row, and out again.
  const StreamQueue *queue = aza_look(stream_playing_queue(fake->playing));
  uint64_t last = queue->context[1].key;
  aza_snap_drop(queue);
  stream_playing_jump(fake->playing, last);
  CHECK(plays(fake, "flac3.flac"));
  stream_playing_back(fake->playing);
  CHECK(plays(fake, "flac2.flac"));
  stream_playing_next(fake->playing);
  stream_playing_next(fake->playing);
  CHECK_INT(state(fake).status, STREAM_STOPPED);
  free(ear.items);
  let_go(songs, 3);
  let_go(others, 3);
  fake_free(fake);
}

static void a_song_added_at_the_last_moment_is_still_next(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("flac", "flac", songs);
  const StreamTrack *late = song("wav3.wav", 640);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 3);
  // All three are decoded long before the first ends: the ring holds ten seconds.
  hear(fake, &ear, CUT1 - 1000);
  UNTIL(atomic_load(&fake->opened) == 3);
  stream_playing_play_next(fake->playing, &late, 1);
  hear(fake, &ear, 1000 + CUT3 - CUT2);
  // The third part of the recording, from its first frame, right after the first.
  CHECK(worst(&ear, CUT1, CUT2, CUT3 - CUT2) < 1.0f / 32000);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT3 + CUT3 - CUT2);
  // Repeat, asked for in a song's last moment, plays it again.
  ear.count = 0;
  play(fake, songs, 3);
  hear(fake, &ear, CUT1 - 1000);
  stream_playing_set_repeat(fake->playing, true);
  hear(fake, &ear, 1000 + 20000);
  CHECK(plays(fake, "flac1.flac"));
  CHECK(worst(&ear, CUT1, 0, 20000) < 1.0f / 32000);
  free(ear.items);
  aza_snap_drop(late);
  let_go(songs, 3);
  fake_free(fake);
}

static void a_seek_is_heard_from_that_frame_and_pausing_loses_nothing(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("alac", "m4a", songs);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 3);
  hear(fake, &ear, 1000);
  stream_playing_seek(fake->playing, 500);
  ear.count = 0;
  hear(fake, &ear, 6000);
  // What was playing fades out in 512 frames; then it's the song from half a second in.
  size_t at = 0;
  while (at < 700 && worst(&ear, at + 3000, 22050 + 3000, 2000) > 1e-4f) at++;
  CHECK(at <= 512);
  stream_playing_pause(fake->playing);
  while (pull(fake, &ear, 512)) {
  }
  uint32_t place = stream_playing_position(fake->playing);
  aza_sleep(NULL, 32);
  CHECK_INT(pull(fake, &ear, 512), 0);
  CHECK_INT(stream_playing_position(fake->playing), place);
  stream_playing_seek(fake->playing, 200);
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  CHECK_INT(state(fake).position_ms, 200);
  CHECK_INT(stream_playing_position(fake->playing), 200);
  stream_playing_resume(fake->playing);
  ear.count = 0;
  hear(fake, &ear, 3000);
  CHECK(worst(&ear, 1000, 8820 + 1000, 2000) < 1e-4f);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void a_device_with_another_rate_goes_on_from_the_same_place(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("flac", "flac", songs);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 3);
  hear(fake, &ear, 22050);
  // Headphones came out, and AirPlay went on: 48 kHz now.
  stream_playing_pause(fake->playing);
  while (pull(fake, &ear, 512)) {
  }
  uint32_t place = stream_playing_position(fake->playing);
  stream_playing_set_device(fake->playing, 48000, 0);
  CHECK(abs((int)stream_playing_position(fake->playing) - (int)place) <= 1);
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  stream_playing_resume(fake->playing);
  hear(fake, &ear, 4800);
  CHECK(abs((int)stream_playing_position(fake->playing) - (int)place - 100) <= 2);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void a_song_that_cant_play_says_why_and_the_next_one_does(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("flac", "flac", songs);
  const StreamTrack *all[3] = {songs[0], song("gone", 1000), songs[2]};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, all, 3);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT1 + CUT3 - CUT2);
  UNTIL(said(fake, "!"));
  CHECK_STR(aza_all(&fake->failed), "Couldn’t play: the file of “gone” isn't there");
  // A queue of nothing else ends after five.
  const StreamTrack *none[8];
  for (int i = 0; i < 8; i++) none[i] = all[1];
  atomic_store(&fake->opened, 0);
  play(fake, none, 8);
  hear_out(fake, &ear);
  CHECK_INT(atomic_load(&fake->opened), 5);
  aza_snap_drop(all[1]);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void a_connection_that_breaks_mid_song_isnt_heard(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  Ear ear = {0};
  three("ogg", "ogg", songs);
  stream_playing_set_device(fake->playing, 44100, 0);
  atomic_store(&fake->breaks_after, 6000);
  play(fake, songs, 1);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT1);
  if (ear.count == CUT1) CHECK(worst(&ear, 4096, 4096, CUT1 - 4096 - 2048) < 0.06f);
  CHECK_INT(atomic_load(&fake->opened), 2);
  CHECK(!said(fake, "!"));
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void a_song_that_never_comes_is_waited_for_and_left_at_once(void) {
  Fake *fake = fake_new();
  const StreamTrack *all[2] = {song("never", 1000), song("flac1.flac", 726)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, all, 2);
  CHECK(!state(fake).waiting);
  UNTIL(state(fake).waiting);
  uint64_t since = aza_ticks_ms();
  stream_playing_next(fake->playing);
  CHECK(plays(fake, "flac1.flac"));
  CHECK(!state(fake).waiting);
  hear(fake, &ear, 1000);
  CHECK(aza_ticks_ms() - since < 1000);
  // And the player goes while one is on its way.
  play(fake, all, 1);
  free(ear.items);
  let_go(all, 2);
  fake_free(fake);
}

typedef struct {
  const StreamTrack *const *tracks;
  size_t count;
} Library;

static const StreamTrack *find(void *context, StreamId id) {
  Library *library = context;
  for (size_t i = 0; i < library->count; i++) {
    if (library->tracks[i]->id == id) return aza_snap_hold(library->tracks[i]);
  }
  return NULL;
}

static void it_opens_where_it_was_left(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3];
  three("flac", "flac", songs);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_play(fake->playing, songs, 3, 1, "An \"Album\"", stream_id("local:album:1"), false);
  hear(fake, &ear, 8820);
  stream_playing_play_next(fake->playing, &songs[0], 1);
  stream_playing_pause(fake->playing);
  while (pull(fake, &ear, 512)) {
  }
  uint32_t place = stream_playing_position(fake->playing);
  UNTIL(shows(fake, "flac1.flac ", "flac3.flac "));
  stream_playing_pause(fake->playing);
  // It ends with its last word told.
  StreamPlaying *before = fake->playing;
  Fake *again = fake_new();
  stream_playing_free(before);
  CHECK_STR(aza_all(&fake->saved),
            "{\"ids\":[\"local:track:flac1.flac\",\"local:track:flac2.flac\",\"local:track:flac1.flac\",\"local:track:flac3.flac\"],"
            "\"order\":[0,1,4294967295,2],\"user\":[2],\"autoplay\":[],\"shuffle\":false,\"repeat\":false,\"context_title\":\"An \\\"Album\\\"\","
            "\"context_id\":\"local:album:1\"}");
  CHECK_INT(fake->index, 1);
  Library library = {songs, 3};
  stream_playing_set_device(again->playing, 44100, 0);
  stream_playing_restore(again->playing, aza_all(&fake->saved), fake->index, place, find, &library);
  StreamPlayer now = state(again);
  CHECK(now.track == songs[1]);
  CHECK_INT(now.status, STREAM_PAUSED);
  CHECK_INT(now.position_ms, place);
  UNTIL(shows(again, "flac1.flac ", "flac3.flac "));
  stream_playing_resume(again->playing);
  ear.count = 0;
  hear(again, &ear, 2000);
  CHECK(worst(&ear, 1000, CUT1 + (size_t)place * 44100 / 1000 + 1000, 1000) < 0.02f);
  free(ear.items);
  fake_free(again);
  fake->playing = NULL;
  fake_free(fake);
  let_go(songs, 3);
}

static void an_episode_goes_on_where_it_was_and_another_devices_song_waits(void) {
  Fake *fake = fake_new();
  const StreamTrack *episode = song_with_id("spotify:episode:e", "flac1.flac", 726);
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  atomic_store(&fake->left_at, 500);
  play(fake, &episode, 1);
  CHECK_INT(state(fake).position_ms, 500);
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT1 - 22050);
  UNTIL(said(fake, "f"));
  CHECK_STR(aza_str(fake->finished), "flac1.flac");
  const StreamTrack *other = song("wav1.wav", 726);
  stream_playing_cue(fake->playing, other, 250);
  CHECK(plays(fake, "wav1.wav"));
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  CHECK_INT(state(fake).position_ms, 250);
  stream_playing_resume(fake->playing);
  ear.count = 0;
  hear(fake, &ear, 3000);
  CHECK(worst(&ear, 1000, 11025 + 1000, 2000) < 1e-4f);
  stream_playing_cue(fake->playing, episode, 0);
  CHECK(plays(fake, "wav1.wav"));
  aza_snap_drop(other);
  aza_snap_drop(episode);
  free(ear.items);
  fake_free(fake);
}

static void autoplay_follows_on_from_the_last_song_without_a_gap(void) {
  Fake *fake = fake_new();
  const StreamTrack *first = song_with_id("spotify:track:a", "flac1.flac", 726);
  const StreamTrack *more[2] = {song_with_id("spotify:track:b", "flac2.flac", 635), song_with_id("spotify:track:c", "flac3.flac", 640)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, &first, 1);
  hear(fake, &ear, 8192);
  StreamLast last;
  CHECK(stream_playing_last(fake->playing, &last));
  CHECK_INT(last.context, first->id);
  CHECK_INT(last.recent_count, 1);
  UNTIL(atomic_load(&fake->opened) == 1);
  stream_playing_add_autoplay(fake->playing, more, 2);
  CHECK(!stream_playing_last(fake->playing, &last));
  hear_out(fake, &ear);
  CHECK_INT(ear.count, CUT3);
  if (ear.count == CUT3) CHECK(worst(&ear, 512, 512, CUT3 - 512) < 1.0f / 32000);
  CHECK(plays(fake, "flac3.flac"));
  free(ear.items);
  aza_snap_drop(first);
  let_go(more, 2);
  fake_free(fake);
}

// A device that takes large pieces, long before they're heard: the place goes on evenly, and never back.
static void the_place_never_goes_back(void) {
  Fake *fake = fake_new();
  const StreamTrack *one = song("Singles/Loose Song.opus", 6000);
  snprintf((char *)one->title, strlen(one->title) + 1, "opus1.opus");
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 48000, 100);
  play(fake, &one, 1);
  hear(fake, &ear, 16000);
  uint32_t last = stream_playing_position(fake->playing);
  CHECK(last > 150 && last <= 334);
  stream_playing_pause(fake->playing);
  uint32_t paused = stream_playing_position(fake->playing);
  CHECK(paused >= last && paused <= 334);
  stream_playing_resume(fake->playing);
  last = paused;
  uint64_t looked = aza_ticks_ms();
  for (int i = 0; i < 24; i++) {
    float left[4096], right[4096];
    if (i % 8 == 0) stream_playing_render(fake->playing, left, right, 4096);
    uint32_t now = stream_playing_position(fake->playing);
    uint64_t moment = aza_ticks_ms();
    CHECK(now >= last && now - last <= moment - looked + 2);   // no further than there was time for
    looked = moment;
    last = now;
    aza_sleep(NULL, 10);
  }
  CHECK(last > paused);
  stream_playing_seek(fake->playing, 200);
  hear(fake, &ear, 512);
  CHECK_INT(stream_playing_position(fake->playing), 200);
  free(ear.items);
  aza_snap_drop(one);
  fake_free(fake);
}

static void a_song_counts_once_enough_of_it_was_heard(void) {
  Fake *fake = fake_new();
  const StreamTrack *all[2] = {song("Singles/Loose Song.opus", 6000), song("flac1.flac", 726)};
  snprintf((char *)all[0]->title, strlen(all[0]->title) + 1, "opus1.opus");
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 48000, 0);
  // As long as its tags say: 6 seconds, of which half have to be heard.
  play(fake, all, 2);
  hear(fake, &ear, 32000);
  UNTIL(said(fake, "b"));
  CHECK(!said(fake, "c"));
  for (int i = 0; i < 5; i++) {
    stream_playing_seek(fake->playing, 1 + (uint32_t)i);
    hear(fake, &ear, 30000);
  }
  UNTIL(said(fake, "c"));
  CHECK_INT(atomic_load(&fake->prepared), 1);
  // Another song takes the next one's place: it is fetched too.
  stream_playing_play_next(fake->playing, all, 1);
  UNTIL(atomic_load(&fake->prepared) == 2);
  free(ear.items);
  let_go(all, 2);
  fake_free(fake);
}

// ---- one into the next ------------------------------------------------------------------------------

// No faster than a decoder can keep ahead of.
static void hear_slowly(Fake *fake, Ear *ear, size_t frames) {
  uint64_t until = aza_ticks_ms() + (128 << 10);
  while (frames) {
    uint32_t got = pull(fake, ear, frames < 2048 ? (uint32_t)frames : 2048);
    frames -= got;
    stream_playing_hurry(fake->playing);
    if (in_time(until)) continue;
    printf("FAIL the sound stopped\n");
    exit(1);
  }
}

static double much_of(const Ear *ear, double pitch, size_t from) {
  double most = 0;
  for (size_t at = from; at + 4096 <= ear->count; at += 4096) {
    double real = 0;
    double imaginary = 0;
    for (size_t i = 0; i < 4096; i++) {
      real += ear->items[at + i] * cos(2 * M_PI * pitch * (double)i / 44100);
      imaginary += ear->items[at + i] * sin(2 * M_PI * pitch * (double)i / 44100);
    }
    most = fmax(most, hypot(real, imaginary) / 4096);
  }
  return most;
}

static const StreamTrack *drums_of(const char *title, const char *album, uint16_t number) {
  char id[128];
  snprintf(id, sizeof id, "local:track:%s", title);
  return stream_track_copy(&(StreamTrack){.id = stream_id(id), .source = STREAM_LOCAL, .title = title, .artist = "", .album = album, .track_number = number, .quality = "", .duration_ms = DRUMS_MS});
}

static void songs_go_into_each_other_on_the_beat(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[2] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 50000);
  aza_sleep(NULL, 32);
  while (!plays(fake, "drums 104 2300") && ear.count < 44100 * 60) hear_slowly(fake, &ear, 8192);
  CHECK(plays(fake, "drums 104 2300"));
  // It came before the first was over, and the two were heard together.
  CHECK(ear.count < 44100 * 50);
  CHECK(much_of(&ear, 900, ear.count - 44100) > 0.005);
  CHECK(much_of(&ear, 2300, ear.count - 88200) > 0.005);
  UNTIL(said(fake, "f"));
  hear_slowly(fake, &ear, 44100 * 12);
  // From then on it is the second song itself, at the place it says it is.
  uint32_t ms = stream_playing_position(fake->playing);
  size_t about = (size_t)ms * 441 / 10;
  float least = 1;
  for (size_t place = about - 90; place < about + 90; place++) {
    float off = 0;
    for (size_t i = 0; i < 4096; i++) off = fmaxf(off, fabsf(ear.items[ear.count - 4096 + i] - drum(place - 4096 + i, 104, 2300)));
    least = fminf(least, off);
  }
  CHECK(least < 1e-4f);
  free(ear.items);
  let_go(songs, 2);
  fake_free(fake);
}

static void a_song_put_next_while_the_mix_is_ready_is_the_one_that_comes(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5), drums_of("drums 98 3100", "Third", 7)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 42000);
  aza_sleep(NULL, 512);                    // the next is open: its start is being put to the end of this
  hear_slowly(fake, &ear, 44100 * 8);
  CHECK(plays(fake, "drums 100 900"));
  stream_playing_play_next(fake->playing, &songs[2], 1);
  while (plays(fake, "drums 100 900") && ear.count < 44100 * 60) hear_slowly(fake, &ear, 8192);
  CHECK(plays(fake, "drums 98 3100"));
  CHECK(much_of(&ear, 2300, 0) < 0.002);
  // Up to the change nothing of the first was lost or heard twice.
  float off = 0;
  size_t from = (size_t)(DRUMS_MS - 42000) * 441 / 10;
  for (size_t i = 1024; i < 44100 * 12; i++) off = fmaxf(off, fabsf(ear.items[i] - drum(from + i, 100, 900)));
  CHECK(off < 1e-3f);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

// The first song to its very end, whatever is put behind it and however often, and then what was put there last.
static void changed_often(uint32_t rate, const char *second, const char *third, size_t edits) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3] = {drums_of("drums 100 900", "One", 1), drums_of(second, "Other", 5), drums_of(third, "Third", 7)};
  const StreamTrack *others[2] = {drums_of("drums 111 4100", "Fourth", 9), drums_of("drums 90 5200", "Fifth", 9)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, rate, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 42000);
  aza_sleep(NULL, 512);
  hear_slowly(fake, &ear, rate * 2);
  for (size_t i = 0; i < edits; i++) {
    if (i % 2) stream_playing_play_later(fake->playing, &others[i / 2 % 2], 1);
    else stream_playing_play_next(fake->playing, i % 4 ? &others[1] : &songs[2], 1);
    aza_sleep(NULL, 48);
    hear_slowly(fake, &ear, rate / 8);
  }
  // Nothing of it lost or heard twice, for as long as no mix can have begun.
  float off = 0;
  double from = (DRUMS_MS - 42000) * 44.1;
  hear_slowly(fake, &ear, rate * 24);
  CHECK(plays(fake, "drums 100 900"));
  for (size_t i = 1024; i < rate * 26; i++) off = fmaxf(off, fabsf(ear.items[i] - drum_at((from + (double)i * 44100 / rate) / 44100, 100, 900)));
  printf("     at most %.4f off\n", off);
  CHECK(off < (rate == 44100 ? 0.02f : 0.08f));               // a frame's difference, where a drum begins
  while (plays(fake, "drums 100 900") && ear.count < rate * 50) hear_slowly(fake, &ear, 4096);
  CHECK(!plays(fake, "drums 100 900") && !plays(fake, second));
  // It was heard until it goes into another at the earliest.
  CHECK(ear.count > rate * 30);
  CHECK(much_of(&ear, 2300, 0) < 0.002);
  free(ear.items);
  let_go(songs, 3);
  let_go(others, 2);
  fake_free(fake);
}

static void a_queue_changed_twice_loses_nothing(void) {
  changed_often(44100, "drums 104 2300", "drums 98 3100", 2);
}

static void a_queue_changed_again_and_again_loses_nothing_at_another_rate(void) {
  changed_often(48000, "drums 104 2300", "drums 98 3100", 5);
}

static void a_song_kept_back_for_one_it_doesnt_go_with_loses_nothing(void) {
  changed_often(44100, "drums 118 2300", "drums 98 3100", 1);
}

// What it was changed to and back from leaves no trace: what is heard is what is shown, and is next in the queue.
static void a_song_taken_out_again_isnt_heard(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[4] = {drums_of("drums 100 900", "One", 1), drums_of("drums 118 2300", "Other", 5), drums_of("drums 98 3100", "Third", 7), drums_of("drums 111 4100", "Fourth", 9)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 2);                                      // not mixed: one straight after the other
  stream_playing_seek(fake->playing, DRUMS_MS - 4000);
  aza_sleep(NULL, 256);
  hear_slowly(fake, &ear, 44100);
  stream_playing_play_next(fake->playing, &songs[2], 1);
  aza_sleep(NULL, 128);
  const StreamQueue *queue = aza_look(stream_playing_queue(fake->playing));
  uint64_t key = 0;
  for (uint32_t i = 0; i < queue->up_next_count; i++) key = queue->up_next[i].key;
  aza_snap_drop(queue);
  CHECK(key);
  stream_playing_remove(fake->playing, &key, 1);
  stream_playing_play_next(fake->playing, &songs[3], 1);
  hear_slowly(fake, &ear, 44100 * 5);
  UNTIL(plays(fake, "drums 111 4100"));
  CHECK(much_of(&ear, 3100, 0) < 0.002);
  CHECK(much_of(&ear, 4100, 44100 * 4) > 0.005);
  free(ear.items);
  let_go(songs, 4);
  fake_free(fake);
}

static void a_queue_changed_while_two_play_together_changes_where_the_second_takes_over(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5), drums_of("drums 98 3100", "Third", 7)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 50000);
  aza_sleep(NULL, 32);
  // Until the second can be heard under the first.
  while (ear.count < 44100 * 30 || (much_of(&ear, 2300, ear.count - 8192) < 0.001 && ear.count < 44100 * 50)) hear_slowly(fake, &ear, 4096);
  CHECK(plays(fake, "drums 100 900"));
  size_t changed = ear.count;
  stream_playing_play_next(fake->playing, &songs[2], 1);
  while (!plays(fake, "drums 98 3100") && ear.count < changed + 44100 * 12) hear_slowly(fake, &ear, 2048);
  CHECK(plays(fake, "drums 98 3100"));
  // The first is there to that moment: two more of its beats at the least.
  CHECK(much_of(&ear, 900, changed + 44100 / 2) > 0.004);
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
}

static void sleep_is_forgotten_when_it_should_be(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[2] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  hear_slowly(fake, &ear, 4096);
  // It would have slept while it was paused: that's over.
  stream_playing_sleep_in(fake->playing, 64);
  stream_playing_pause(fake->playing);
  aza_sleep(NULL, 128);
  stream_playing_resume(fake->playing);
  aza_sleep(NULL, 64);
  CHECK_INT(state(fake).status, STREAM_PLAYING);
  CHECK_INT(state(fake).sleeps_at, 0);
  // Set when the mix was ready: the song is heard to its end after all, and alone.
  stream_playing_seek(fake->playing, DRUMS_MS - 42000);
  aza_sleep(NULL, 512);
  ear.count = 0;
  hear_slowly(fake, &ear, 44100 * 8);
  stream_playing_sleep_in(fake->playing, STREAM_AFTER_SONG);
  hear_slowly(fake, &ear, 44100 * 34 - 1024);
  CHECK(plays(fake, "drums 100 900"));
  CHECK(much_of(&ear, 2300, 0) < 0.002);
  float off = 0;
  // What played before the jump fades out for a moment first.
  size_t late = 0;
  float least = 1;
  for (size_t shift = 0; shift <= 512; shift++) {
    float apart = 0;
    for (size_t i = 27000; i < 27512; i++) apart = fmaxf(apart, fabsf(ear.items[i] - drum((size_t)(DRUMS_MS - 42000) * 441 / 10 + i - shift, 100, 900)));
    if (apart < least) least = apart, late = shift;
  }
  for (size_t i = 1024; i < 44100 * 41; i++) off = fmaxf(off, fabsf(ear.items[i] - drum((size_t)(DRUMS_MS - 42000) * 441 / 10 + i - late, 100, 900)));
  CHECK(off < 1e-3f);
  uint64_t until = aza_ticks_ms() + (8 << 10);
  while (state(fake).status == STREAM_PLAYING && in_time(until)) {
    pull(fake, &ear, 256);
    stream_playing_hurry(fake->playing);
  }
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  // With the song on repeat it is over too, once it's over; and what is played after the last one isn't stopped.
  stream_playing_set_repeat(fake->playing, true);
  stream_playing_resume(fake->playing);
  stream_playing_seek(fake->playing, DRUMS_MS - 1000);
  stream_playing_sleep_in(fake->playing, STREAM_AFTER_SONG);
  until = aza_ticks_ms() + (8 << 10);
  while (state(fake).status == STREAM_PLAYING && in_time(until)) {
    pull(fake, &ear, 256);
    stream_playing_hurry(fake->playing);
  }
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  CHECK_INT(state(fake).sleeps_at, 0);
  free(ear.items);
  let_go(songs, 2);
  fake_free(fake);
}

// As a device does it: so much every so often, and nobody woken for it. Answers the longest silence, in ms.
static double hear_as_it_goes(Fake *fake, double seconds) {
  float left[4410];
  float right[4410];
  uint64_t began = aza_ticks_ms();
  uint64_t took = 0;
  uint64_t silent = 0;
  uint64_t longest = 0;
  while (took < (uint64_t)(seconds * 44100)) {
    uint64_t due = (aza_ticks_ms() - began) * 441 / 10;
    while (took < due) {
      uint32_t some = due - took < 441 ? (uint32_t)(due - took) : 441;
      uint32_t got = stream_playing_render(fake->playing, left, right, some);
      silent = got < some ? silent + some - got : 0;
      if (silent > longest) longest = silent;
      took += some;
    }
    aza_sleep(NULL, 8);
  }
  return (double)longest / 44.1;
}

static double changed_in_the_last_second(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[3] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "One", 2), drums_of("drums 98 3100", "Third", 7)};
  stream_playing_set_device(fake->playing, 44100, 0);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 1500);
  aza_sleep(NULL, 512);
  hear_as_it_goes(fake, .5);
  stream_playing_play_next(fake->playing, &songs[2], 1);
  double silence = hear_as_it_goes(fake, 1.5);
  printf("     silent for %.0f ms\n", silence);
  Ear ear = {0};
  UNTIL(pull(fake, &ear, 256) < 1024 && plays(fake, "drums 98 3100"));
  free(ear.items);
  let_go(songs, 3);
  fake_free(fake);
  return silence;
}
// It can be that fast. How often it is depends on what else the Mac is doing.
static void a_queue_changed_in_the_last_second_leaves_no_silence(void) {
#if __has_feature(thread_sanitizer)                            // many times slower there
  changed_in_the_last_second();
#else
  double least = 1e9;
  for (int i = 0; i < 4 && least >= 128; i++) least = fmin(least, changed_in_the_last_second());
  CHECK(least < 128);
#endif
}

static void repeat_on_and_off_again_repeats_nothing(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[2] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 42000);
  aza_sleep(NULL, 512);
  hear_slowly(fake, &ear, 44100 * 8);
  stream_playing_set_repeat(fake->playing, true);
  aza_sleep(NULL, 64);
  hear_slowly(fake, &ear, 44100);
  stream_playing_set_repeat(fake->playing, false);
  hear_slowly(fake, &ear, 44100 * 34);
  UNTIL(plays(fake, "drums 104 2300"));
  free(ear.items);
  let_go(songs, 2);
  fake_free(fake);
}

static void an_album_is_never_mixed(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[2] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "One", 2)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  stream_playing_seek(fake->playing, DRUMS_MS - 45000);
  hear_slowly(fake, &ear, 44100 * 46);
  float off = 0;
  for (size_t i = 0; i < 44000; i++) off = fmaxf(off, fabsf(ear.items[44100 * 45 + i] - drum(i, 104, 2300)));
  CHECK(off < 1e-4f);
  free(ear.items);
  let_go(songs, 2);
  fake_free(fake);
}

static void it_sleeps_when_it_was_asked_to(void) {
  Fake *fake = fake_new();
  const StreamTrack *songs[2] = {drums_of("drums 100 900", "One", 1), drums_of("drums 104 2300", "Other", 5)};
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_mixing(fake->playing, true);
  play(fake, songs, 2);
  hear_slowly(fake, &ear, 4096);
  stream_playing_sleep_in(fake->playing, 32);
  CHECK(state(fake).sleeps_at > STREAM_AFTER_SONG);
  UNTIL(state(fake).status == STREAM_PAUSED);
  CHECK_INT(state(fake).sleeps_at, 0);
  // After this song: all of it, not mixed into the next, and nothing of that.
  stream_playing_resume(fake->playing);
  stream_playing_seek(fake->playing, DRUMS_MS - 44000);
  stream_playing_sleep_in(fake->playing, STREAM_AFTER_SONG);
  ear.count = 0;
  hear_slowly(fake, &ear, 44100 * 44 - 1024);
  CHECK(plays(fake, "drums 100 900"));
  CHECK(much_of(&ear, 2300, 0) < 0.002);
  uint64_t until = aza_ticks_ms() + (8 << 10);
  while (state(fake).status == STREAM_PLAYING && in_time(until)) {
    pull(fake, &ear, 256);
    stream_playing_hurry(fake->playing);
  }
  CHECK(plays(fake, "drums 104 2300"));
  CHECK_INT(state(fake).status, STREAM_PAUSED);
  CHECK(state(fake).position_ms < 1000);
  free(ear.items);
  let_go(songs, 2);
  fake_free(fake);
}

// ---- a hundred thousand songs ----------------------------------------------------------------------

enum { MANY = 100000 };

typedef struct {
  double worst;
  const char *what;
} Slowest;

static double microseconds(void) {
  return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000;
}

#define TIMED(slowest, call)                                 \
  do {                                                       \
    double since_ = microseconds();                          \
    call;                                                    \
    double took_ = microseconds() - since_;                  \
    if (took_ > (slowest)->worst) *(slowest) = (Slowest){took_, #call}; \
  } while (0)

static void a_queue_of_a_hundred_thousand_songs_never_keeps_anyone_waiting(void) {
  Fake *fake = fake_new();
  const StreamTrack **songs = AZA_ARRAY(const StreamTrack *, MANY);
  for (uint32_t i = 0; i < MANY; i++) {
    char id[32];
    snprintf(id, sizeof id, "local:track:%u", i);
    songs[i] = song_with_id(id, i % 2 ? "flac1.flac" : "wav2.wav", 726);
  }
  stream_playing_play(fake->playing, songs, MANY, 50000, "All", 0, false);
  UNTIL(said(fake, "q"));
  StreamPlaying *playing = fake->playing;
  Slowest slowest = {0};
  for (int i = 0; i < 16; i++) {
    TIMED(&slowest, stream_playing_next(playing));
    TIMED(&slowest, stream_playing_jump(playing, MANY - (uint64_t)i));
    TIMED(&slowest, stream_playing_jump(playing, 1000 + (uint64_t)i));
    TIMED(&slowest, stream_playing_move(playing, MANY - (uint64_t)i, 2000));
    TIMED(&slowest, stream_playing_remove(playing, &(uint64_t){3000 + (uint64_t)i}, 1));
    TIMED(&slowest, stream_playing_seek(playing, 300));
    TIMED(&slowest, stream_playing_pause(playing));
    TIMED(&slowest, stream_playing_resume(playing));
    TIMED(&slowest, stream_playing_set_repeat(playing, i & 1));
    TIMED(&slowest, stream_playing_set_shuffle(playing, !(i & 1)));
    CHECK_INT(state(fake).shuffle, !(i & 1));
    TIMED(&slowest, stream_playing_clear_added(playing));
    TIMED(&slowest, stream_playing_position(playing));
    aza_sleep(NULL, 4);
  }
  printf("     the longest of 192 calls: %.0f µs, %s\n", slowest.worst, slowest.what);
  // Shuffled and back: those still to come are in their own order again, each once.
  stream_playing_set_repeat(playing, false);
  stream_playing_play(playing, songs, MANY, 0, "All", 0, true);
  stream_playing_set_shuffle(playing, false);
  const StreamQueue *queue = NULL;
  uint64_t until = aza_ticks_ms() + (8 << 10);
  bool sorted = false;
  while (!sorted && in_time(until)) {
    aza_snap_drop(queue);
    queue = aza_look(stream_playing_queue(playing));
    sorted = queue->context_count == 512;
    for (uint32_t i = 1; sorted && i < queue->context_count; i++) sorted = queue->context[i].track->id == queue->context[i - 1].track->id + 1;
  }
  CHECK(sorted);
  aza_snap_drop(queue);
  let_go(songs, MANY);
  free(songs);
  fake_free(fake);
}

// ---- everything at once ---------------------------------------------------------------------------

typedef struct {
  Fake *fake;
  const StreamTrack **songs;
  _Atomic bool over;
} Crowd;

static void device_thread(void *context) {
  Crowd *crowd = context;
  float left[1024];
  float right[1024];
  float heard[STREAM_HEARD];
  while (!atomic_load(&crowd->over)) {
    if (stream_playing_render(crowd->fake->playing, left, right, 1024) == 0) aza_sleep(NULL, 1);
    stream_playing_heard(crowd->fake->playing, heard);
  }
}

static void worker_thread(void *context) {
  Crowd *crowd = context;
  StreamPlaying *playing = crowd->fake->playing;
  while (!atomic_load(&crowd->over)) {
    switch (aza_random_below(4)) {
      case 0: stream_playing_play(playing, crowd->songs, 12, aza_random_below(12), "x", 0, aza_random_below(2)); break;
      case 1: stream_playing_play_next(playing, crowd->songs + aza_random_below(8), 4); break;
      case 2: stream_playing_play_later(playing, crowd->songs + aza_random_below(8), 4); break;
      default: stream_playing_add_autoplay(playing, crowd->songs + aza_random_below(8), 2); break;
    }
    aza_sleep(NULL, (uint32_t)aza_random_below(32));
  }
}

static void app_does_something(StreamPlaying *playing) {
  uint64_t keys[4];
  for (int i = 0; i < 4; i++) keys[i] = aza_random_below(200);
  switch (aza_random_below(16)) {
    case 0: stream_playing_toggle(playing); break;
    case 1: stream_playing_next(playing); break;
    case 2: stream_playing_previous(playing); break;
    case 3: stream_playing_back(playing); break;
    case 4: stream_playing_seek(playing, (uint32_t)aza_random_below(900)); break;
    case 5: stream_playing_jump(playing, keys[0]); break;
    case 6: stream_playing_set_shuffle(playing, keys[0] & 1); break;
    case 7: stream_playing_set_repeat(playing, keys[0] & 1); break;
    case 8: stream_playing_remove(playing, keys, 4); break;
    case 9: stream_playing_move(playing, keys[0], keys[1]); break;
    case 10: stream_playing_clear_added(playing); break;
    case 11: stream_playing_set_device(playing, keys[0] & 1 ? 44100 : 48000, 10); break;
    case 12: stream_playing_set_volume(playing, (float)keys[0] / 200); break;
    case 13: stream_playing_watch(playing, keys[0] & 1); break;
    case 14: stream_playing_position(playing); break;
    default: stream_playing_resume(playing); break;
  }
}

static void whatever_is_asked_at_once_it_plays_on(void) {
  Fake *fake = fake_new();
  static const char *const KINDS[][2] = {{"flac", "flac"}, {"ogg", "ogg"}, {"mp3", "mp3"}, {"opus", "opus"}};
  const StreamTrack *songs[12];
  for (int i = 0; i < 4; i++) three(KINDS[i][0], KINDS[i][1], songs + i * 3);
  Crowd crowd = {.fake = fake, .songs = songs};
  AzaThread *device = aza_thread_new("device", AZA_PLAYING, device_thread, &crowd);
  AzaThread *worker = aza_thread_new("worker", AZA_QUICK, worker_thread, &crowd);
  uint64_t until = aza_ticks_ms() + 1024;
  while (aza_ticks_ms() < until) {
    app_does_something(fake->playing);
    aza_snap_drop(aza_look(stream_playing_state(fake->playing)));
    if (aza_random_below(4) == 0) aza_sleep(NULL, (uint32_t)aza_random_below(8));
  }
  atomic_store(&crowd.over, true);
  aza_thread_join(worker);
  aza_thread_join(device);
  // After all that it's a player like any other.
  Ear ear = {0};
  stream_playing_set_device(fake->playing, 44100, 0);
  stream_playing_set_volume(fake->playing, 1);
  stream_playing_set_repeat(fake->playing, false);
  play(fake, songs, 3);
  stream_playing_set_repeat(fake->playing, false);
  hear_out(fake, &ear);
  CHECK(ear.count >= CUT3 && ear.count <= CUT3 + 1024);
  free(ear.items);
  let_go(songs, 12);
  fake_free(fake);
}

// The same with songs that go into each other, always near the end of one.
static void mixing_thread(void *context) {
  Crowd *crowd = context;
  float left[2048];
  float right[2048];
  while (!atomic_load(&crowd->over)) {
    stream_playing_render(crowd->fake->playing, left, right, 2048);
    stream_playing_hurry(crowd->fake->playing);
    aza_sleep(NULL, 1);
  }
}

static void whatever_is_asked_while_songs_are_mixed_it_plays_on(void) {
  Fake *fake = fake_new();
  static const char *const TITLES[] = {"drums 100 900", "drums 104 2300", "drums 98 3100", "drums 118 4100"};
  const StreamTrack *songs[4];
  for (uint16_t i = 0; i < 4; i++) songs[i] = drums_of(TITLES[i], TITLES[i], i);
  Crowd crowd = {.fake = fake, .songs = songs};
  StreamPlaying *playing = fake->playing;
  stream_playing_set_device(playing, 44100, 0);
  stream_playing_set_mixing(playing, true);
  stream_playing_play(playing, songs, 4, 0, NULL, 0, false);
  AzaThread *device = aza_thread_new("device", AZA_PLAYING, mixing_thread, &crowd);
  uint64_t until = aza_ticks_ms() + 3072;
  while (aza_ticks_ms() < until) {
    uint64_t key = aza_random_below(64);
    switch (aza_random_below(14)) {
      case 0: stream_playing_seek(playing, DRUMS_MS - 60000 + (uint32_t)aza_random_below(60000)); break;
      case 1: case 2: stream_playing_play_next(playing, songs + aza_random_below(4), 1); break;
      case 3: stream_playing_play_later(playing, songs + aza_random_below(4), 1); break;
      case 4: stream_playing_remove(playing, &key, 1); break;
      case 5: stream_playing_move(playing, key, aza_random_below(64)); break;
      case 6: stream_playing_set_repeat(playing, key & 1); break;
      case 7: stream_playing_set_shuffle(playing, key & 1); break;
      case 8: stream_playing_sleep_in(playing, key & 1 ? STREAM_AFTER_SONG : (uint32_t)key * 8); break;
      case 9: stream_playing_toggle(playing); break;
      case 10: stream_playing_clear_added(playing); break;
      case 11: stream_playing_set_mixing(playing, key & 3); break;
      case 12: if (key < 8) stream_playing_next(playing); break;
      default: stream_playing_resume(playing); break;
    }
    aza_sleep(NULL, (uint32_t)aza_random_below(48));
  }
  atomic_store(&crowd.over, true);
  aza_thread_join(device);
  // After all that two songs go into each other as ever.
  Ear ear = {0};
  stream_playing_set_repeat(playing, false);
  stream_playing_set_shuffle(playing, false);
  stream_playing_set_mixing(playing, true);
  stream_playing_sleep_in(playing, 0);
  play(fake, songs, 2);
  stream_playing_seek(playing, DRUMS_MS - 50000);
  aza_sleep(NULL, 32);
  while (!plays(fake, TITLES[1]) && ear.count < 44100 * 60) hear_slowly(fake, &ear, 8192);
  CHECK(plays(fake, TITLES[1]));
  CHECK(ear.count < 44100 * 50);
  free(ear.items);
  let_go(songs, 4);
  fake_free(fake);
}

#include "tests/aside.h"

// ---- in the hand -----------------------------------------------------------------------------------

static Fake *drums_playing(const StreamTrack **track) {
  Fake *fake = fake_new();
  stream_playing_set_device(fake->playing, 44100, 0);
  *track = song("drums 120 900", DRUMS_MS);
  play(fake, track, 1);
  return fake;
}

// The longest silence, in frames. The drums die away between two beats, but never to nothing for long.
static size_t longest_silence(const Ear *ear, size_t from) {
  size_t most = 0, now = 0;
  for (size_t i = from; i < ear->count; i++) {
    now = ear->items[i] == 0 ? now + 1 : 0;
    if (now > most) most = now;
  }
  return most;
}

static uint32_t hold_at(Fake *fake, Ear *ear, uint32_t ms, int frames) {
  uint32_t heard = 0;
  for (int i = 0; i < frames; i++) {
    heard = stream_playing_move_to(fake->playing, ms);
    pull(fake, ear, 512);
    aza_sleep(NULL, 4);
  }
  return heard;
}

static void what_is_under_the_finger_is_heard(void) {
  const StreamTrack *track;
  Fake *fake = drums_playing(&track);
  Ear ear = {0};
  hear(fake, &ear, 8192);
  UNTIL(said(fake, "b"));
  size_t told = fake->said.length;
  stream_playing_take(fake->playing, STREAM_BY_LINE);
  hold_at(fake, &ear, 200, 24);
  size_t before = ear.count;
  uint32_t heard = hold_at(fake, &ear, 60000, 48);
  CHECK(heard >= 60000 && heard < 61000);
  // It is the song itself, on the frame, from the place the finger is at.
  size_t start = 60 * 44100, at = 0;
  for (size_t i = before; i + 4096 < ear.count && !at; i++) {
    float off = 0;
    for (size_t k = 0; k < 2048 && off < 1e-3f; k++) off = fmaxf(off, fabsf(ear.items[i + k] - drum(start + FADE_ + k, 120, 900)));
    if (off < 1e-3f) at = i;
  }
  CHECK(at > 0 && at - before < 4096);
  CHECK(longest_silence(&ear, 0) < 64);
  // Nobody was told, and the player stands where it stood.
  CHECK_INT(fake->said.length, told);
  CHECK(state(fake).position_ms < 1000);
  stream_playing_let_go(fake->playing, true, 60000);
  size_t let = ear.count;
  hear(fake, &ear, 44100);
  CHECK(longest_silence(&ear, let) < 64);
  uint32_t now = stream_playing_position(fake->playing);
  CHECK(now > 60500 && now < 62500);
  let_go(&track, 1);
  free(ear.items);
  fake_free(fake);
}

static void taken_away_it_goes_on_where_it_was(void) {
  const StreamTrack *track;
  Fake *fake = drums_playing(&track);
  Ear ear = {0};
  hear(fake, &ear, 44100);
  stream_playing_take(fake->playing, STREAM_BY_LINE);
  hold_at(fake, &ear, 80000, 32);
  stream_playing_let_go(fake->playing, false, 0);
  size_t let = ear.count;
  hear(fake, &ear, 22050);
  CHECK(longest_silence(&ear, let) < 64);
  uint32_t now = stream_playing_position(fake->playing);
  CHECK(now >= 1000 && now < 2500);
  let_go(&track, 1);
  free(ear.items);
  fake_free(fake);
}

static void a_record_sounds_as_it_is_turned(void) {
  const StreamTrack *track;
  Fake *fake = drums_playing(&track);
  Ear ear = {0};
  hear(fake, &ear, 44100);
  stream_playing_take(fake->playing, STREAM_BY_RECORD);
  hold_at(fake, &ear, 30000, 32);
  // Held still there is nothing to hear.
  size_t from = ear.count;
  hold_at(fake, &ear, 30000, 32);
  float most = 0;
  for (size_t i = from + 8192; i < ear.count; i++) most = fmaxf(most, fabsf(ear.items[i]));
  CHECK(most < 1e-3f);
  // Turned back it runs back, at the hand's own pace.
  from = ear.count;
  uint32_t first = stream_playing_move_to(fake->playing, 30000), last = 0;
  uint64_t began = aza_ticks_ms(), passed = 0;
  while ((passed = aza_ticks_ms() - began) < 512) {
    last = stream_playing_move_to(fake->playing, 30000 - (uint32_t)passed);
    pull(fake, &ear, 256);
    aza_sleep(NULL, 5);
  }
  CHECK(last + 256 < first && last + 640 > first);
  most = 0;
  for (size_t i = from; i < ear.count; i++) most = fmaxf(most, fabsf(ear.items[i]));
  CHECK(most > 0.1f);
  stream_playing_let_go(fake->playing, true, 0);
  hear(fake, &ear, 22050);
  uint32_t now = stream_playing_position(fake->playing);
  CHECK(now > 29000 && now < 30500);
  let_go(&track, 1);
  free(ear.items);
  fake_free(fake);
}

static void whatever_the_hand_does_it_plays_on(void) {
  const StreamTrack *track;
  Fake *fake = drums_playing(&track);
  Ear ear = {0};
  uint32_t seed = 7;
  for (int i = 0; i < 1024; i++) {
    seed = seed * 1664525 + 1013904223;
    uint32_t what = seed >> 28, where = (seed >> 8) % DRUMS_MS;
    if (what < 2) stream_playing_take(fake->playing, seed & 1024 ? STREAM_BY_LINE : STREAM_BY_RECORD);
    else if (what < 4) stream_playing_let_go(fake->playing, seed & 1024, where);
    else if (what == 4) stream_playing_seek(fake->playing, where);
    else if (what == 5) stream_playing_toggle(fake->playing);
    else stream_playing_move_to(fake->playing, where);
    pull(fake, &ear, 512);
    if (i % 16 == 0) aza_sleep(NULL, 1);
  }
  stream_playing_let_go(fake->playing, true, 1000);
  stream_playing_resume(fake->playing);
  stream_playing_seek(fake->playing, 1000);
  hear(fake, &ear, 44100);
  UNTIL(stream_playing_position(fake->playing) >= 1800);
  let_go(&track, 1);
  free(ear.items);
  fake_free(fake);
}

int main(int count, char **arguments) {
  static const Aside ALL[] = {
      ASIDE(an_album_cut_from_one_recording_is_heard_as_the_recording),
      ASIDE(songs_change_on_the_frame_and_the_place_is_what_is_heard),
      ASIDE(an_album_plays_in_order_and_the_queue_works),
      ASIDE(a_song_added_at_the_last_moment_is_still_next),
      ASIDE(a_seek_is_heard_from_that_frame_and_pausing_loses_nothing),
      ASIDE(a_device_with_another_rate_goes_on_from_the_same_place),
      ASIDE(a_song_that_cant_play_says_why_and_the_next_one_does),
      ASIDE(a_connection_that_breaks_mid_song_isnt_heard),
      ASIDE(a_song_that_never_comes_is_waited_for_and_left_at_once),
      ASIDE(it_opens_where_it_was_left),
      ASIDE(an_episode_goes_on_where_it_was_and_another_devices_song_waits),
      ASIDE(autoplay_follows_on_from_the_last_song_without_a_gap),
      ASIDE(the_place_never_goes_back),
      ASIDE(a_song_counts_once_enough_of_it_was_heard),
      ASIDE(songs_go_into_each_other_on_the_beat),
      ASIDE(a_song_put_next_while_the_mix_is_ready_is_the_one_that_comes),
      ASIDE(a_queue_changed_twice_loses_nothing),
      ASIDE(a_queue_changed_again_and_again_loses_nothing_at_another_rate),
      ASIDE(a_song_kept_back_for_one_it_doesnt_go_with_loses_nothing),
      ASIDE(an_album_is_never_mixed),
      ASIDE(it_sleeps_when_it_was_asked_to),
      ASIDE(a_song_taken_out_again_isnt_heard),
      ASIDE(a_queue_changed_while_two_play_together_changes_where_the_second_takes_over),
      ASIDE(sleep_is_forgotten_when_it_should_be),
      ASIDE(a_queue_changed_in_the_last_second_leaves_no_silence),
      ASIDE(repeat_on_and_off_again_repeats_nothing),
      ASIDE(a_queue_of_a_hundred_thousand_songs_never_keeps_anyone_waiting),
      ASIDE(whatever_is_asked_at_once_it_plays_on),
      ASIDE(what_is_under_the_finger_is_heard),
      ASIDE(taken_away_it_goes_on_where_it_was),
      ASIDE(a_record_sounds_as_it_is_turned),
      ASIDE(whatever_the_hand_does_it_plays_on),
      ASIDE(whatever_is_asked_while_songs_are_mixed_it_plays_on),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, arguments);
}
