#include "device.h"

#include <copyfile.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static AzaArena kept;  // what tests hold on to, for good
static pthread_mutex_t kept_lock = PTHREAD_MUTEX_INITIALIZER;

static const char *keep_text(const char *text) {
  pthread_mutex_lock(&kept_lock);
  const char *copy = aza_put_text(&kept, aza_str(text ? text : ""));
  pthread_mutex_unlock(&kept_lock);
  return copy;
}

static const char *keep_str(AzaStr text) {
  pthread_mutex_lock(&kept_lock);
  const char *copy = aza_put_text(&kept, text);
  pthread_mutex_unlock(&kept_lock);
  return copy;
}

// ---- Spotify's streaming --------------------------------------------------------------------------

typedef struct {
  StreamBytes bytes;
  StreamBytes *file;
  Line *line;
  bool breaks;
  uint64_t left;
} Breaking;

static ptrdiff_t breaking_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  Breaking *its = (Breaking *)bytes;
  if (its->breaks && length > its->left) length = (size_t)its->left;
  if (!length) {
    atomic_store(&its->line->breaks_after, 0);
    atomic_store(&its->line->live, false);
    aza_fail(error, AZA_NO_NETWORK, "lost the connection to Spotify");
    return -1;
  }
  ptrdiff_t got = its->file->read(its->file, out, length, error);
  if (its->breaks && got > 0) its->left -= (uint64_t)got;
  return got;
}

static bool breaking_seek(StreamBytes *bytes, uint64_t to) {
  return ((Breaking *)bytes)->file->seek(((Breaking *)bytes)->file, to);
}

static uint64_t breaking_length(StreamBytes *bytes) {
  return ((Breaking *)bytes)->file->length(((Breaking *)bytes)->file);
}

static void breaking_close(StreamBytes *bytes) {
  Breaking *its = (Breaking *)bytes;
  its->file->close(its->file);
  free(its);
}

static void line_hold(StreamSession *session) {
  atomic_fetch_add(&((Line *)session)->holds, 1);
}

static void line_drop(StreamSession *session) {
  atomic_fetch_sub(&((Line *)session)->holds, 1);
}

static bool line_is_live(StreamSession *session) {
  return atomic_load(&((Line *)session)->live);
}

static bool line_open(StreamSession *session, StreamId id, bool loudness, StreamOpened *opened, AzaCancel *cancel, AzaError *error) {
  (void)id;
  (void)loudness;
  (void)cancel;
  Line *line = (Line *)session;
  if (!line_is_live(session)) return aza_fail(error, AZA_NO_NETWORK, "lost the connection to Spotify");
  atomic_fetch_add(&line->opened, 1);
  Breaking *made = AZA_NEW(Breaking);
  uint64_t after = atomic_load(&line->breaks_after);
  *made = (Breaking){
      .bytes = {.read = breaking_read, .seek = breaking_seek, .length = breaking_length, .close = breaking_close},
      .file = stream_open_file(LINE_SOUND, error),
      .line = line,
      .breaks = after > 0,
      .left = after,
  };
  *opened = (StreamOpened){.bytes = &made->bytes, .extension = "ogg", .gain = stream_gain_none};
  return made->file != NULL;
}

static void line_prepare(StreamSession *session, StreamId id) {
  (void)session;
  (void)id;
}

static bool line_save(StreamSession *session, StreamId id, const char *to, void (*progress)(void *context, float part), void *context, float *db, float *peak, AzaCancel *cancel,
                      AzaError *error) {
  (void)id;
  (void)cancel;
  Line *line = (Line *)session;
  if (atomic_load(&line->refusals)) {
    atomic_fetch_sub(&line->refusals, 1);
    return aza_fail(error, AZA_REFUSED, "Spotify turned down the audio key");
  }
  if (copyfile(LINE_SOUND, to, NULL, COPYFILE_DATA) != 0) return aza_fail(error, AZA_FAILED, "it couldn't be copied");
  progress(context, 1);
  *db = -6;
  *peak = 0.9f;
  return true;
}

static const AzaJson *line_ask(StreamSession *session, AzaArena *arena, const StreamGraphQuery *query, AzaStr variables, AzaCancel *cancel, AzaError *error) {
  (void)variables;
  (void)cancel;
  Line *line = (Line *)session;
  if (strcmp(query->name, "queryArtistOverview") == 0 && line->overview) return aza_json_read(arena, aza_str(line->overview), error);
  aza_fail(error, AZA_FAILED, "no answer to %s", query->name);
  return NULL;
}

