// From a file, or one still arriving, to the ear: decoding, loudness, the queue and the player. As
// core/src/{decode,mp4,tone,output,queue,player}.rs, and scan.rs for what a file says of itself.
#pragma once

#include "../model.h"

// ---- bytes ----------------------------------------------------------------------------------------

// A file, or something that behaves like one while it arrives. For one thread at a time.
typedef struct StreamBytes {
  // Blocks for at least one byte; 0 at the end, below 0 with `error` filled in: AZA_NO_NETWORK when the song
  // is fine and the way to it isn't, AZA_CANCELLED when nobody waits any more.
  ptrdiff_t (*read)(struct StreamBytes *bytes, void *out, size_t length, AzaError *error);
  bool (*seek)(struct StreamBytes *bytes, uint64_t to);
  uint64_t (*length)(struct StreamBytes *bytes);  // 0: not known
  void (*close)(struct StreamBytes *bytes);
  bool (*whole)(struct StreamBytes *bytes);       // nothing of it is still to come; NULL: nothing ever is
} StreamBytes;
StreamBytes *stream_open_file(const char *path, AzaError *error);

typedef struct {
  float factor;  // times every sample
  bool limited;  // Spotify lets a quiet song grow past full scale and holds its peaks down
} StreamGain;
extern const StreamGain stream_gain_none;
StreamGain stream_gain_replay(float db, float peak);   // NAN for what isn't known
StreamGain stream_gain_spotify(float db, float peak);

typedef struct {
  StreamBytes *bytes;
  char extension[8];  // of the file; "" when it isn't known
  StreamGain gain;
} StreamOpened;

// ---- decoding -------------------------------------------------------------------------------------

typedef struct StreamDecoder StreamDecoder;
// Takes the bytes over, also when it fails. FLAC, MP3, AAC and ALAC in MP4, WAV and AIFF, Ogg Vorbis and Opus.
StreamDecoder *stream_decoder_open(StreamBytes *bytes, const char *extension, AzaError *error);
uint32_t stream_decoder_rate(const StreamDecoder *decoder);
uint32_t stream_decoder_channels(const StreamDecoder *decoder);
uint32_t stream_decoder_ms(const StreamDecoder *decoder);  // 0: not known
bool stream_decoder_seek(StreamDecoder *decoder, uint32_t ms, AzaError *error);
bool stream_decoder_seek_frame(StreamDecoder *decoder, uint64_t frame, AzaError *error);  // to the frame
// The next frames, interleaved; NULL at the end or, with `error`, when it broke. Good until the next call.
const float *stream_decoder_next(StreamDecoder *decoder, size_t *frames, AzaError *error);
void stream_decoder_close(StreamDecoder *decoder);

// ---- what a file says of itself ----------------------------------------------------------------------

typedef struct {
  const char *title;  // "" for what isn't there
  const char *artist;
  const char *album_artist;
  const char *album;
  uint32_t track_number;
  uint32_t disc_number;
  uint32_t year;  // 0: none
  uint32_t duration_ms;
  const char *quality;  // "FLAC 24/96"
  double gain;    // NAN: none
  double peak;
  AzaStr cover;   // the picture's bytes, or none
  AzaStr lyrics;  // or none
} StreamTags;
// As lofty reads them for scan.rs: ID3v1 and v2.2–2.4, APE, Vorbis comments, MP4, RIFF and AIFF.
bool stream_read_tags(const char *path, AzaArena *arena, StreamTags *tags, AzaError *error);

// ---- the player -----------------------------------------------------------------------------------

typedef struct {
  void *context;
  // A song's sound. Blocks while it's on its way.
  bool (*open)(void *context, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error);
  void (*prepare)(void *context, const StreamTrack *track);     // it is next, in about a minute
  uint32_t (*starts_at)(void *context, const StreamTrack *track);  // an episode where it was left
  bool (*here)(void *context, const StreamTrack *track);        // all of it is on this device; without this nothing is mixed
} StreamSupply;

typedef enum {
  STREAM_EVENT_CHANGED,   // the status, the song or the queue
  STREAM_EVENT_BEGAN,     // another song is heard
  STREAM_EVENT_COUNTED,   // enough for History; `began` in Unix seconds
  STREAM_EVENT_HEARD,     // enough for Last.fm
  STREAM_EVENT_QUEUE,     // the queue's songs changed: `saved` is what to keep, as JSON
  STREAM_EVENT_PLACE,     // `index` and `ms`, to go on from after the app is gone
  STREAM_EVENT_FINISHED,  // heard to its end
  STREAM_EVENT_FAILED,    // `message`
} StreamEventKind;

