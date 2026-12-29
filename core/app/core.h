// The core itself: what `StreamCore` is, who owns what of it, and what its parts ask of each other.
//
// Threads. Anything in stream_core.h may be called from any thread and never waits: it reads a snapshot, or puts
// what's asked in a queue. The work is done by
//   pool     blocks on the disk and the network, each piece of work with a token to be called off with
//   lanes    one after the other, on the pool: what changes the library in the order it was asked, and whose it is
//   readers  makes the snapshots of what's shown (feeds.c)
//   the player's own threads (sound/), the sync engine's, and one that walks the music folders (scan.c)
// Locks. Each is for one piece of state, held for a few instructions and never during a read, a write, a request or
// a callback; none is taken while another is held, but a pool's to start work. Snapshots are published to an `AzaPlace`.
#pragma once

#include <stdatomic.h>
#include <pthread.h>

#include "../services/services.h"
#include "../sound/sound.h"
#include "account/aza.h"
#include "held.h"
#include "lists.h"

// ---- asking (deliver.c) ----------------------------------------------------------------------------------

// Something asked for: it runs once the library is open, and then answers, unless it was called off.
typedef struct StreamAsk {
  StreamCore *core;
  AzaCancel *cancel;
  AzaArena arena;       // what was asked, and what the answer points to
  void *with;           // what was asked: whatever `work` takes, in `arena`
  StreamAnswer answer;
  StreamTicket ticket;
  StreamDone done;
  void *context;
  bool (*work)(struct StreamAsk *ask, AzaError *error);
  bool quiet;           // what goes wrong is for the log only
  uint8_t lane;         // one after the other with those in the same: a `StreamLane`, or 0
  bool gone;            // called off
  struct StreamAsk *next;       // in the queue it's in
  struct StreamAsk *next_live;  // of all there are
} StreamAsk;
typedef bool (*StreamAskWork)(StreamAsk *ask, AzaError *error);
#define STREAM_WITH(type, ask) ((type *)(ask)->with)

StreamAsk *stream_ask_new(StreamCore *core, StreamDone done, void *context, size_t with);  // `with`: zeroed bytes
StreamTicket stream_ask_go(StreamAsk *ask, StreamAskWork work);        // on the pool
typedef enum : uint8_t { STREAM_EDITS = 1, STREAM_ACCOUNTS, STREAM_LANES } StreamLane;
StreamTicket stream_ask_in(StreamLane lane, StreamAsk *ask, StreamAskWork work);
static inline StreamTicket stream_ask_in_order(StreamAsk *ask, StreamAskWork work) { return stream_ask_in(STREAM_EDITS, ask, work); }
void stream_ask_end(StreamAsk *ask, bool good, AzaError *error);  // of one that never went anywhere
void stream_go(StreamCore *core, StreamAskWork work);  // the core's own: nobody waits for it, and what goes wrong is logged

void stream_call_off(StreamCore *core, StreamTicket ticket);  // stops it, and its `done` is told: STREAM_OK

void stream_tell(StreamCore *core, StreamTopic topic);  // its snapshot is another
void stream_say(StreamCore *core, const char *format, ...) __attribute__((format(printf, 2, 3)));
void stream_show_page(StreamCore *core, const char *url);
void stream_tell_signed_out(StreamCore *core);
char *stream_secret(StreamCore *core, const char *key);  // from malloc, or NULL
void stream_set_secret(StreamCore *core, const char *key, const char *value);
#define STREAM_WEB_TOKENS "spotify.web"
#define STREAM_PLAYBACK_LOGIN "spotify.playback"

typedef struct StreamDelivery StreamDelivery;
StreamDelivery *stream_delivery_new(void);
void stream_delivery_free(StreamDelivery *delivery);
// The library is open, or `error` says why it isn't: what waited for it goes on.
void stream_delivery_begin(StreamCore *core, const AzaError *error);
void stream_delivery_close(StreamCore *core);  // nothing comes after this

// The errors that mean something to the app beside their words.
bool stream_fail_signed_out(AzaError *error);  // to Spotify; false
bool stream_is_signed_out(const AzaError *error);
bool stream_fail_not_found(AzaError *error);
bool stream_fail_other_account(AzaError *error);
StreamError stream_answer_of(AzaError *error);  // and puts its message into words for people

