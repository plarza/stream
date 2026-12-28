// Stream without its screens: the player, the library, search, the services, playlists, downloads,
// lyrics and what your devices share. This is all an app sees of it.
//
// How it is used:
//
//   - Nothing here waits. Every function returns in well under 0.1 ms and may be called from any
//     thread, each frame, by several at the same time. (But `stream_deliver` and `stream_close`: see
//     there. `stream_render` is for the audio device's thread.)
//   - What there is to show comes as snapshots: plain structs that never change. A function whose
//     comment says "a snapshot" gives you one you hold, until `stream_release`. Every pointer inside
//     lives as long as the snapshot does.
//   - "Has it changed?" is one atomic load: compare a generation with the one you last drew.
//   - What takes time is asked for and answers later: `done` is called from `stream_deliver`, on the
//     thread that calls that, once. So are the listener's callbacks. No locks are held meanwhile:
//     anything here may be called from them.
//   - Strings are UTF-8 and end in 0. One that may be missing says so, and is NULL then.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if __has_feature(assume_nonnull)
_Pragma("clang assume_nonnull begin")
#endif

typedef struct StreamCore StreamCore;

// ---- ids -------------------------------------------------------------------------------------------

// Anything with a name of its own: a song, an album, a row's key. The same text has the same number for
// as long as the process runs, so ids compare as integers. They aren't the same the next time: keep the
// text. 0 is none.
typedef uint64_t StreamId;

// `spotify:album:…`, `soundcloud:track:…`, `local:track:42`, `stream:playlist:…`. NULL or "" is 0.
StreamId stream_id(const char *_Nullable text);
// Its text, good for as long as the process runs. "" for 0.
const char *stream_text(StreamId id);

// ---- snapshots -------------------------------------------------------------------------------------

// Any snapshot from here. NULL is fine for both. `stream_keep` answers what it was given.
const void *_Nullable stream_keep(const void *_Nullable snapshot);
void stream_release(const void *_Nullable snapshot);

// ---- what things are ------------------------------------------------------------------------------

typedef enum : uint8_t { STREAM_TRACK, STREAM_ALBUM, STREAM_ARTIST, STREAM_PLAYLIST, STREAM_SHOW } StreamKind;

// Where something comes from. Also the service it is of: `STREAM_LOCAL` is your own files.
typedef enum : uint8_t { STREAM_LOCAL, STREAM_SPOTIFY, STREAM_SOUNDCLOUD, STREAM_SOURCES } StreamSource;

// Told from its text.
StreamKind stream_kind_of(StreamId id);
StreamSource stream_source_of(StreamId id);

// Anything a shelf can hold: a song, album, artist, playlist or podcast.
typedef struct {
  StreamId id;
  StreamKind kind;
  StreamSource source;
  bool downloaded;  // kept on this device to play offline
  const char *title;
  const char *subtitle;
  const char *_Nullable art;  // a web address, or the name of a file in `StreamFolders.covers`
} StreamItem;

typedef struct {
  StreamId id;
  const char *name;
} StreamCredit;

typedef struct {
  StreamId id;
  StreamSource source;
  bool downloaded;
  bool remote;  // one of your files that is on another of your devices, not this one
  uint16_t track_number;
  uint16_t disc_number;
  uint32_t duration_ms;
  const char *title;
  const char *artist;  // the credited artists' names, joined
  StreamId artist_id;  // 0: no page
  const StreamCredit *_Nullable artists;  // each credited artist with a page, in credit order
  uint32_t artist_count;
  const char *album;
  StreamId album_id;  // 0: no page
  const char *_Nullable art;
  const char *quality;  // "FLAC 24/96", "OGG 320"; "" where it isn't known
} StreamTrack;

bool stream_is_episode(const StreamTrack *track);
// The song as a tile. It points into the song, and lives as long.
StreamItem stream_item_of(const StreamTrack *track);

// ---- opening --------------------------------------------------------------------------------------

typedef struct {
  const char *name;   // `spotify-accounts`, `spotify`, `spotify-ap`, `soundcloud`, `soundcloud-api`,
                      // `lyrics`, `lastfm`, `old-node`
  const char *address;
} StreamInstead;