typedef struct {
  StreamEventKind kind;
  const StreamTrack *track;
  int64_t began;
  uint32_t index;
  uint32_t ms;
  AzaStr saved;
  const char *message;
} StreamEvent;

typedef struct StreamPlaying StreamPlaying;  // the player itself: `StreamPlayer` is what it looks like
// `tell` is called on the player's own threads with no lock held, in order.
StreamPlaying *stream_playing_new(const StreamSupply *supply, void (*tell)(void *context, const StreamEvent *event), void *context);
void stream_playing_free(StreamPlaying *playing);  // waits for its threads

// Main-thread quick, all of them; what they do is in the next snapshot at once.
const AzaPlace *stream_playing_state(const StreamPlaying *playing);  // of `StreamPlayer`s
const AzaPlace *stream_playing_queue(const StreamPlaying *playing);  // of `StreamQueue`s
uint32_t stream_playing_position(const StreamPlaying *playing);
void stream_playing_toggle(StreamPlaying *playing);
void stream_playing_pause(StreamPlaying *playing);
void stream_playing_resume(StreamPlaying *playing);
void stream_playing_next(StreamPlaying *playing);
void stream_playing_previous(StreamPlaying *playing);
void stream_playing_back(StreamPlaying *playing);
void stream_playing_seek(StreamPlaying *playing, uint32_t ms);
void stream_playing_take(StreamPlaying *playing, StreamGrip how);  // these three: see stream_take
uint32_t stream_playing_move_to(StreamPlaying *playing, uint32_t ms);
void stream_playing_let_go(StreamPlaying *playing, bool there, uint32_t ms);
void stream_playing_jump(StreamPlaying *playing, uint64_t key);
void stream_playing_set_shuffle(StreamPlaying *playing, bool on);
void stream_playing_set_repeat(StreamPlaying *playing, bool on);
void stream_playing_remove(StreamPlaying *playing, const uint64_t *keys, size_t count);
void stream_playing_move(StreamPlaying *playing, uint64_t key, uint64_t before);
void stream_playing_clear_added(StreamPlaying *playing);

// From a worker: any length of songs, each counted, which it holds for itself.
void stream_playing_play(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count, size_t start, const char *title, StreamId context, bool shuffle);
void stream_playing_play_next(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count);
void stream_playing_play_later(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count);
void stream_playing_add_autoplay(StreamPlaying *playing, const StreamTrack *const *tracks, size_t count);
// The queue as `saved` had it. `track` finds a song by its id, held for the caller, or NULL.
void stream_playing_restore(StreamPlaying *playing, AzaStr saved, uint32_t index, uint32_t ms, const StreamTrack *(*track)(void *context, StreamId id), void *context);
// Another device's song, put up here paused at `ms`, as if the app had been left on it there. Nothing if it plays.
void stream_playing_cue(StreamPlaying *playing, const StreamTrack *track, uint32_t ms);
// Whether it's on the queue's last song with nothing after it, and what autoplay has to know: the song's key
// and the last Spotify songs heard, newest first.
typedef struct {
  uint64_t key;
  StreamId context;
  StreamId recent[20];
  size_t recent_count;
  StreamId heard[20];  // the last songs of any kind
  size_t heard_count;
} StreamLast;
bool stream_playing_last(StreamPlaying *playing, StreamLast *last);

// The audio device's end: `stream_render` and what's beside it in stream_core.h.
uint32_t stream_playing_render(StreamPlaying *playing, float *left, float *right, uint32_t frames);
void stream_playing_set_device(StreamPlaying *playing, uint32_t rate, uint32_t latency_ms);
void stream_playing_set_mixing(StreamPlaying *playing, bool on);  // one song into the next, on the beat; not at first
void stream_playing_set_volume(StreamPlaying *playing, float volume);
void stream_playing_watch(StreamPlaying *playing, bool on);
void stream_playing_heard(const StreamPlaying *playing, float out[STREAM_HEARD]);
void stream_playing_sleep_in(StreamPlaying *playing, uint32_t ms);  // as stream_sleep_in
void stream_playing_hurry(StreamPlaying *playing);  // for whoever hears faster than time goes by: its threads look again now
uint64_t stream_playing_missed(const StreamPlaying *playing);
