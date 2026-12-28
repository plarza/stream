// Spotify's streaming servers, from the inside: one signed-in connection to an access point and the HTTP
// services beside it.
#pragma once

#include <pthread.h>
#include <stdatomic.h>

#include "inside.h"
#include "proto.h"
#include "spotify_keys.h"
#include "wire.h"

// Where the servers are. The tests have their own.
typedef struct {
  const char *access_point;  // "host:port", or NULL to ask for some
  const char *resolver;      // https://apresolve.spotify.com
  const char *client_token;
  const char *login5;
  const char *partner;
  const char *scheme;        // of the resolved API servers: https
  const char *last_point;    // "host:port" of these two for when the resolver doesn't answer
  const char *last_api;
  const uint8_t *server_key; // what access points sign with, 256 bytes
  uint32_t second;           // 1000 ms; a test's go faster
} StreamSpotifyServers;
extern const StreamSpotifyServers stream_spotify_servers;
StreamConnect stream_librespot_at(AzaHttp *http, const char *cache, uint64_t most, const StreamSpotifyServers *servers);

// ---- ids ----------------------------------------------------------------------------------------------

typedef enum { STREAM_URI_OTHER, STREAM_URI_TRACK, STREAM_URI_EPISODE, STREAM_URI_ALBUM, STREAM_URI_ARTIST, STREAM_URI_PLAYLIST, STREAM_URI_SHOW } StreamUriKind;
typedef struct {
  StreamUriKind kind;
  uint8_t id[16];
} StreamUri;
bool stream_uri_read(AzaStr text, StreamUri *uri);  // false for what isn't one; other kinds are OTHER
void stream_uri_text(const StreamUri *uri, char text[64]);
bool stream_from_base62(AzaStr text, uint8_t id[static 16]);  // 22 letters
void stream_to_base62(const uint8_t id[static 16], char text[static 23]);

typedef struct {
  uint8_t bytes[20];
} StreamFileId;
StreamFileId stream_file_id(AzaStr bytes);  // short ones have zeros behind them

// ---- the line to an access point ------------------------------------------------------------------------

typedef struct {
  const char *username;  // or NULL
  uint32_t kind;
  AzaStr data;
} StreamCredentials;
enum { STREAM_BY_SAVED = 1, STREAM_BY_TOKEN = 3 };
bool stream_credentials_read(AzaArena *arena, AzaStr saved, StreamCredentials *credentials);
void stream_credentials_write(AzaBuf *saved, const StreamCredentials *credentials);

typedef enum : uint8_t {
  STREAM_PING = 0x04,
  STREAM_REQUEST_KEY = 0x0c,
  STREAM_KEY = 0x0d,
  STREAM_KEY_ERROR = 0x0e,
  STREAM_COUNTRY = 0x1b,
  STREAM_PONG = 0x49,
  STREAM_PONG_ACK = 0x4a,
  STREAM_PRODUCT = 0x50,
  STREAM_LOGIN = 0xab,
  STREAM_WELCOMED = 0xac,
  STREAM_LOGIN_FAILED = 0xad,
} StreamPacket;

typedef struct StreamLine StreamLine;
StreamLine *stream_line_open(const char *host, uint16_t port, const uint8_t *server_key, uint64_t until, AzaCancel *cancel, AzaError *error);
void stream_line_send(StreamLine *line, StreamPacket packet, AzaStr payload);
// A packet whole, or none of it yet. Over also when it isn't what the server sent.
StreamWireRead stream_line_read(StreamLine *line, uint8_t *packet, AzaBuf *payload, uint64_t until, AzaCancel *cancel);
void stream_line_close(StreamLine *line);
enum { STREAM_NOT_REFUSED = -1, STREAM_TRY_ANOTHER = 2, STREAM_NEEDS_PREMIUM = 11, STREAM_BAD_CREDENTIALS = 12, STREAM_NOT_VALIDATED = 13 };
// `welcome`: what to sign in with from now on. `refused`: the server's reason, when it gave one.
bool stream_line_login(StreamLine *line, const StreamCredentials *credentials, const char *device, AzaArena *arena, StreamCredentials *welcome, int *refused, AzaCancel *cancel,
                       AzaError *error);

bool stream_welcome_read(AzaArena *arena, AzaStr message, StreamCredentials *welcome);
bool stream_refusal_read(AzaStr message, int *refused, AzaError *error);  // false, always, with why in `error`

// ---- a session --------------------------------------------------------------------------------------------