static const AzaJson *line_lyrics(StreamSession *session, AzaArena *arena, StreamId id, AzaCancel *cancel, AzaError *error) {
  (void)session;
  (void)arena;
  (void)id;
  (void)cancel;
  aza_fail(error, AZA_MISSING, "no lyrics");
  return NULL;
}

static StreamStreamed row(const char *id, const char *title) {
  return (StreamStreamed){.id = stream_id_format("spotify:track:%s", id), .title = title, .artist = "Neon Coast", .album = "", .duration_ms = 726};
}

static bool line_follow_on(StreamSession *session, AzaArena *arena, StreamId context, const StreamId *recent, size_t count, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  (void)context;
  (void)recent;
  (void)cancel;
  (void)error;
  Line *line = (Line *)session;
  CHECK(count > 0);
  songs->items = AZA_PUTS(arena, StreamStreamed, 4);
  pthread_mutex_lock(&line->lock);
  for (int i = 0; i < 4 && line->follow_on[i]; i++) songs->items[songs->count++] = row(aza_put_format(arena, "%c", line->follow_on[i][0] + 32).at, line->follow_on[i]);
  pthread_mutex_unlock(&line->lock);
  return true;
}

static bool line_show(StreamSession *session, AzaArena *arena, StreamId id, StreamShow *show, AzaCancel *cancel, AzaError *error) {
  (void)session;
  (void)arena;
  (void)id;
  (void)show;
  (void)cancel;
  return aza_fail(error, AZA_FAILED, "no shows");
}

static bool line_playlist(StreamSession *session, AzaArena *arena, StreamId id, const char **name, StreamStreamedList *songs, AzaCancel *cancel, AzaError *error) {
  (void)session;
  (void)id;
  (void)cancel;
  (void)error;
  *name = "Made for you";
  songs->items = AZA_PUTS(arena, StreamStreamed, 2);
  songs->items[songs->count++] = row("mix1", "First Mix");
  songs->items[songs->count++] = row("mix2", "Second Mix");
  return true;
}

static StreamRefusal line_connect(void *context, const StreamLogin *login, const char *device, StreamSession **session, AzaBuf *saved, AzaCancel *cancel, AzaError *error) {
  (void)device;
  (void)cancel;
  Line *line = context;
  if (atomic_load(&line->shut)) {
    aza_fail(error, AZA_NO_NETWORK, "no network");
    return STREAM_UNREACHABLE;
  }
  if (login->saved && strcmp(login->saved, "revoked") == 0) return STREAM_REFUSED_LOGIN;
  atomic_fetch_add(&line->logins, 1);
  atomic_store(&line->live, true);
  line_hold(&line->session);
  aza_add_text(saved, "kept");
  *session = &line->session;
  return STREAM_WELCOME;
}

static Line *line_new(void) {
  Line *line = AZA_NEW(Line);
  pthread_mutex_init(&line->lock, NULL);
  line->session = (StreamSession){
      .hold = line_hold,
      .drop = line_drop,
      .is_live = line_is_live,
      .open = line_open,
      .prepare = line_prepare,
      .save = line_save,
      .ask = line_ask,
      .lyrics = line_lyrics,
      .follow_on = line_follow_on,
      .show = line_show,
      .playlist = line_playlist,
  };
  return line;
}

// ---- what the core tells --------------------------------------------------------------------------

void set_secret(Device *d, const char *key, const char *value) {
  pthread_mutex_lock(&d->lock);
  size_t at = 0;
  while (at < 7 && d->secrets[at].key[0] && strcmp(d->secrets[at].key, key) != 0) at++;
  snprintf(d->secrets[at].key, sizeof d->secrets[at].key, "%s", key);
  free(d->secrets[at].value);
  d->secrets[at].value = aza_text(aza_str(value));
  pthread_mutex_unlock(&d->lock);
}

static char *secret(void *context, const char *key) {
  Device *d = context;
  char *value = NULL;
  pthread_mutex_lock(&d->lock);
  for (int i = 0; i < 8; i++) {
    if (strcmp(d->secrets[i].key, key) == 0) value = aza_text(aza_str(d->secrets[i].value));
  }
  pthread_mutex_unlock(&d->lock);
  return value;
}