typedef struct {
  const char *data;   // Application Support/network.aza.stream
  const char *cache;  // Caches/network.aza.stream
  const char *_Nullable downloads;  // where downloads go until another folder is chosen; none: in `data`
  const char *_Nullable old_music;  // iPhone: where the Mac's files were put before there was a node
  bool phone;
  const StreamInstead *_Nullable instead;  // for tests: stand-ins for services
  uint32_t instead_count;
} StreamConfig;

typedef enum : uint8_t {
  STREAM_OK,
  STREAM_FAILED,         // `message` says why, in words for people
  STREAM_NOT_SIGNED_IN,  // to Spotify
  STREAM_NOT_FOUND,
  STREAM_OTHER_ACCOUNT,  // signed in with another account than this library's: close, and open again
} StreamError;

// What came of something. Good until `done` returns; keep `item` and `track` by copying what you need.
typedef struct {
  StreamError error;
  const char *message;  // "" when it went well
  const StreamItem *_Nullable item;    // a playlist made or imported; a thing looked up
  const StreamTrack *_Nullable track;  // a song looked up
  const char *_Nullable text;          // a file's path; what was undone
} StreamAnswer;

typedef void (*StreamDone)(void *_Nullable context, const StreamAnswer *answer);

// Something asked for. 0 is none.
typedef uint64_t StreamTicket;

// It stops as soon as it can, and its `done` is never called.
void stream_cancel(StreamCore *core, StreamTicket ticket);

// `context` comes first in each. Any may be NULL.
typedef struct {
  void *_Nullable context;

  // On one of the core's own threads, whenever there is something for `stream_deliver`: have the main
  // thread call it, or draw a frame that does. Not called again until it was.
  void (*_Nullable wake)(void *_Nullable context);

  // On one of the core's own threads: the Keychain. `secret` answers a string from malloc, or NULL.
  char *_Nullable (*_Nullable secret)(void *_Nullable context, const char *key);
  void (*_Nullable set_secret)(void *_Nullable context, const char *key, const char *_Nullable value);

  // From `stream_deliver`.
  void (*_Nullable changed)(void *_Nullable context, uint32_t topics);  // bits: 1 << StreamTopic
  void (*_Nullable message)(void *_Nullable context, const char *text);  // to say, in words for people
  void (*_Nullable open_url)(void *_Nullable context, const char *url);  // show a sign-in page
  // The account turned this device away for good: it was signed out from the aza app.
  void (*_Nullable signed_out)(void *_Nullable context);
} StreamListener;

// Answers at once; the library opens behind it, and `done` says when, or why it couldn't. Until then every
// snapshot is NULL, and what is asked for waits its turn. `done` comes once the first screens' snapshots
// are there. The strings are copied.
StreamCore *stream_open(const StreamConfig *config, const StreamListener *listener, StreamDone _Nullable done, void *_Nullable context);
// After the app has shown itself: accounts, folders, downloads and sync go to work.
void stream_start(StreamCore *core);
// Stops everything and frees it, behind the caller. The audio device must have stopped, everything opened
// from it must be closed, and nothing here may be called with it again. Snapshots stay good until released.
// `closed` is called on one of its threads once the library's files are let go of.
void stream_close(StreamCore *core, void (*_Nullable closed)(void *_Nullable context), void *_Nullable context);

// Calls what waits: `done`s and the listener. Always from the same thread. Cheap when there is nothing.
void stream_deliver(StreamCore *core);

// ---- has it changed? ------------------------------------------------------------------------------

typedef enum : uint8_t {
  STREAM_PLAYER,
  STREAM_QUEUE,
  STREAM_HOME,
  STREAM_DOWNLOADS,
  STREAM_FILES,
  STREAM_ACCOUNT,
  STREAM_PREFERENCES,
  STREAM_FOLDERS,
  STREAM_PICKED,
  STREAM_LYRICS,
  STREAM_SHAPES,
  STREAM_LISTS,  // any list, shelf, page, history or search now open
  STREAM_TOPICS,
} StreamTopic;

// Goes up whenever the topic's snapshot is another. Starts at 0, before there is one.
uint64_t stream_generation(const StreamCore *core, StreamTopic topic);

// ---- playing --------------------------------------------------------------------------------------

typedef enum : uint8_t { STREAM_STOPPED, STREAM_PLAYING, STREAM_PAUSED } StreamStatus;