// ---- once and again, but not at once (deliver.c) ----------------------------------------------------------

// Work that's done again whenever it was raised: many raises are one, `least_ms` apart, the last one always.
typedef struct {
  StreamCore *core;
  void (*work)(StreamCore *core);
  uint32_t least_ms;
  pthread_mutex_t lock;
  bool raised;
  bool running;
  uint64_t ended;
} StreamAgain;
void stream_again_init(StreamAgain *again, StreamCore *core, uint32_t least_ms, void (*work)(StreamCore *core));
void stream_again_raise(void *again);  // an `AzaWatch`'s `changed`

// A token of `parent`'s that's cancelled by itself after so long.
AzaCancel *stream_timed(StreamCore *core, AzaCancel *parent, uint32_t ms);

// ---- what's on screen (feeds.c) ----------------------------------------------------------------------------

typedef struct StreamFeeds StreamFeeds;
StreamFeeds *stream_feeds_new(StreamCore *core);
void stream_feeds_begin(StreamFeeds *feeds);  // the library is open: waits until the first screens are read
void stream_feeds_warm(StreamFeeds *feeds);   // and gets ready what's likely opened next
void stream_feeds_stop(StreamFeeds *feeds);   // after the pool is closed
void stream_feeds_free(StreamFeeds *feeds);

typedef enum {
  STREAM_FEEDS_ALL,      // a service was switched
  STREAM_FEEDS_COMING,   // pages with songs on their way
  STREAM_FEEDS_YOURS,    // pages of your own playlists
} StreamFeedsMoved;
void stream_feeds_moved(StreamCore *core, StreamFeedsMoved which);
uint64_t stream_lists_generation(const StreamFeeds *feeds);
uint64_t stream_home_generation(const StreamFeeds *feeds);
void stream_lists_moved(StreamCore *core);  // a search is another

// Shows it before it's written. `written` once it is, or won't be: then the library is right again.
typedef enum { STREAM_SHOW_PIN, STREAM_SHOW_SAVED, STREAM_SHOW_NAME } StreamShowing;
uint64_t stream_show(StreamCore *core, StreamShowing what, StreamId id, bool on, const StreamItem *item, const char *name);
void stream_shown(StreamCore *core, uint64_t showing);
const StreamHome *stream_home_held(StreamCore *core);

// ---- settings, and what your devices share (shared.c) --------------------------------------------------------

typedef struct StreamShared StreamShared;
StreamShared *stream_shared_new(StreamCore *core);
void stream_shared_free(StreamShared *shared);
void stream_shared_begin(StreamCore *core);  // the library is open: takes the settings up
void stream_shared_watch(StreamCore *core);  // follows what other devices change
void stream_shared_unwatch(StreamCore *core);
uint32_t stream_off(StreamCore *core);  // services turned off, bits: 1 << StreamSource
static inline bool stream_is_on(StreamCore *core, StreamSource source) { return !(stream_off(core) >> source & 1); }
bool stream_switch_normalization(StreamCore *core);
bool stream_switch_autoplay(StreamCore *core);
bool stream_switch_mixing(StreamCore *core);
bool stream_switch_scrobbling(StreamCore *core);
// A setting as it is now, as JSON in the arena; none when it's at its default.
AzaStr stream_setting(StreamCore *core, AzaArena *arena, const char *key);
typedef struct {
  const char *key;
  AzaStr json;  // none: back to its default
} StreamSettingChange;
void stream_change_settings(StreamCore *core, const StreamSettingChange *changes, size_t count);  // shown at once, written behind