bool has_secret(Device *d, const char *key) {
  char *value = secret(d, key);
  free(value);
  return value != NULL;
}

static void keep_secret(void *context, const char *key, const char *value) {
  set_secret(context, key, value);
}

static void message(void *context, const char *text) {
  Device *d = context;
  if (d->message_count < 16) snprintf(d->messages[d->message_count++], sizeof d->messages[0], "%s", text);
}

static void open_url(void *context, const char *url) {
  Device *d = context;
  snprintf(d->link, sizeof d->link, "%s", url);
}

const char *said(Device *d, size_t at) {
  pump(d);
  return at < d->message_count ? d->messages[at] : "";
}

void pump(Device *d) {
  stream_deliver(d->core);
}

static bool late(uint64_t since, uint32_t seconds) {
  return aza_ticks_ms() - since > seconds * 1000ull;
}

bool until(Device *d, uint32_t seconds, const char *what, bool (*so)(Device *d, void *context), void *context) {
  uint64_t since = aza_ticks_ms();
  for (;;) {
    pump(d);
    aza_checks++;
    if (so(d, context)) return true;
    if (late(since, seconds)) break;
    aza_sleep(NULL, 2);
  }
  aza_failures++;
  fprintf(stderr, "timed out after %u s waiting for %s\n", seconds, what);
  return false;
}

void got_it(void *context, const StreamAnswer *answer) {
  Got *got = context;
  got->error = answer->error;
  snprintf(got->message, sizeof got->message, "%s", answer->message);
  snprintf(got->text, sizeof got->text, "%s", answer->text ? answer->text : "");
  if (answer->item) {
    got->item = answer->item->id;
    snprintf(got->title, sizeof got->title, "%s", answer->item->title);
  }
  got->done = true;
}

void wait_for(Device *d, Got *got, const char *what) {
  uint64_t since = aza_ticks_ms();
  while (!got->done && !late(since, 32)) {
    pump(d);
    if (!got->done) aza_sleep(NULL, 1);
  }
  if (got->done) return;
  // Its answer would come to a stack that's gone.
  fprintf(stderr, "no answer to %s\n", what);
  exit(1);
}

// ---- a device -------------------------------------------------------------------------------------

static void open_core(Device *d) {
  static const char *const places[][2] = {{"spotify-accounts", "/spotify-accounts"}, {"spotify", "/spotify"}, {"soundcloud", "/sc-web"}, {"soundcloud-api", "/sc-api"},
                                          {"lyrics", "/lyrics"},                     {"lastfm", "/lastfm"},   {"old-node", "/node"},   {"deezer", "/deezer"},   {"itunes", "/itunes"}};
  StreamInstead instead[9];
  AzaArena arena = {0};
  // Without a stand-in nothing listens: what reaches for the network fails fast.
  for (int i = 0; i < 9; i++) instead[i] = (StreamInstead){places[i][0], aza_put_format(&arena, "%s%s", d->world ? d->world->url : "http://127.0.0.1:9", places[i][1]).at};
  if (d->old_node) instead[6].address = d->old_node;
  StreamConfig config = {
      .data = aza_put_format(&arena, "%s/data", d->dir).at,
      .cache = aza_put_format(&arena, "%s/cache", d->dir).at,
      .old_music = aza_put_format(&arena, "%s/Documents/Music", d->dir).at,
      .phone = d->phone,
      .instead = instead,
      .instead_count = 9,
  };
  StreamListener listener = {.context = d, .secret = secret, .set_secret = keep_secret, .message = message, .open_url = open_url};
  Got got = {0};
  d->core = stream_open_with(&config, &listener, (StreamConnect){.context = d->line, .connect = line_connect}, got_it, &got);
  aza_arena_free(&arena);
  wait_for(d, &got, "opening");
  CHECK_STR(aza_str(got.message), "");
}

