// What the parts of the core say to each other. The things themselves are those of `stream_core.h`: a
// `StreamTrack` or `StreamItem` found by a service has its text in the arena it was asked with; one that
// outlives that is copied, or is in a snapshot.
#pragma once

#include "base/base.h"
#include "base/http.h"
#include "base/json.h"
#include "base/snap.h"
#include "base/task.h"
#include "base/unicode.h"
#include "stream_core.h"

// What a failure is to the app.
StreamError stream_error_of(const AzaError *error);

// ---- ids ------------------------------------------------------------------------------------------

StreamId stream_id_str(AzaStr text);
AzaStr stream_str(StreamId id);
StreamId stream_id_format(const char *format, ...) __attribute__((format(printf, 1, 2)));
// "track" of `spotify:track:…`; what comes after the second colon.
AzaStr stream_id_kind(AzaStr id);
AzaStr stream_id_rest(AzaStr id);

// ---- songs that are held --------------------------------------------------------------------------

// A song by itself, counted (`aza_snap_hold`, `aza_snap_drop`): for a queue, a list, the player.
const StreamTrack *stream_track_copy(const StreamTrack *track);
// Into an arena, texts and credits too.
StreamItem stream_put_item(AzaArena *arena, const StreamItem *item);
StreamTrack stream_put_track(AzaArena *arena, const StreamTrack *track);

typedef AZA_LIST(StreamItem) StreamItemList;
typedef AZA_LIST(StreamRelease) StreamReleaseList;

// A song as a streaming service describes it.
typedef struct {
  StreamId id;
  const char *title;
  const char *artist;
  StreamId artist_id;
  const StreamCredit *artists;
  uint32_t artist_count;
  const char *album;
  StreamId album_id;
  const char *art;   // or NULL
  uint32_t duration_ms;
  uint32_t track_number;
  uint32_t disc_number;
  const char *isrc;  // or NULL
} StreamStreamed;
typedef AZA_LIST(StreamStreamed) StreamStreamedList;
// As `row_to_track` (spotify/api.rs) and `row_track` (soundcloud.rs) have it.
StreamTrack stream_track_of(const StreamStreamed *row);

// ---- as JSON, the way serde writes them: what other devices and old files hold ----------------------

void stream_write_item(AzaJsonOut *out, const StreamItem *item);
bool stream_read_item(AzaArena *arena, const AzaJson *json, StreamItem *item);
void stream_write_track(AzaJsonOut *out, const StreamTrack *track);
bool stream_read_track(AzaArena *arena, const AzaJson *json, StreamTrack *track);
void stream_write_release(AzaJsonOut *out, const StreamRelease *release);
bool stream_read_release(AzaArena *arena, const AzaJson *json, StreamRelease *release);
void stream_write_artist(AzaJsonOut *out, const StreamArtist *artist);
bool stream_read_artist(AzaArena *arena, const AzaJson *json, StreamArtist *artist);
void stream_write_lyrics(AzaJsonOut *out, const StreamLyrics *lyrics);
bool stream_read_lyrics(AzaArena *arena, const AzaJson *json, StreamLyrics *lyrics);