typedef struct {
  StreamStatus status;
  bool waiting;  // playing, but there is nothing to hear yet: the song is on its way
  bool shuffle;
  bool repeat;   // this song, for good
  const StreamTrack *_Nullable track;
  const StreamTrack *_Nullable before;  // the songs a swipe goes to
  const StreamTrack *_Nullable after;
  uint32_t position_ms;  // where the song was at `at_ms`, Unix milliseconds; `stream_position_ms` is now
  int64_t at_ms;
  const char *_Nullable context_title;  // what it plays from
  StreamId context_id;
  int64_t sleeps_at;   // Unix milliseconds; 0: it doesn't, STREAM_AFTER_SONG: once this one is over
} StreamPlayer;
enum { STREAM_AFTER_SONG = 1 };

// A snapshot; never NULL once open. What the functions below do is in the next one at once.
const StreamPlayer *_Nullable stream_player(const StreamCore *core);
uint32_t stream_position_ms(const StreamCore *core);

void stream_toggle(StreamCore *core);
void stream_pause(StreamCore *core);
void stream_resume(StreamCore *core);
void stream_next(StreamCore *core);
void stream_previous(StreamCore *core);  // the song's start, or the one before if it's there already
void stream_back(StreamCore *core);      // the one before, wherever this one is
void stream_seek(StreamCore *core, uint32_t ms);
// The song playing, in the hand: moved through along its line, or turned as a record. What is under the hand is heard as it moves, if all of
// the song is on this device; nobody else is told of it. `stream_move`, in every frame until it is let go of, answers where in the song what is heard is.
typedef enum : uint8_t { STREAM_BY_LINE, STREAM_BY_RECORD } StreamGrip;
void stream_take(StreamCore *core, StreamGrip how);
uint32_t stream_move(StreamCore *core, uint32_t ms);
void stream_let_go(StreamCore *core, bool there, uint32_t ms);  // it goes on from there, without a gap; or from where it was
void stream_set_shuffle(StreamCore *core, bool on);
void stream_set_repeat(StreamCore *core, bool on);

typedef struct {
  uint64_t key;  // stable while it's in the queue
  const StreamTrack *track;
} StreamQueued;

typedef struct {
  const StreamQueued *_Nullable up_next;  // added with Play Next and Play Later
  uint32_t up_next_count;
  const StreamQueued *_Nullable context;  // the rest of the album or playlist, the next 512 of it
  uint32_t context_count;
  const StreamQueued *_Nullable autoplay;  // what autoplay added
  uint32_t autoplay_count;
  const char *_Nullable context_title;
} StreamQueue;

// A snapshot.
const StreamQueue *_Nullable stream_queue(const StreamCore *core);
void stream_queue_remove(StreamCore *core, const uint64_t *keys, uint32_t count);
void stream_queue_move(StreamCore *core, uint64_t key, uint64_t before);  // before 0: to the end
// Pauses in so many milliseconds; STREAM_AFTER_SONG: once the song playing is over; 0: not after all.
void stream_sleep_in(StreamCore *core, uint32_t ms);
void stream_queue_clear(StreamCore *core);  // the songs added
void stream_queue_jump(StreamCore *core, uint64_t key);

// ---- lists of songs -------------------------------------------------------------------------------

typedef enum : uint8_t {
  STREAM_UPLOADS,     // your own files, here or on your other devices
  STREAM_DOWNLOADED,  // kept on this device
  STREAM_SONGS_OF,    // an album's, playlist's, artist's or podcast's: `of`
  STREAM_THESE,       // `ids`, in this order
} StreamListKind;

typedef struct {
  StreamListKind kind;
  StreamId of;
  const StreamId *_Nullable ids;  // copied
  uint32_t count;
} StreamList;

static inline StreamList stream_songs_of(StreamId id) {
  return (StreamList){.kind = STREAM_SONGS_OF, .of = id};
}

static inline StreamList stream_these(const StreamId *ids, uint32_t count) {
  return (StreamList){.kind = STREAM_THESE, .ids = ids, .count = count};
}

typedef enum : uint8_t { STREAM_OWN_ORDER, STREAM_BY_TITLE, STREAM_BY_ARTIST, STREAM_BY_ALBUM, STREAM_BY_LENGTH } StreamSort;