Device *device_new(Setup setup) {
  Device *d = AZA_NEW(Device);
  pthread_mutex_init(&d->lock, NULL);
  snprintf(d->dir, sizeof d->dir, "/tmp/stream-core-XXXXXX");
  if (!mkdtemp(d->dir)) abort();
  d->world = setup.world;
  d->phone = setup.phone;
  d->line = line_new();
  if (setup.spotify) {
    set_secret(d, "spotify.web", "{\"access_token\":\"token\",\"refresh_token\":null,\"expires_at\":4000000000}");
    set_secret(d, "spotify.playback", "saved");
  }
  if (setup.before) setup.before(d);
  open_core(d);
  if (setup.spotify) stream_set_spotify_client(d->core, "fakeclientid");
  stream_start(d->core);
  return d;
}

static void closed(void *context) {
  *(_Atomic bool *)context = true;
}

static void close_core(Device *d) {
  _Atomic bool gone = false;
  uint64_t since = aza_ticks_ms();
  stream_close(d->core, closed, (void *)&gone);
  while (!gone) {
    aza_sleep(NULL, 1);
    if (!late(since, 32)) continue;
    fprintf(stderr, "it doesn't close\n");
    abort();
  }
  CHECK_INT(atomic_load(&d->line->holds), 0);
  d->core = NULL;
}

void device_again(Device *d) {
  GOT(d, stream_leave(d->core, got_it, &got));
  close_core(d);
  free(d->client);
  d->client = NULL;
  open_core(d);
  stream_start(d->core);
}

void device_free(Device *d) {
  close_core(d);
  aza_remove_tree(d->dir);
  for (int i = 0; i < 8; i++) free(d->secrets[i].value);
  free(d->client);
  free(d->line);
  free(d);
}

static bool is_scanned(Device *d, void *songs) {
  const StreamFiles *files = stream_files(d->core);
  const StreamRows *rows = stream_songs(songs);
  bool done = files && !files->scanning && rows && rows->count == 8;
  aza_snap_drop(files);
  aza_snap_drop(rows);
  return done;
}

void device_scan(Device *d) {
  stream_set_music_folders(d->core, (const char *[]){"../tests/library/Music"}, 1);
  StreamSongs *songs = stream_songs_open(d->core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0});
  until(d, 16, "the library to be scanned", is_scanned, songs);
  stream_songs_close(songs);
}

Device *device_mac(void) {
  Device *d = device_new((Setup){0});
  device_scan(d);
  return d;
}

Device *device_phone(void) {
  return device_new((Setup){.phone = true});
}

static bool is_signed_in(Device *d, void *context) {
  (void)context;
  const StreamAccount *account = stream_account(d->core);
  bool in = account && account->spotify_user && account->spotify_playback;
  aza_snap_drop(account);
  return in;
}

Device *device_online(World *world) {
  Device *d = device_new((Setup){.world = world, .spotify = true});
  until(d, 8, "Spotify to sign in", is_signed_in, NULL);
  device_scan(d);
  return d;
}

typedef struct {
  AzaLog log;
} Joining;

static bool join(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_follow(ask->core, "me", STREAM_WITH(Joining, ask)->log);
  return true;
}

static bool part(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_unfollow(ask->core);
  return true;
}

void device_join(Device *d, FakeNode *node, uint8_t id) {
  if (!d->client) d->client = fake_client_new(node, id);
  Got got = {0};
  StreamAsk *ask = stream_ask_new(d->core, got_it, &got, sizeof(Joining));
  STREAM_WITH(Joining, ask)->log = fake_log(d->client);
  stream_ask_in(STREAM_ACCOUNTS, ask, join);
  wait_for(d, &got, "joining");
}

void device_leave_account(Device *d) {
  Got got = {0};
  stream_ask_in(STREAM_ACCOUNTS, stream_ask_new(d->core, got_it, &got, 0), part);
  wait_for(d, &got, "parting");
}

// ---- what it shows --------------------------------------------------------------------------------

static void add_title(AzaBuf *buf, const char *title) {
  if (buf->length) aza_add_byte(buf, '|');
  aza_add_text(buf, title);
}

// Reads until it's what's wanted, or it's too late.
typedef bool (*Read)(Device *d, void *context, AzaBuf *titles);

