// Everybody out there: Spotify's Web API and its streaming servers, SoundCloud, Last.fm, LRCLIB, and the
// Stream node of before. As core/src/spotify/*, soundcloud.rs, lastfm.rs, lyrics.rs, old_node.rs.
//
// Every call blocks, takes a token, and answers false with `error`: AZA_NO_NETWORK when it couldn't be
// reached. What it finds is in the arena given, the items of a list too: nothing to free, nor to add to.
#pragma once

#include "../model.h"
#include "../sound/sound.h"

enum { STREAM_CONNECT_MS = 8000 };  // the longest any of them may take to be reached at all

// ---- Spotify's Web API, through his own app ----------------------------------------------------------

typedef struct {
  const char *accounts;  // https://accounts.spotify.com
  const char *api;       // https://api.spotify.com/v1
} StreamSpotifyPlaces;
extern const StreamSpotifyPlaces stream_spotify_places;

extern const char *const stream_playback_client;  // Spotify's desktop client

typedef enum { STREAM_APPROVE_WEB, STREAM_APPROVE_PLAYBACK } StreamApproval;
// Shows Spotify's page with `open`, waits at the loopback address for its answer, and trades it for tokens:
// `tokens` is them as JSON, as they're kept in the Keychain.
bool stream_spotify_authorize(AzaHttp *http, const StreamSpotifyPlaces *places, StreamApproval what, const char *client,
                              void (*open)(void *context, const char *url), void *context, AzaBuf *tokens, AzaCancel *cancel, AzaError *error);
// The access token among them.
AzaStr stream_tokens_access(AzaArena *arena, AzaStr tokens);

typedef struct StreamWeb StreamWeb;  // counted: hold and drop
StreamWeb *stream_web_new(AzaHttp *http, const StreamSpotifyPlaces *places, const char *client, AzaStr tokens,
                          void (*keep)(void *context, AzaStr tokens), void *context);  // `keep`: they were renewed
StreamWeb *stream_web_hold(StreamWeb *web);
void stream_web_drop(StreamWeb *web);
// `path` with its query: "/me/tracks?limit=50". Waits out a 429, renews a 401, as api.rs.
const AzaJson *stream_web_get(StreamWeb *web, AzaArena *arena, const char *path, AzaCancel *cancel, AzaError *error);
const AzaJson *stream_web_send(StreamWeb *web, AzaArena *arena, const char *method, const char *path, AzaStr body, AzaCancel *cancel, AzaError *error);
// Every page's items, one after the other.
typedef AZA_LIST(const AzaJson *) StreamJsonList;
bool stream_web_all(StreamWeb *web, AzaArena *arena, const char *path, StreamJsonList *items, AzaCancel *cancel, AzaError *error);
// No more pages once there are `most`; `stream_web_all` has `STREAM_ALL`.
enum { STREAM_ALL = 1 << 14 };
bool stream_web_upto(StreamWeb *web, AzaArena *arena, const char *path, size_t most, StreamJsonList *items, AzaCancel *cancel, AzaError *error);

// What its answers say. False for what isn't one.
bool stream_web_track(AzaArena *arena, const AzaJson *v, const AzaJson *album, StreamStreamed *row);
bool stream_web_album(AzaArena *arena, const AzaJson *v, StreamItem *item);
bool stream_web_artist(AzaArena *arena, const AzaJson *v, StreamItem *item);
bool stream_web_playlist(AzaArena *arena, const AzaJson *v, StreamItem *item);
bool stream_web_show(AzaArena *arena, const AzaJson *v, StreamItem *item);
bool stream_web_release(AzaArena *arena, const AzaJson *v, StreamRelease *release);
uint32_t stream_web_year(const AzaJson *v);  // 0: none
const char *stream_web_image(AzaArena *arena, const AzaJson *v);
const char *stream_release_subtitle(AzaArena *arena, const char *date, StreamReleaseKind kind);

// ---- Spotify's streaming servers --------------------------------------------------------------------

typedef struct {
  StreamStreamed row;
  const char *released;
  const char *description;
  bool has_left;  // where Spotify has it left off
  uint32_t left_ms;
  bool played;
} StreamEpisodeRow;
typedef AZA_LIST(StreamEpisodeRow) StreamEpisodeList;
bool stream_web_episode(AzaArena *arena, const AzaJson *v, const StreamItem *show, StreamEpisodeRow *row);

typedef struct {
  StreamItem item;
  const char *description;
  StreamEpisodeList episodes;
} StreamShow;