typedef struct {
  StreamSort sort;
  bool reversed;
  const char *_Nullable find;  // only songs with these words in their title, artist or album
} StreamOrder;

typedef struct {
  StreamId key;  // tells the row from others: a song can be there twice
  const StreamTrack *track;
} StreamRow;

typedef struct {
  uint32_t count;
  const StreamRow *_Nullable rows;  // all of them, however many
} StreamRows;

// A list that is kept as the library is, until it's closed.
typedef struct StreamSongs StreamSongs;
StreamSongs *stream_songs_open(StreamCore *core, StreamList list, StreamOrder order);
// Another order or other words. What was there stays until the new rows are.
void stream_songs_reorder(StreamSongs *songs, StreamOrder order);
uint64_t stream_songs_generation(const StreamSongs *songs);
// A snapshot. NULL until it was first read: at once for what Home and Library show and what was opened
// lately, a few milliseconds for the rest.
const StreamRows *_Nullable stream_songs(const StreamSongs *songs);
void stream_songs_close(StreamSongs *_Nullable songs);

// ---- shelves of covers ----------------------------------------------------------------------------

typedef enum : uint8_t {
  STREAM_PLAYLISTS,         // yours first, newest first, then Spotify's and SoundCloud's
  STREAM_ARTISTS,           // those you follow
  STREAM_ALBUMS,            // those you saved
  STREAM_UPLOADED_ALBUMS,   // what your own files make up
  STREAM_UPLOADED_ARTISTS,
  STREAM_PODCASTS,
  STREAM_SHELVES,
} StreamShelfKind;

typedef struct {
  uint32_t count;
  const StreamItem *_Nullable items;
} StreamItems;

typedef struct StreamShelf StreamShelf;
StreamShelf *stream_shelf_open(StreamCore *core, StreamShelfKind kind, const char *_Nullable find);
void stream_shelf_find(StreamShelf *shelf, const char *_Nullable find);
uint64_t stream_shelf_generation(const StreamShelf *shelf);
// A snapshot, as `stream_songs`.
const StreamItems *_Nullable stream_shelf(const StreamShelf *shelf);
void stream_shelf_close(StreamShelf *_Nullable shelf);

// ---- history --------------------------------------------------------------------------------------

typedef struct {
  StreamId key;
  const StreamTrack *track;
  int64_t played_at;  // Unix seconds the song started
  const char *device;  // "iPhone", "Mac"
  bool playable;  // false for a file that is on none of your devices any more
} StreamPlay;

typedef struct {
  char day[12];    // "2026-12-25", by this device's clock
  uint32_t first;  // its newest play's place in `plays`
  uint32_t plays;
} StreamDay;

typedef struct {
  uint32_t count;
  const StreamPlay *_Nullable plays;  // on every device, newest first
  uint32_t day_count;
  const StreamDay *_Nullable days;
} StreamHistory;

typedef struct StreamHistoryFeed StreamHistoryFeed;
StreamHistoryFeed *stream_history_open(StreamCore *core);
uint64_t stream_history_generation(const StreamHistoryFeed *history);
const StreamHistory *_Nullable stream_history(const StreamHistoryFeed *history);  // a snapshot
void stream_history_close(StreamHistoryFeed *_Nullable history);

// ---- home -----------------------------------------------------------------------------------------

typedef struct {
  StreamItems pins;
  StreamItems recents;  // opened or played from, newest first
  StreamItems artists;  // played lately on any device, newest first
  StreamItems albums;
  StreamItems songs;
  StreamItems fresh;  // of the last weeks, by artists you follow, that you haven't opened: newest first, with the artist's name as subtitle
} StreamHome;

const StreamHome *_Nullable stream_home(const StreamCore *core);  // a snapshot
void stream_set_pinned(StreamCore *core, const StreamItem *item, bool pinned);
bool stream_is_pinned(const StreamCore *core, StreamId id);

// ---- pages ----------------------------------------------------------------------------------------

typedef enum : uint8_t { STREAM_RELEASE_ALBUM, STREAM_RELEASE_SINGLE, STREAM_RELEASE_EP, STREAM_RELEASE_COMPILATION } StreamReleaseKind;

typedef struct {
  StreamItem item;  // its subtitle is "2019 · EP"
  StreamReleaseKind kind;
  const char *date;  // "2019-05-17", or as much of it as is known
} StreamRelease;