void stream_pin(StreamCore *core, const StreamItem *item);
void stream_unpin(StreamCore *core, StreamId id);
void stream_repin(StreamCore *core, const StreamMoves *moves);
void stream_add_play(StreamCore *core, const StreamTrack *track, int64_t began);
void stream_share_playing(StreamCore *core);
const char *stream_hash_now(StreamCore *core, AzaArena *arena, StreamId id);  // worked out if the scan hasn't got to it
void stream_publish_songs(StreamCore *core);  // writes a record for each file here that has none or another
void stream_withdraw(StreamCore *core, const StreamTexts *hashes);
void stream_follow(StreamCore *core, const char *identity, AzaLog log);
void stream_unfollow(StreamCore *core);
bool stream_is_following(StreamCore *core);
void stream_files_moved(StreamCore *core);  // how your files stand is to be read again
void stream_set_to_give(StreamCore *core, uint32_t files, uint64_t bytes);
void stream_send_soon(StreamCore *core);
const AzaPlace *stream_files_place(const StreamCore *core);
const AzaPlace *stream_preferences_place(const StreamCore *core);
const AzaPlace *stream_folders_place(const StreamCore *core);
void stream_folders_moved(StreamCore *core);

// ---- the music folders (scan.c) -------------------------------------------------------------------------------

typedef struct StreamScan StreamScan;
StreamScan *stream_scan_new(StreamCore *core);
void stream_scan_free(StreamScan *scan);  // waits for it
void stream_rescan(StreamCore *core);
typedef struct {
  bool running;
  uint32_t done;
  uint32_t total;
} StreamScanned;
StreamScanned stream_scanned(const StreamCore *core);
void stream_music_folders(StreamCore *core, AzaArena *arena, StreamTexts *folders);

typedef struct {
  const char *path;
  const char *rel;
  int64_t mtime;
  int64_t size;
} StreamNewFile;
typedef AZA_LIST(StreamNewFile) StreamNewFiles;
typedef struct {
  const char *path;
  int64_t mtime;
  int64_t size;
} StreamKnownFile;
// The files that are new or changed since `known`, which is in order of path, and the paths that are gone. A folder
// that isn't there says nothing about its files: they stay. `skip`: the downloads folder.
void stream_look(AzaArena *arena, const StreamTexts *roots, const char *skip, const StreamKnownFile *known, size_t count, StreamNewFiles *new, StreamTexts *gone, AzaCancel *cancel);

// ---- songs as files (files.c) -----------------------------------------------------------------------------------

typedef struct StreamKeeping StreamKeeping;
enum { STREAM_PIECE = 1 << 22 };       // what your account's node hands out at once
#define STREAM_CACHE ((uint64_t)1 << 31)  // songs streamed and not downloaded are kept up to this much
StreamKeeping *stream_keeping_new(StreamCore *core, const char *downloads, const char *cache);
void stream_keeping_free(StreamKeeping *keeping);  // once the pool is closed
char *stream_downloads_folder(StreamCore *core);  // from malloc
char *stream_kept_path(StreamCore *core, const char *name);  // a download's file while it's there: from malloc, or NULL
bool stream_keep_file(StreamCore *core, const char *file, const char *rel, AzaBuf *name, AzaError *error);  // moves it among the downloads
void stream_drop_kept(StreamCore *core, const char *name);
void stream_move_downloads(StreamCore *core, const char *to);
void stream_finish_moving(StreamCore *core);  // what was begun before the app was gone
// One of your files from another device: what was streamed before, or as it arrives.
StreamBytes *stream_open_arriving(StreamCore *core, const char *hash, const char *rel, uint64_t size, AzaCancel *cancel, AzaError *error);
void stream_prepare_arriving(StreamCore *core, const char *hash, const char *rel, uint64_t size);
// The whole file, for good.
bool stream_take_file(StreamCore *core, const char *hash, const char *rel, uint64_t size, void (*progress)(void *context, float part), void *context, AzaBuf *path,
                      AzaCancel *cancel, AzaError *error);
StreamBytes *stream_open_used(const char *path, AzaError *error);
void stream_trim(const char *folder, uint64_t most);
bool stream_hash_file(const char *path, char hash[65]);
void stream_set_old_node(StreamCore *core, StreamOldNode *node);  // takes it over; NULL: none
StreamOldNode *stream_old_node_held(StreamCore *core);
void stream_bring_over(StreamCore *core, AzaCancel *cancel);  // what only the node of before has

// ---- downloads (downloads.c) --------------------------------------------------------------------------------------