static void compare(Device *d, Read read, void *context, const char *want, const char *file, int line) {
  uint64_t since = aza_ticks_ms();
  AzaBuf titles = {0};
  bool same = false;
  while (!same) {
    pump(d);
    aza_clear(&titles);
    same = read(d, context, &titles) && aza_same(aza_all(&titles), aza_str(want));
    if (same || late(since, 12)) break;
    aza_sleep(NULL, 2);
  }
  aza_checks++;
  if (!same) {
    aza_failures++;
    fprintf(stderr, "%s:%d: is \"%s\", not \"%s\"\n", file, line, aza_all(&titles).at, want);
  }
  aza_free(&titles);
}

static bool read_songs(Device *d, void *context, AzaBuf *titles) {
  (void)d;
  const StreamRows *rows = stream_songs(context);
  bool there = rows != NULL;
  for (uint32_t i = 0; there && i < rows->count; i++) add_title(titles, rows->rows[i].track->title);
  aza_snap_drop(rows);
  return there;
}

void songs_are(Device *d, StreamList list, StreamOrder order, const char *want, const char *file, int line) {
  StreamSongs *songs = stream_songs_open(d->core, list, order);
  compare(d, read_songs, songs, want, file, line);
  stream_songs_close(songs);
}

static bool read_shelf(Device *d, void *context, AzaBuf *titles) {
  (void)d;
  const StreamItems *items = stream_shelf(context);
  bool there = items != NULL;
  for (uint32_t i = 0; there && i < items->count; i++) add_title(titles, items->items[i].title);
  aza_snap_drop(items);
  return there;
}

void shelf_is(Device *d, StreamShelfKind kind, const char *find, const char *want, const char *file, int line) {
  StreamShelf *shelf = stream_shelf_open(d->core, kind, find);
  compare(d, read_shelf, shelf, want, file, line);
  stream_shelf_close(shelf);
}

static bool read_pins(Device *d, void *context, AzaBuf *titles) {
  (void)context;
  const StreamHome *home = stream_home(d->core);
  bool there = home != NULL;
  for (uint32_t i = 0; there && i < home->pins.count; i++) add_title(titles, home->pins.items[i].title);
  aza_snap_drop(home);
  return there;
}

void pins_are(Device *d, const char *want, const char *file, int line) {
  compare(d, read_pins, NULL, want, file, line);
}

static bool read_queue(Device *d, void *part, AzaBuf *titles) {
  const StreamQueue *queue = stream_queue(d->core);
  if (!queue) return false;
  char which = *(const char *)part;
  uint32_t count = which == 'u' ? queue->up_next_count : which == 'c' ? queue->context_count : queue->autoplay_count;
  const StreamQueued *songs = which == 'u' ? queue->up_next : which == 'c' ? queue->context : queue->autoplay;
  for (uint32_t i = 0; i < count; i++) add_title(titles, songs[i].track->title);
  aza_snap_drop(queue);
  return true;
}

void queue_is(Device *d, char part, const char *want, const char *file, int line) {
  compare(d, read_queue, &part, want, file, line);
}

static bool read_plays(Device *d, void *context, AzaBuf *titles) {
  (void)d;
  const StreamHistory *history = stream_history(context);
  bool there = history != NULL;
  for (uint32_t i = 0; there && i < history->count; i++) add_title(titles, history->plays[i].track->title);
  aza_snap_drop(history);
  return there;
}

void plays_are(Device *d, const char *want, const char *file, int line) {
  StreamHistoryFeed *history = stream_history_open(d->core);
  compare(d, read_plays, history, want, file, line);
  stream_history_close(history);
}

// What the library has right now, without waiting for it to be something.
static const StreamRows *rows_now(Device *d, StreamList list) {
  StreamSongs *songs = stream_songs_open(d->core, list, (StreamOrder){0});
  const StreamRows *rows;
  uint64_t since = aza_ticks_ms();
  while (!(rows = stream_songs(songs)) && !late(since, 8)) aza_sleep(NULL, 1);
  stream_songs_close(songs);
  return rows;
}

size_t count_songs(Device *d, StreamList list) {
  const StreamRows *rows = rows_now(d, list);
  size_t count = rows ? rows->count : 0;
  aza_snap_drop(rows);
  return count;
}

StreamId row_key(Device *d, StreamList list, uint32_t at) {
  const StreamRows *rows = rows_now(d, list);
  StreamId key = rows && at < rows->count ? rows->rows[at].key : 0;
  aza_snap_drop(rows);
  return key;
}