typedef struct StreamSongCache StreamSongCache;
typedef struct StreamAskedKey StreamAskedKey;

typedef struct {
  char *text;
  int64_t until;  // Unix ms
} StreamToken;

typedef struct {
  char domain[64];
  uint64_t free_at;  // in ticks of a microsecond
} StreamRate;

typedef struct {
  char host[256];
  uint16_t port;
} StreamPlace;
typedef AZA_LIST(StreamPlace) StreamPlaces;

typedef struct {
  StreamSession face;
  _Atomic uint32_t holds;
  AzaHttp *http;
  StreamSpotifyServers servers;
  char *device;
  StreamSongCache *cache;
  AzaCancel *over;  // once nobody holds it
  StreamLine *line;
  AzaThread *reader;

  pthread_mutex_t lock;  // of what follows
  bool dead;
  AzaSignal *told;  // something of these came
  bool has_country;
  bool has_product;
  char country[8];
  char product[32];
  char catalogue[32];
  bool filters_explicit;
  uint32_t next_key;
  StreamAskedKey *keys;
  size_t jobs;  // under way in the pool
  pthread_cond_t jobs_done;
  void *next;  // the song that's next, opened ahead
  StreamId next_id;
  void *likely;  // one that may be played at any moment
  StreamId likely_id;

  // Of the HTTP services.
  char *username;
  AzaBuf credentials;
  pthread_mutex_t rate_lock;
  StreamRate rates[16];
  StreamTurn *resolving;
  StreamPlaces access_points;
  StreamPlaces api_servers;
  StreamPlace api_server;  // in use, or ""
  StreamTurn *naming;      // of the client
  StreamToken client;
  StreamTurn *entering;    // for an access token
  StreamToken access;
} StreamSpotify;

bool stream_spotify_live(StreamSpotify *spotify);
bool stream_lost(AzaError *error);  // AZA_NO_NETWORK, in its words
void stream_spotify_read_line(void *spotify);  // the reader's work
void stream_spotify_product(StreamSpotify *spotify, AzaStr xml);
bool stream_spotify_key(StreamSpotify *spotify, const uint8_t track[static 16], const StreamFileId *file, uint8_t key[static 16], AzaCancel *cancel, AzaError *error);

// ---- its HTTP services -------------------------------------------------------------------------------------

// Asks under the client's name, no more than Spotify allows, and waits out a 429 of a few seconds.
bool stream_spotify_http(StreamSpotify *spotify, AzaAsk *ask, AzaAnswer *answer, AzaError *error);
bool stream_spotify_access_point(StreamSpotify *spotify, StreamPlace *place, AzaCancel *cancel, AzaError *error);
bool stream_spotify_client_token(StreamSpotify *spotify, AzaArena *arena, const char **token, AzaCancel *cancel, AzaError *error);
bool stream_spotify_access_token(StreamSpotify *spotify, AzaArena *arena, const char **token, AzaCancel *cancel, AzaError *error);
typedef enum { STREAM_PLAIN, STREAM_AS_JSON, STREAM_AS_PROTO, STREAM_AS_PROTO_UNSALTED, STREAM_UNSALTED } StreamAskKind;
// One of the API servers, `path` from its root: up to ten tries, on another server after each third.
bool stream_spotify_api(StreamSpotify *spotify, AzaArena *arena, StreamAskKind kind, const char *path, AzaStr body, AzaStr *answer, AzaCancel *cancel, AzaError *error);
// What the servers of its tokens say, still in the message.
typedef struct {
  uint32_t kind;
  AzaStr token;
  int32_t refresh_after;
  AzaStr state;
  bool challenged;
  int32_t length;
  AzaStr prefix;  // in hex
} StreamClientAnswer;
bool stream_client_answer_read(AzaStr message, StreamClientAnswer *answer);
typedef struct {
  bool ok;
  AzaStr token;
  int32_t good_for;
  uint32_t error;  // where `has_error`
  bool has_error;
  bool has_challenges;
  AzaStr challenges;
  AzaStr context;
} StreamLoginAnswer;
bool stream_login_answer_read(AzaStr message, StreamLoginAnswer *answer);
int64_t stream_retry_after(const AzaAnswer *answer);  // ms to wait after a 429; below 0: none, or too long

// ---- its catalogue -------------------------------------------------------------------------------------------