typedef struct {
  const char *city;
  const char *country;
  uint64_t listeners;
} StreamCity;

typedef struct {
  const char *_Nullable biography;
  const char *_Nullable header;  // the wide photo across the top
  uint64_t monthly_listeners;
  uint64_t followers;
  uint32_t world_rank;  // 0: none
  const StreamCity *_Nullable cities;
  uint32_t city_count;
} StreamArtist;

typedef struct {
  const StreamTrack *track;
  const char *released;  // "2026-11-03", or just a year or month
  const char *description;
  uint32_t resume_ms;  // where it was left off; 0 if never started
  bool played;
} StreamEpisode;

// One of your playlists' copies on another service.
typedef struct {
  StreamSource service;
  bool on;
  bool syncing;
  StreamId id;  // the copy there, once it's made
  uint32_t found;  // songs found there, of `total`
  uint32_t total;
  const char *_Nullable problem;  // why the last sync failed
} StreamCopy;

// The top of an album's, playlist's, artist's or podcast's page. Its songs are `stream_songs_of(id)`.
typedef struct {
  StreamItem item;
  const char *detail;  // "2018 · 12 songs · 44 min"
  const char *_Nullable description;
  uint32_t songs;
  uint32_t can_download;
  uint32_t downloaded;
  uint32_t coming;   // waiting for their download or on their way
  StreamId current;  // the one on its way
  const char *_Nullable quality;  // what they all sound like, when it's the same
  StreamCredit by;   // who an album is by; id 0: no page
  bool saved;        // an album or podcast saved, an artist followed
  bool pinned;
  bool yours;        // a playlist of your own
  const StreamRelease *_Nullable releases;  // artists: newest first
  uint32_t release_count;
  const StreamArtist *_Nullable artist;     // artists on Spotify
  const StreamEpisode *_Nullable episodes;  // podcasts: newest first
  uint32_t episode_count;
  const StreamCopy *_Nullable copies;       // your own playlists: where else each is kept
  uint32_t copy_count;
} StreamPage;

typedef struct StreamPageFeed StreamPageFeed;
StreamPageFeed *stream_page_open(StreamCore *core, StreamId id);
uint64_t stream_page_generation(const StreamPageFeed *page);
const StreamPage *_Nullable stream_page(const StreamPageFeed *page);  // a snapshot; NULL while nothing is known
// Asks its service for it: call it as the page is shown. An error only matters while there is no page.
StreamTicket stream_page_refresh(StreamPageFeed *page, StreamDone _Nullable done, void *_Nullable context);
void stream_page_close(StreamPageFeed *_Nullable page);

// ---- search ---------------------------------------------------------------------------------------

typedef enum : uint8_t {
  STREAM_FIND_ALL,
  STREAM_FIND_SONGS,
  STREAM_FIND_ALBUMS,
  STREAM_FIND_ARTISTS,
  STREAM_FIND_PLAYLISTS,
  STREAM_FIND_PODCASTS,
  STREAM_FIND_LYRICS,  // by a line of them; on this device only
} StreamFilter;

// The line a song was found by.
typedef struct {
  const char *text;
  int64_t start_ms;  // -1: not timed
  uint8_t marks[8][2];  // what of it was looked for: from and to, in bytes
  uint32_t mark_count;
} StreamFoundLine;

typedef struct {
  StreamSource service;
  const char *message;
} StreamProblem;

typedef struct {
  uint64_t asked;  // which `stream_search_for` this answers
  bool finished;   // every service has answered; until then `items` is what is stored here
  StreamItems items;
  const StreamFoundLine *_Nullable const *_Nullable lines;  // one for each item, NULL where it was found by its name; or none at all
  const StreamProblem *_Nullable problems;  // services that couldn't answer
  uint32_t problem_count;
} StreamResults;

typedef struct StreamSearch StreamSearch;
StreamSearch *stream_search_open(StreamCore *core);
// Per keystroke: the library's answer first, then all services'. It stops the search before it, whose
// answers never come. Answers its number.
uint64_t stream_search_for(StreamSearch *search, const char *query, StreamFilter filter);
uint64_t stream_search_generation(const StreamSearch *search);
const StreamResults *_Nullable stream_search(const StreamSearch *search);  // a snapshot
void stream_search_close(StreamSearch *_Nullable search);