static StreamTrack keep_track(const StreamTrack *track) {
  pthread_mutex_lock(&kept_lock);
  StreamTrack copy = stream_put_track(&kept, track);
  pthread_mutex_unlock(&kept_lock);
  return copy;
}

StreamTrack row_track(Device *d, StreamList list, uint32_t at) {
  const StreamRows *rows = rows_now(d, list);
  StreamTrack track = {.title = "", .artist = "", .quality = "", .album = ""};
  if (rows && at < rows->count) track = keep_track(rows->rows[at].track);
  aza_snap_drop(rows);
  return track;
}

StreamTrack song_named(Device *d, const char *title) {
  uint64_t since = aza_ticks_ms();
  StreamSongs *songs = stream_songs_open(d->core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0});
  for (;;) {
    const StreamRows *rows = stream_songs(songs);
    for (uint32_t i = 0; rows && i < rows->count; i++) {
      if (strcmp(rows->rows[i].track->title, title) != 0) continue;
      StreamTrack track = keep_track(rows->rows[i].track);
      aza_snap_drop(rows);
      stream_songs_close(songs);
      return track;
    }
    aza_snap_drop(rows);
    if (late(since, 8)) break;
    aza_sleep(NULL, 2);
  }
  fprintf(stderr, "no song \"%s\"\n", title);
  exit(1);
}

StreamItem item_named(Device *d, StreamShelfKind kind, const char *title) {
  StreamShelf *shelf = stream_shelf_open(d->core, kind, NULL);
  uint64_t since = aza_ticks_ms();
  while (!late(since, 8)) {
    const StreamItems *items = stream_shelf(shelf);
    for (uint32_t i = 0; items && i < items->count; i++) {
      if (strcmp(items->items[i].title, title) != 0) continue;
      pthread_mutex_lock(&kept_lock);
      StreamItem item = stream_put_item(&kept, &items->items[i]);
      pthread_mutex_unlock(&kept_lock);
      aza_snap_drop(items);
      stream_shelf_close(shelf);
      return item;
    }
    aza_snap_drop(items);
    aza_sleep(NULL, 2);
  }
  fprintf(stderr, "no \"%s\" on the shelf\n", title);
  exit(1);
}

const StreamPage *page_of(Device *d, StreamId id) {
  StreamPageFeed *feed = stream_page_open(d->core, id);
  const StreamPage *page;
  uint64_t since = aza_ticks_ms();
  while (!(page = stream_page(feed)) && !late(since, 16)) aza_sleep(NULL, 1);
  stream_page_close(feed);
  return page;
}

bool no_page_of(Device *d, StreamId id) {
  uint64_t since = aza_ticks_ms();
  uint64_t none = since;                     // since when there has been none
  while (aza_ticks_ms() - none < 64 && !late(since, 16)) {
    // Opened anew each time: one that's gone stays on the screen that shows it.
    StreamPageFeed *feed = stream_page_open(d->core, id);
    const StreamPage *page = stream_page(feed);
    if (page) none = aza_ticks_ms() + 1;
    aza_snap_drop(page);
    aza_sleep(NULL, 1);
    stream_page_close(feed);
  }
  return !late(since, 16);
}

bool wait_page(Device *d, StreamId id, bool (*so)(const StreamPage *page)) {
  StreamPageFeed *feed = stream_page_open(d->core, id);
  uint64_t since = aza_ticks_ms();
  bool good = false;
  while (!good && !late(since, 16)) {
    const StreamPage *page = stream_page(feed);
    good = page && so(page);
    aza_snap_drop(page);
    pump(d);
    if (!good) aza_sleep(NULL, 2);
  }
  stream_page_close(feed);
  return good;
}

const char *playing(Device *d) {
  const StreamPlayer *player = stream_player(d->core);
  const char *title = keep_text(player && player->track ? player->track->title : "");
  aza_snap_drop(player);
  return title;
}

StreamStatus status(Device *d) {
  const StreamPlayer *player = stream_player(d->core);
  StreamStatus now = player ? player->status : STREAM_STOPPED;
  aza_snap_drop(player);
  return now;
}