typedef struct StreamQueueing StreamQueueing;
StreamQueueing *stream_queueing_new(StreamCore *core);
void stream_queueing_free(StreamQueueing *queueing);
void stream_resume_downloads(StreamCore *core);
void stream_downloads_go_on(StreamCore *core);  // a new session, or the app coming forward, ends a wait
StreamId stream_downloading(StreamCore *core);  // the one on its way, or 0
uint64_t stream_downloads_generation(const StreamQueueing *queueing);

// ---- accounts (account.c, accounts.c) -------------------------------------------------------------------------------

typedef struct StreamLinks StreamLinks;
StreamLinks *stream_links_new(void);
void stream_links_free(StreamLinks *links);
StreamWeb *stream_web_held(StreamCore *core);          // for the caller to drop, or NULL
StreamSession *stream_session_held(StreamCore *core);  // the same
StreamWeb *stream_web_needed(StreamCore *core, AzaError *error);
bool stream_has_login(StreamCore *core);  // for playback
void stream_let_session_go(StreamCore *core);
void stream_reconnect(StreamCore *core);
bool stream_is_reconnecting(StreamCore *core);
void stream_restore_accounts(StreamCore *core);
void stream_accounts_take(StreamCore *core);  // the settings are others
const AzaPlace *stream_account_place(const StreamCore *core);
bool stream_lastfm_held(StreamCore *core, AzaArena *arena, StreamLastFm *lastfm);  // the key, where there is one
void stream_send_scrobbles(StreamCore *core);
void stream_scrobble_all(StreamCore *core);

void stream_library_place(const char *data, AzaBuf *database, AzaBuf *files);  // the library in use
void stream_begin_library(const char *data, StreamLibrary *lib);
bool stream_is_for(StreamCore *core, const char *identity, bool *its, AzaError *error);
void stream_put_away(StreamCore *core);
void stream_bring_back(StreamCore *core);

// ---- the services' side (pages.c, playlists.c) ----------------------------------------------------------------------

bool stream_fetch_library(StreamCore *core, bool force, AzaCancel *cancel, AzaError *error);
bool stream_fetch_page(StreamCore *core, StreamId id, AzaCancel *cancel, AzaError *error);
bool stream_fetch_cloud_library(StreamCore *core, AzaCancel *cancel, AzaError *error);
const char *stream_plain(AzaArena *arena, const char *s);  // without tags and entities
void stream_add_thousands(AzaBuf *buf, uint64_t n);        // "1,234,567"

typedef struct StreamCopying StreamCopying;
StreamCopying *stream_copying_new(void);
void stream_copying_free(StreamCopying *copying);
void stream_sync_playlists(StreamCore *core, AzaCancel *cancel);
void stream_db_copies(StreamCore *core, AzaDb *db, AzaArena *arena, StreamId playlist, StreamPage *page, AzaWatch *watch);
void stream_db_copy_ids(AzaDb *db, StreamIds *ids);  // the services' playlists that are copies of yours
bool stream_elsewhere(StreamCore *core, AzaArena *arena, const StreamTrack *track, StreamTrack *other, AzaCancel *cancel);

// The songs of a list as it's shown, held. One that isn't here yet is fetched first by `stream_songs_or_fetch`.
void stream_all_songs(StreamCore *core, const StreamList *list, const StreamOrder *order, StreamTrackList *songs, StreamIds *keys);
bool stream_songs_or_fetch(StreamCore *core, const StreamList *list, StreamTrackList *songs, AzaCancel *cancel, AzaError *error);
StreamList stream_put_list(AzaArena *arena, StreamList list);
StreamOrder stream_put_order(AzaArena *arena, StreamOrder order);
const StreamItem *stream_put_item_of(AzaArena *arena, const StreamItem *item);

// ---- search (search.c) ----------------------------------------------------------------------------------------------------

typedef struct StreamSearching StreamSearching;
StreamSearching *stream_searching_new(void);
void stream_searching_free(StreamSearching *searching);
void stream_watch_picked(StreamCore *core);
void stream_begin_held(StreamCore *core);  // behind the first screens