typedef enum { STREAM_OGG_96, STREAM_OGG_160, STREAM_OGG_320, STREAM_MP3_256, STREAM_MP3_320, STREAM_MP3_160, STREAM_MP3_96, STREAM_FORMATS } StreamFormat;
typedef struct {
  uint8_t gid[16];
  int32_t duration;
  bool explicit_words;
  bool available;
  bool has[STREAM_FORMATS];
  StreamFileId files[STREAM_FORMATS];
  size_t file_count;  // of any format
  uint8_t (*others)[16];
  size_t other_count;
} StreamPlayable;
typedef struct {
  const char *country;
  const char *catalogue;
  int64_t now;  // Unix ms
} StreamCustomer;
bool stream_playable_read(AzaArena *arena, StreamUriKind kind, AzaStr message, const StreamCustomer *who, StreamPlayable *item);
bool stream_track_read(AzaArena *arena, AzaStr message, StreamStreamed *row);
typedef struct {
  const char *name;
  const char *description;
  const char *publisher;
  const char *art;
  uint8_t (*episodes)[16];
  size_t episode_count;
} StreamShowRead;
bool stream_show_read(AzaArena *arena, AzaStr message, StreamShowRead *show);
// `published`: Unix ms, to sort by.
bool stream_episode_read(AzaArena *arena, AzaStr message, StreamEpisodeRow *row, int64_t *published);
typedef AZA_LIST(StreamUri) StreamUris;
bool stream_playlist_read(AzaArena *arena, AzaStr message, const char **name, StreamUris *items);
bool stream_metadata(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uri, AzaStr *message, AzaCancel *cancel, AzaError *error);
bool stream_metadata_read(AzaStr response, AzaStr *message);  // what is inside the answer to that
bool stream_spotify_playable(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uri, StreamPlayable *item, AzaCancel *cancel, AzaError *error);
// Those that could be found, in order.
void stream_spotify_songs(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uris, size_t count, StreamStreamedList *songs, AzaCancel *cancel);
bool stream_spotify_show(StreamSpotify *spotify, AzaArena *arena, StreamId id, StreamShow *show, AzaCancel *cancel, AzaError *error);
bool stream_spotify_playlist(StreamSpotify *spotify, AzaArena *arena, StreamId id, const char **name, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error);
bool stream_spotify_follow_on(StreamSpotify *spotify, AzaArena *arena, StreamId context, const StreamId *recent, size_t count, StreamStreamedList *songs, AzaCancel *cancel,
                              AzaError *error);

// ---- its audio files --------------------------------------------------------------------------------------------

typedef struct {
  const char *url;
  int64_t until;  // Unix ms; INT64_MAX: for good
} StreamCdnUrl;
typedef AZA_LIST(StreamCdnUrl) StreamCdnUrls;
// The items are in the arena.
bool stream_cdn_read(AzaArena *arena, AzaStr message, StreamCdnUrls *urls, AzaError *error);

StreamSongCache *stream_song_cache_new(const char *folder, uint64_t most, AzaError *error);
void stream_song_cache_free(StreamSongCache *cache);
int stream_song_cache_open(StreamSongCache *cache, const StreamFileId *file);  // below 0: isn't there
char *stream_song_cache_part(StreamSongCache *cache);  // where one can be written; from malloc
void stream_song_cache_keep(StreamSongCache *cache, const StreamFileId *file, const char *path, uint64_t size);  // takes the file there
void stream_song_cache_drop(StreamSongCache *cache, const StreamFileId *file);

typedef struct StreamDownload StreamDownload;
// Starts to fetch it, all of it, from where it's read on. For one reader.
StreamDownload *stream_download_new(StreamSpotify *spotify, const StreamFileId *file);
bool stream_download_size(StreamDownload *download, uint64_t *size, AzaCancel *cancel, AzaError *error);  // waits until it's known
ptrdiff_t stream_download_read(StreamDownload *download, void *out, size_t length, uint64_t at, AzaCancel *cancel, AzaError *error);
void stream_download_close(StreamDownload *download);
bool stream_download_whole(StreamDownload *download);

typedef struct StreamSound StreamSound;  // one of Spotify's files, decrypted
StreamSound *stream_sound_open(StreamSpotify *spotify, StreamId id, AzaCancel *cancel, AzaError *error);
void stream_sound_opened(StreamSound *sound, bool loudness, AzaCancel *cancel, StreamOpened *opened);  // `sound` is its bytes now
bool stream_sound_save(StreamSound *sound, const char *to, void (*progress)(void *context, float part), void *context, float *db, float *peak, AzaCancel *cancel, AzaError *error);
bool stream_sound_whole(StreamSound *sound);  // nothing of it is still to come
void stream_sound_close(StreamSound *sound);