size_t queue_titles(Device *d, char part, char *out, size_t room) {
  const StreamQueue *queue = stream_queue(d->core);
  uint32_t count = part == 'u' ? queue->up_next_count : part == 'c' ? queue->context_count : queue->autoplay_count;
  const StreamQueued *songs = part == 'u' ? queue->up_next : part == 'c' ? queue->context : queue->autoplay;
  AzaBuf titles = {0};
  for (uint32_t i = 0; i < count; i++) add_title(&titles, songs[i].track->title);
  snprintf(out, room, "%s", aza_all(&titles).at);
  aza_free(&titles);
  aza_snap_drop(queue);
  return count;
}

typedef struct {
  AzaArena arena;
  StreamTexts hashes;
} Hashes;

static bool read_hashes(AzaDb *db, void *context) {
  Hashes *its = context;
  AzaQuery *query = aza_query(db, "SELECT id FROM songs", "");
  while (aza_next(query)) AZA_PUSH(&its->hashes, aza_put_str(&its->arena, aza_col_str(query, 0)));
  return aza_db_good(db);
}

bool is_sent(Device *d) {
  Hashes its = {0};
  bool sent = stream_library_read(d->core->lib, read_hashes, &its) && its.hashes.count > 0;
  for (size_t i = 0; sent && i < its.hashes.count; i++) {
    AzaFileState state;
    sent = aza_sync_file(d->core->lib->sync, its.hashes.items[i].at, &state, NULL) && state.kind != AZA_FILE_WAITING;
  }
  free(its.hashes.items);
  aza_arena_free(&its.arena);
  const StreamFiles *files = stream_files(d->core);
  sent = sent && files && files->to_send == 0;
  aza_snap_drop(files);
  return sent;
}

StreamList these(Device *d, const char *titles) {
  StreamIds ids = {0};
  AzaStr rest = aza_str(titles);
  while (rest.at) AZA_PUSH(&ids, song_named(d, keep_str(aza_split(&rest, AZA_STR("|")))).id);
  pthread_mutex_lock(&kept_lock);
  StreamList list = stream_put_list(&kept, stream_these(ids.items, (uint32_t)ids.count));
  pthread_mutex_unlock(&kept_lock);
  free(ids.items);
  return list;
}

void play(Device *d, StreamList list, StreamId key) {
  FINE(d, stream_play(d->core, list, (StreamOrder){0}, key, NULL, false, got_it, &got));
}

// ---- an ear ---------------------------------------------------------------------------------------

void device_ends(Device *d) {
  const StreamPreferences *now = stream_preferences(d->core);
  StreamPreferences p = *now;
  p.autoplay = false;
  stream_set_preferences(d->core, &p);
  aza_snap_drop(now);
  for (int i = 0; i < 2048; i++) {
    const StreamPreferences *is = stream_preferences(d->core);
    bool off = !is->autoplay;
    aza_snap_drop(is);
    if (off) break;
    aza_sleep(NULL, 2);
  }
}

Ear ear_on(Device *d, uint32_t rate) {
  stream_set_device(d->core, rate, 0);
  return (Ear){.device = d};
}

size_t ear_pull(Ear *ear, uint32_t frames) {
  float left[512];
  float right[512];
  if (frames > 512) frames = 512;
  uint32_t real = stream_render(ear->device->core, left, right, frames);
  if (ear->count + real > ear->room) {
    ear->room = (ear->count + real) * 2;
    ear->left = aza_grow(ear->left, ear->room * sizeof *ear->left);
  }
  memcpy(ear->left + ear->count, left, real * sizeof *left);
  ear->count += real;
  return real;
}

void ear_hear(Ear *ear, size_t frames) {
  uint64_t since = aza_ticks_ms();
  size_t had = ear->count;
  while (ear->count - had < frames) {
    size_t left = frames - (ear->count - had);
    pump(ear->device);
    if (ear_pull(ear, left < 512 ? (uint32_t)left : 512)) continue;
    if (late(since, 16)) {
      aza_failures++;
      fprintf(stderr, "the sound stopped after %zu of %zu frames\n", ear->count - had, frames);
      return;
    }
    aza_sleep(NULL, 1);
  }
}

static bool has_stopped(Device *d, void *context) {
  while (ear_pull(context, 512)) {
  }
  return status(d) == STREAM_STOPPED;
}

void ear_hear_out(Ear *ear) {
  until(ear->device, 32, "the queue to end", has_stopped, ear);
}

void ear_free(Ear *ear) {
  free(ear->left);
  *ear = (Ear){0};
}