// ---- lyrics (lyrics.c) and what the app before left (before.c) ---------------------------------------------------------

typedef struct StreamSinging StreamSinging;
StreamSinging *stream_singing_new(void);
void stream_singing_free(StreamSinging *singing);
uint64_t stream_lyrics_generation(const StreamSinging *singing);
void stream_alike(StreamCore *core, const StreamLast *last, bool all, StreamIds *out);  // what goes with those songs, from what is here (alike.c)
struct Verses *stream_verses(StreamCore *core);  // the words of all songs that are known
void stream_lyrics_ahead(StreamCore *core);
#define SCAN_VERSION "7"  // raised when what's read from a file changes, so that every file is read again
void stream_covers_ahead(StreamCore *core);  // for songs that have none (covers.c)
void stream_look_for_lyrics(StreamCore *core, const StreamTrack *track);
void stream_lyrics_go_on(StreamCore *core);  // the network may be back

bool stream_bring_in(StreamCore *core, AzaError *error);
void stream_adopt_old_files(StreamCore *core);
void stream_date_old_playlists(StreamCore *core);

// ---- songs seen whole (shape.c) ---------------------------------------------------------------------------------------

typedef struct StreamShapes StreamShapes;
StreamShapes *stream_shapes_new(void);
void stream_shapes_free(StreamShapes *shapes);
uint64_t stream_shapes_generation(const StreamShapes *shapes);
bool stream_open_song(StreamCore *core, const StreamTrack *track, StreamOpened *opened, AzaCancel *cancel, AzaError *error);
bool stream_song_is_here(StreamCore *core, const StreamTrack *track);  // all of it, on this device

// ---- all of it --------------------------------------------------------------------------------------------------------

struct StreamCore {
  // From `stream_open` on, and never changed.
  AzaArena strings;
  StreamConfig config;
  StreamListener listener;
  StreamConnect connect;
  AzaHttp *http;
  AzaPool *pool;
  AzaPool *readers;
  AzaCancel *life;  // everything's token comes from it
  StreamDelivery *delivery;
  StreamFeeds *feeds;
  StreamShared *shared;
  StreamLinks *links;
  StreamQueueing *queueing;
  StreamCopying *copying;
  StreamSinging *singing;
  StreamShapes *shapes;
  StreamSearching *searching;
  StreamScan *scan;
  AzaPlace picked;
  StreamKept kept;  // what SoundCloud's side has to keep

  // From when the library is open, before anything asked for runs, and never changed.
  StreamLibrary *lib;
  StreamKeeping *keeping;
  StreamCloud *cloud;
  _Atomic(StreamPlaying *) playing;  // the player, once there is one
  char device[17];
  int place;  // the file where it is in the queue, and in the song
  char *lyrics;

  // What the audio device said before there was a player.
  _Atomic uint32_t device_rate;
  _Atomic uint32_t device_latency;
  _Atomic uint32_t volume;  // of 65,536, and one more; 0: nothing was said
  _Atomic bool watched;

  _Atomic uint32_t lastfm_turn;  // another once its page is closed, or opened again
  _Atomic bool on_battery;
  _Atomic bool metered;  // the network costs money or is meant to be spared
  _Atomic bool covering;  // covers are being looked for
  _Atomic bool ahead;    // pages are being fetched before they're opened
  _Atomic uint64_t autoplay_after;  // the entry autoplay last looked for others after
  _Atomic uint64_t refreshed;  // when the services were last asked for the library, in ticks
  AzaWatch *picked_watch;
  StreamHeld *held;       // what's in your lists, to be searched
  AzaWatch *held_watch;
  bool held_built;        // for `held_again` alone
  StreamAgain held_again;
  StreamAgain picked_again;
  StreamAgain scrobbles_again;
};

// `connect` makes Spotify's streaming sessions: the tests have their own.
StreamCore *stream_open_with(const StreamConfig *config, const StreamListener *listener, StreamConnect connect, StreamDone done, void *context);
const char *stream_instead(const StreamCore *core, const char *name);  // a stand-in's address, or NULL
static inline const char *stream_device_name(const StreamCore *core) { return core->config.phone ? "iPhone" : "Mac"; }