const StreamItems *_Nullable stream_picked(const StreamCore *core);  // a snapshot: picked from results, newest first
void stream_pick(StreamCore *core, const StreamItem *item);
void stream_forget_picked(StreamCore *core, StreamId id);  // 0: all

// ---- asking for something -------------------------------------------------------------------------
//
// Each of these answers `done`. Without one, what goes wrong comes to the listener as a `message`.

// Plays a list as it's shown, from the row with this key (0: from the start, or anywhere when shuffled).
// `from`: what it's a list of, for "Playing from" and Home.
StreamTicket stream_play(StreamCore *core, StreamList list, StreamOrder order, StreamId key, const StreamItem *_Nullable from, bool shuffle,
                         StreamDone _Nullable done, void *_Nullable context);
// Plays a tile: a song, or all of an album, playlist or artist; of a podcast, the newest episode not
// heard to its end.
StreamTicket stream_play_item(StreamCore *core, StreamId id, bool shuffle, StreamDone _Nullable done, void *_Nullable context);
// The mouse rests on it, or a finger is on it: its first bytes and its key are fetched, so that it plays at once.
void stream_expect(StreamCore *core, StreamId track);
StreamTicket stream_play_next(StreamCore *core, StreamList songs, StreamDone _Nullable done, void *_Nullable context);
StreamTicket stream_play_later(StreamCore *core, StreamList songs, StreamDone _Nullable done, void *_Nullable context);
// A Spotify song carried on from another device.
StreamTicket stream_hand_off(StreamCore *core, StreamId track, uint32_t ms, StreamId context_id, StreamDone _Nullable done, void *_Nullable context);

// Any one thing by its id: `item`, and `track` for a song.
StreamTicket stream_look_up(StreamCore *core, StreamId id, StreamDone done, void *_Nullable context);
// A song's file here, for Show in Finder: `text`.
StreamTicket stream_file_path(StreamCore *core, StreamId track, StreamDone done, void *_Nullable context);

StreamTicket stream_refresh_library(StreamCore *core, bool force, StreamDone _Nullable done, void *_Nullable context);
// Saves an album or podcast, or follows an artist.
StreamTicket stream_set_saved(StreamCore *core, StreamId id, bool saved, StreamDone _Nullable done, void *_Nullable context);

// ---- playlists ------------------------------------------------------------------------------------

// `copies`: the services to keep it on too, bits: 1 << StreamSource. The playlist is the answer's `item`.
StreamTicket stream_create_playlist(StreamCore *core, const char *name, uint32_t copies, const StreamList *_Nullable songs, StreamDone _Nullable done,
                                    void *_Nullable context);
StreamTicket stream_import_link(StreamCore *core, const char *link, uint32_t copies, StreamDone _Nullable done, void *_Nullable context);
StreamTicket stream_add_songs(StreamCore *core, StreamId playlist, StreamList songs, StreamDone _Nullable done, void *_Nullable context);
void stream_rename_playlist(StreamCore *core, StreamId playlist, const char *name);
void stream_delete_playlist(StreamCore *core, StreamId playlist);
// By the keys of their rows.
void stream_remove_songs(StreamCore *core, StreamId playlist, const StreamId *keys, uint32_t count);
// Takes the last of these edits back: songs added, removed or moved, a playlist deleted or renamed. The answer's `text`
// says what came of it.
StreamTicket stream_undo(StreamCore *core, StreamDone _Nullable done, void *_Nullable context);
void stream_move_song(StreamCore *core, StreamId playlist, StreamId key, StreamId before);  // before 0: to the end
// Keeps it on a service too, or stops; the copy there stays, as yours.
void stream_set_copy_on(StreamCore *core, StreamId playlist, StreamSource service, bool on);

// ---- downloads and files --------------------------------------------------------------------------

StreamTicket stream_download(StreamCore *core, StreamList songs, StreamDone _Nullable done, void *_Nullable context);
void stream_remove_download(StreamCore *core, StreamList songs);
void stream_stop_download(StreamCore *core, StreamList songs);  // those of them that are still to come; what is here stays
void stream_stop_downloads(StreamCore *core);