// A query of the Spotify apps' own, by its name and hash (api.rs).
typedef struct {
  const char *name;
  const char *hash;
} StreamGraphQuery;
extern const StreamGraphQuery stream_graph_search, stream_graph_artist;

// A connection, signed in with Premium. A table of functions, since the tests have one of their own
// (tests/core/session.rs). Counted by whoever makes it, through `hold` and `drop`.
typedef struct StreamSession {
  void (*hold)(struct StreamSession *session);
  void (*drop)(struct StreamSession *session);
  bool (*is_live)(struct StreamSession *session);  // once it isn't, it never is again
  bool (*open)(struct StreamSession *session, StreamId id, bool loudness, StreamOpened *opened, AzaCancel *cancel, AzaError *error);
  void (*prepare)(struct StreamSession *session, StreamId id);  // fetches the start of a song that's next, by itself
  void (*expect)(struct StreamSession *session, StreamId id);   // the same for one that may well be asked for any moment
  bool (*here)(struct StreamSession *session, StreamId id);     // that one, and all of it came
  // Writes a plain Ogg Vorbis file, and answers how loud it is. Turned down its key: AZA_REFUSED.
  bool (*save)(struct StreamSession *session, StreamId id, const char *to, void (*progress)(void *context, float part), void *context, float *db, float *peak,
               AzaCancel *cancel, AzaError *error);
  const AzaJson *(*ask)(struct StreamSession *session, AzaArena *arena, const StreamGraphQuery *query, AzaStr variables, AzaCancel *cancel, AzaError *error);
  const AzaJson *(*lyrics)(struct StreamSession *session, AzaArena *arena, StreamId id, AzaCancel *cancel, AzaError *error);
  bool (*follow_on)(struct StreamSession *session, AzaArena *arena, StreamId context, const StreamId *recent, size_t count, StreamStreamedList *songs, AzaCancel *cancel,
                    AzaError *error);
  bool (*show)(struct StreamSession *session, AzaArena *arena, StreamId id, StreamShow *show, AzaCancel *cancel, AzaError *error);
  bool (*playlist)(struct StreamSession *session, AzaArena *arena, StreamId id, const char **name, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error);
} StreamSession;

typedef enum { STREAM_WELCOME, STREAM_REFUSED_LOGIN, STREAM_REFUSED_PREMIUM, STREAM_UNREACHABLE } StreamRefusal;
typedef struct {
  const char *token;  // straight from an approval; or NULL and
  const char *saved;  // what an earlier session answered
} StreamLogin;
typedef struct {
  void *context;
  // `saved`: the credentials to keep. Why not, in words for people, in `error`.
  StreamRefusal (*connect)(void *context, const StreamLogin *login, const char *device, StreamSession **session, AzaBuf *saved, AzaCancel *cancel, AzaError *error);
  void (*end)(void *context);  // frees `context`, after its last use; may be NULL
} StreamConnect;
// The real one. `cache`: the folder for songs streamed, `most` bytes of them; `access_point`: "host:port" to
// go to instead of asking for one, or NULL.
StreamConnect stream_librespot(AzaHttp *http, const char *cache, uint64_t most, const char *access_point);

// What the apps' search and artist page say (`graph_search`, `artist_overview`).
typedef struct {
  bool is_song;
  StreamStreamed song;
  StreamItem item;
} StreamFound;
typedef AZA_LIST(StreamFound) StreamFoundList;
typedef enum { STREAM_GRAPH_TOP = 1, STREAM_GRAPH_SONGS = 2, STREAM_GRAPH_ALBUMS = 4, STREAM_GRAPH_PLAYLISTS = 8, STREAM_GRAPH_ARTISTS = 16, STREAM_GRAPH_PODCASTS = 32 } StreamGraphKind;
void stream_graph_found(AzaArena *arena, const AzaJson *v, uint32_t kinds, StreamFoundList *found);  // in that order
typedef struct {
  StreamItem item;
  StreamArtist about;
  StreamStreamedList songs;
  StreamReleaseList releases;
} StreamOverview;
bool stream_graph_overview(AzaArena *arena, const AzaJson *v, StreamOverview *overview);

// ---- SoundCloud -------------------------------------------------------------------------------------