typedef struct {
  StreamId current;  // downloading now
  float progress;    // how much of it is here, 0 to 1
  const StreamId *_Nullable queued;  // waiting their turn, in order
  uint32_t queued_count;
  uint32_t done;  // songs this run has finished, of `total`; both 0 once the queue is empty
  uint32_t total;
  uint32_t seconds_left;  // for the run; 0 until there's enough to go on
} StreamDownloads;

const StreamDownloads *_Nullable stream_downloads(const StreamCore *core);  // a snapshot
// Of one song, for its row: below 0 not in the queue, 0 waiting, above 0 how much of it is here. Not a
// search through the queue, however long.
float stream_download_of(const StreamCore *core, StreamId track);

// Your own files between your devices.
typedef struct {
  bool scanning;
  bool full;  // the account has no room: new files stay here, play here, and go once there is room
  uint32_t scanned;
  uint32_t to_scan;
  uint32_t to_send;
  uint64_t bytes_to_send;
  uint64_t used;  // your music in the account, in bytes
  uint32_t songs;  // from your other devices
  uint32_t downloaded;
  const char *_Nonnull const *_Nullable lost;  // files that went or changed before they were sent, by name
  uint32_t lost_count;
  const char *_Nullable problem;
} StreamFiles;

const StreamFiles *_Nullable stream_files(const StreamCore *core);  // a snapshot

typedef struct {
  const char *covers;
  const char *downloads;
  const char *_Nonnull const *_Nullable music;
  uint32_t music_count;
} StreamFolders;

const StreamFolders *_Nullable stream_folders(const StreamCore *core);  // a snapshot
void stream_set_music_folders(StreamCore *core, const char *_Nonnull const *_Nullable folders, uint32_t count);
void stream_scan(StreamCore *core);  // files changed in them
// Moves what's downloaded there, and keeps new downloads there.
void stream_set_downloads_folder(StreamCore *core, const char *folder);

// ---- accounts and settings ------------------------------------------------------------------------

typedef enum : uint8_t {
  STREAM_SIGN_IN_IDLE,
  STREAM_SIGN_IN_APPROVING,  // the browser sheet is up for approval `sign_in_step` of 2
  STREAM_SIGN_IN_CONNECTING,
  STREAM_SIGN_IN_FAILED,  // `sign_in_problem`; signing in again retries
} StreamSignIn;

typedef struct {
  bool spotify_web;       // signed in for the library and search
  bool spotify_playback;  // and for playback
  bool spotify_premium;   // it said so, or it plays, which only Premium can
  bool spotify_free;      // it said so. Neither: Spotify doesn't always tell
  bool lastfm_key;        // your own Last.fm key is there
  StreamSignIn sign_in;
  uint8_t sign_in_step;
  const char *_Nullable sign_in_problem;
  const char *_Nullable spotify_user;
  const char *_Nullable spotify_client_id;
  const char *_Nullable lastfm_user;
  const char *_Nullable soundcloud_user;
} StreamAccount;

const StreamAccount *_Nullable stream_account(const StreamCore *core);  // a snapshot

struct AzaClient;  // from aza.h, protocol/c
// Signed in with aza: keeps this device and the account the same. The core holds the client itself.
// STREAM_OTHER_ACCOUNT: this library is another account's.
StreamTicket stream_connect(StreamCore *core, struct AzaClient *client, StreamDone _Nullable done, void *_Nullable context);
// Signed out: this device keeps its own files, and stops following the account.
void stream_disconnect(StreamCore *core);
void stream_wake(StreamCore *core);  // the app came forward, or the network is back
void stream_set_on_battery(StreamCore *core, bool on);  // what nobody asked for yet is fetched in small helpings
void stream_set_metered(StreamCore *core, bool on);  // the network costs money or is to be spared
// The app is being left: sends what's waiting, for 8 seconds at most, and lets go of the library's files.
StreamTicket stream_leave(StreamCore *core, StreamDone _Nullable done, void *_Nullable context);