typedef struct StreamCloud StreamCloud;
// `web` and `api`: its addresses, NULL for the real ones. What it has to keep, such as its client id, goes
// through `get` and `set`: the library's `kv`.
typedef struct {
  void *context;
  char *(*get)(void *context, const char *key);  // from malloc, or NULL
  void (*set)(void *context, const char *key, const char *value);
} StreamKept;
StreamCloud *stream_cloud_new(AzaHttp *http, const StreamKept *kept, const char *web, const char *api, const char *audio_folder);
void stream_cloud_free(StreamCloud *cloud);
void stream_cloud_set_token(StreamCloud *cloud, const char *token);  // or NULL
bool stream_cloud_signed_in(StreamCloud *cloud);
const AzaJson *stream_cloud_get(StreamCloud *cloud, AzaArena *arena, const char *path, AzaCancel *cancel, AzaError *error);
const AzaJson *stream_cloud_send(StreamCloud *cloud, AzaArena *arena, const char *method, const char *path, AzaStr body, AzaCancel *cancel, AzaError *error);
bool stream_cloud_all(StreamCloud *cloud, AzaArena *arena, const char *path, StreamJsonList *items, AzaCancel *cancel, AzaError *error);
bool stream_cloud_upto(StreamCloud *cloud, AzaArena *arena, const char *path, size_t most, StreamJsonList *items, AzaCancel *cancel, AzaError *error);
// Songs whole, by number: its lists leave most of them out.
bool stream_cloud_tracks(StreamCloud *cloud, AzaArena *arena, const uint64_t *numbers, size_t count, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error);
// A song's file, downloaded whole. `encrypted`: that's why not.
bool stream_cloud_audio(StreamCloud *cloud, StreamId id, char path[1024], char extension[8], bool *encrypted, AzaCancel *cancel, AzaError *error);
bool stream_cloud_here(StreamCloud *cloud, StreamId id);  // it was, before
bool stream_cloud_track(AzaArena *arena, const AzaJson *v, StreamStreamed *row);
bool stream_cloud_playlist(AzaArena *arena, const AzaJson *v, StreamItem *item);
bool stream_cloud_user(AzaArena *arena, const AzaJson *v, StreamItem *item);
uint64_t stream_cloud_number(StreamId id);  // 0: not one of its

// ---- Last.fm ----------------------------------------------------------------------------------------

typedef struct {
  const char *address;  // NULL: the real one
  const char *key;
  const char *secret;
} StreamLastFm;
typedef struct {
  int64_t n;
  const char *artist;
  const char *track;
  const char *album;
  int64_t at;
  int64_t seconds;
} StreamScrobble;
bool stream_lastfm_begin(AzaHttp *http, const StreamLastFm *lastfm, AzaBuf *token, AzaBuf *url, AzaCancel *cancel, AzaError *error);
bool stream_lastfm_finish(AzaHttp *http, const StreamLastFm *lastfm, const char *token, AzaBuf *session, AzaBuf *name, AzaCancel *cancel, AzaError *error);
bool stream_lastfm_now_playing(AzaHttp *http, const StreamLastFm *lastfm, const char *session, const StreamScrobble *song, AzaCancel *cancel, AzaError *error);
bool stream_lastfm_scrobble(AzaHttp *http, const StreamLastFm *lastfm, const char *session, const StreamScrobble *songs, size_t count, AzaCancel *cancel, AzaError *error);

// ---- lyrics -----------------------------------------------------------------------------------------

bool stream_parse_lrc(AzaArena *arena, AzaStr text, const char *source, StreamLyrics *lyrics);
bool stream_lyrics_of_spotify(AzaArena *arena, const AzaJson *v, StreamLyrics *lyrics);
// `found` is false where it has none and said so.
bool stream_lrclib(AzaHttp *http, const char *address, AzaArena *arena, const char *artist, const char *title, const char *album, uint32_t ms, StreamLyrics *lyrics, bool *found,
                   AzaCancel *cancel, AzaError *error);
const StreamLyrics *stream_best_lyrics(const StreamLyrics *const *candidates, size_t count);  // any may be NULL

// ---- the Stream node of before ------------------------------------------------------------------------

typedef struct StreamOldNode StreamOldNode;  // counted
typedef bool (*StreamProve)(void *context, AzaStr challenge, AzaBuf *certificate, AzaBuf *proof, AzaCancel *cancel, AzaError *error);
StreamOldNode *stream_old_node_new(AzaHttp *http, const char *address, StreamProve prove, void *context, void (*end)(void *context));
StreamOldNode *stream_old_node_hold(StreamOldNode *node);
void stream_old_node_drop(StreamOldNode *node);
bool stream_old_node_read(StreamOldNode *node, const char *hash, uint64_t at, size_t length, AzaBuf *out, AzaCancel *cancel, AzaError *error);