void stream_set_spotify_client(StreamCore *core, const char *id);
// Does the steps still missing, each shown in `StreamAccount.sign_in`.
StreamTicket stream_spotify_sign_in(StreamCore *core, StreamDone _Nullable done, void *_Nullable context);
void stream_spotify_cancel(StreamCore *core);  // called off: its `done` has STREAM_OK and no connection
void stream_spotify_sign_out(StreamCore *core);
StreamTicket stream_soundcloud_sign_in(StreamCore *core, const char *token, StreamDone _Nullable done, void *_Nullable context);
void stream_soundcloud_sign_out(StreamCore *core);
void stream_set_lastfm_key(StreamCore *core, const char *key, const char *secret);
// Opens Last.fm's approval page, and waits for it.
StreamTicket stream_lastfm_sign_in(StreamCore *core, StreamDone _Nullable done, void *_Nullable context);
void stream_lastfm_cancel(StreamCore *core);  // its page was closed
void stream_lastfm_sign_out(StreamCore *core);

typedef struct {
  const char *key;
  const char *json;
} StreamAppPreference;

// The switches in Settings, the same on every device.
typedef struct {
  bool normalization;
  bool autoplay;
  bool scrobbling;
  bool mixing;            // one song into the next, on the beat
  uint32_t services_off;  // bits: 1 << StreamSource
  const StreamAppPreference *_Nullable app;  // the app's own that follow you, each a JSON value
  uint32_t app_count;
} StreamPreferences;

const StreamPreferences *_Nullable stream_preferences(const StreamCore *core);  // a snapshot
// `app` is left as it is: that is `stream_set_app_preference`'s.
void stream_set_preferences(StreamCore *core, const StreamPreferences *preferences);
void stream_set_app_preference(StreamCore *core, const char *key, const char *_Nullable json);

// ---- lyrics ---------------------------------------------------------------------------------------

typedef enum : uint8_t { STREAM_UNSYNCED, STREAM_LINES, STREAM_WORDS } StreamLyricSync;
typedef enum : uint8_t { STREAM_LYRICS_LOOKING, STREAM_LYRICS_FOUND, STREAM_LYRICS_NONE } StreamLyricState;

typedef struct {
  uint32_t start_ms;
  const char *text;
} StreamLyricWord;

typedef struct {
  int64_t start_ms;  // -1: not timed
  const char *text;
  const StreamLyricWord *_Nullable words;  // none when only lines are timed
  uint32_t word_count;
} StreamLyricLine;

typedef struct {
  StreamLyricState state;
  StreamLyricSync sync;
  const StreamLyricLine *_Nullable lines;
  uint32_t line_count;
  const char *source;
} StreamLyrics;

// A snapshot. Looks for them the first time a song is asked about, then `STREAM_LYRICS` changes. The song
// playing and the one after it are looked for by themselves.
const StreamLyrics *_Nullable stream_lyrics(StreamCore *core, const StreamTrack *track);

// ---- a song seen whole ----------------------------------------------------------------------------

enum { STREAM_SHAPE = 1024 };
// How it goes from its start to its end, in so many steps: how loud, and what share of that is deep and what is high.
typedef struct {
  uint8_t loud[STREAM_SHAPE];
  uint8_t deep[STREAM_SHAPE];
  uint8_t high[STREAM_SHAPE];
} StreamShape;
// A snapshot; NULL until it is known, then `STREAM_SHAPES` changes. All of the song is listened to for it, once, in some hundredths of a
// second: that needs all of it on this device.
const StreamShape *_Nullable stream_shape(StreamCore *core, const StreamTrack *track);

// ---- the audio device -----------------------------------------------------------------------------

// Fills both channels and answers how many frames were real; the rest are silent. For the device's own
// thread: it never allocates, locks or waits.
uint32_t stream_render(StreamCore *core, float *left, float *right, uint32_t frames);
// The device's rate, and how long its sound takes to the ear.
void stream_set_device(StreamCore *core, uint32_t rate, uint32_t latency_ms);
void stream_set_volume(StreamCore *core, float volume);  // 0 to 1, for a device whose own volume isn't used

enum { STREAM_HEARD = 4096 };
// Keeps the last frames heard, while something on screen moves with them.
void stream_watch(StreamCore *core, bool on);
// The last frames heard as one channel, before the volume, oldest first.
void stream_heard(const StreamCore *core, float out[_Nonnull STREAM_HEARD]);
// Frames that were silent because a song hadn't come.
uint64_t stream_missed(const StreamCore *core);

#if __has_feature(assume_nonnull)
_Pragma("clang assume_nonnull end")
#endif

#ifdef __cplusplus
}
#endif
