// What's on screen: a feed for each list, shelf, page, history and home that's shown or likely to be, read again
// when what it was read from changed, and published to everyone who has it open.
//
// A few readers take whichever feed matters most: the one opened last, then the others that are open, and behind
// them those kept ready (the pins, what was opened lately, your playlists), one at a time and with rests between.
// One lock for all of it, held to look and to hand over, never while anything is read or compared.
#include "core.h"

#include <stdlib.h>

enum {
  READERS = 3,
  APART_MS = 16,         // the least between two readings of a feed that's open
  REST_MS = 1024,        // and of any that isn't
  REST_TIMES = 16,       // or so many times as long as the last of those took
  KEPT = 128,            // feeds that aren't open and may go
  WARM_LISTS = 64,       // your playlists that are kept ready
  SHOWN_KEPT_MS = 4096,  // what was shown before it was written is remembered for as long after that
};

typedef enum { HOME, SHELF, SONGS, PAGE, HISTORY } FeedKind;

// What tells one feed from another.
typedef struct {
  FeedKind kind;
  StreamShelfKind shelf;
  StreamList list;    // `ids` are the feed's own
  StreamOrder order;  // so is `find`
  StreamId id;
} FeedKey;

typedef struct Feed Feed;

// One of them opened: what `StreamSongs`, `StreamShelf`, `StreamPageFeed` and `StreamHistoryFeed` are.
typedef struct Handle {
  AzaPlace place;
  StreamCore *core;
  Feed *feed;
  struct Handle *next;
} Handle;
struct StreamSongs { Handle handle; };
struct StreamShelf { Handle handle; };
struct StreamPageFeed { Handle handle; };
struct StreamHistoryFeed { Handle handle; };

struct Feed {
  FeedKey key;
  StreamCore *core;
  Handle *handles;
  const void *latest;  // held
  AzaWatch *watch;     // its reader's
  uint64_t opened;     // when it last was, counted
  uint64_t ended;      // when it was last read, in ticks
  bool read;           // it was, once
  bool raised;         // it has to be
  bool reading;
  bool always;         // what the first screens show
  bool warm;           // kept ready
  bool gone;
};

typedef struct {
  uint64_t number;
  StreamShowing what;
  StreamId id;
  bool on;
  const void *held;    // `item` and `name` are in it
  const StreamItem *item;
  const char *name;
  bool written;
  uint64_t version;    // the store's by then
  uint64_t at;         // and when that was
} Shown;

struct StreamFeeds {
  StreamCore *core;
  pthread_mutex_t lock;
  pthread_cond_t read;  // a feed was, for the first time
  AZA_LIST(Feed *) all;
  AZA_LIST(Feed *) dead;  // to be freed by a reader
  AZA_LIST(Shown) shown;
  uint64_t shows;
  uint64_t opens;
  uint32_t readers;
  bool open;            // the library is
  bool behind;          // one that isn't open is being read
  uint64_t rest_until;
  uint64_t alarm;       // a reader comes then by itself
  Handle home;
  Handle shelves[STREAM_SHELVES];
  Feed *home_feed;
  Feed *playlists;
  bool warming;
  StreamAgain warm;
  _Atomic uint64_t generation;
};

static void work(void *context);

// ---- telling them apart ---------------------------------------------------------------------------

static bool same_text(const char *a, const char *b) {
  return strcmp(a ? a : "", b ? b : "") == 0;
}

static bool same_key(const FeedKey *a, const FeedKey *b) {
  if (a->kind != b->kind || a->shelf != b->shelf || a->id != b->id) return false;
  if (a->list.kind != b->list.kind || a->list.of != b->list.of || a->list.count != b->list.count) return false;
  if (a->order.sort != b->order.sort || a->order.reversed != b->order.reversed || !same_text(a->order.find, b->order.find)) return false;
  return a->list.count == 0 || memcmp(a->list.ids, b->list.ids, a->list.count * sizeof *a->list.ids) == 0;
}

static Feed *make_feed(StreamFeeds *feeds, const FeedKey *key) {
  Feed *feed = AZA_NEW(Feed);
  feed->core = feeds->core;
  feed->key = *key;
  feed->key.order.find = aza_text(aza_str(key->order.find ? key->order.find : ""));
  feed->key.list.ids = NULL;
  if (key->list.count) {
    StreamId *ids = AZA_ARRAY(StreamId, key->list.count);
    memcpy(ids, key->list.ids, key->list.count * sizeof *ids);
    feed->key.list.ids = ids;
  }
  feed->raised = true;
  AZA_PUSH(&feeds->all, feed);
  return feed;
}

static Feed *find_feed(StreamFeeds *feeds, const FeedKey *key) {
  for (size_t i = 0; i < feeds->all.count; i++) {
    if (same_key(&feeds->all.items[i]->key, key)) return feeds->all.items[i];
  }
  return make_feed(feeds, key);
}

static void free_feed(Feed *feed) {
  aza_watch_free(feed->watch);
  aza_snap_drop(feed->latest);
  free((void *)feed->key.list.ids);
  free((void *)feed->key.order.find);
  free(feed);
}

// ---- whose turn it is -----------------------------------------------------------------------------

static bool is_open(const Feed *feed) {
  return feed->handles || feed->always;
}

// With the lock held: a reader more, if there may be.
static void call_reader(StreamFeeds *feeds) {
  if (!feeds->open || feeds->readers >= READERS) return;
  feeds->readers++;
  if (!aza_run(feeds->core->readers, work, feeds)) feeds->readers--;
}

static void raise(Feed *feed) {
  feed->raised = true;
  if (is_open(feed) || feed->warm) call_reader(feed->core->feeds);
}

static void feed_changed(void *context) {
  Feed *feed = context;
  pthread_mutex_lock(&feed->core->feeds->lock);
  raise(feed);
  pthread_mutex_unlock(&feed->core->feeds->lock);
}

// The feed to read now, or NULL, and then `at`, when there will be one (0: when something changes).
static Feed *pick(StreamFeeds *feeds, uint64_t now, uint64_t *at) {
  Feed *best = NULL;
  Feed *behind = NULL;
  *at = 0;
  for (size_t i = 0; i < feeds->all.count; i++) {
    Feed *feed = feeds->all.items[i];
    if (!feed->raised || feed->reading) continue;
    if (!is_open(feed)) {
      if (feed->warm && (!behind || !feed->read)) behind = feed;
      continue;
    }
    uint64_t due = feed->read ? feed->ended + APART_MS : 0;
    if (due <= now) {
      if (!best || feed->opened > best->opened) best = feed;
    } else if (!*at || due < *at) {
      *at = due;
    }
  }
  if (best || !behind || feeds->behind) return best;
  if (!behind->read || feeds->rest_until <= now) return behind;
  if (!*at || feeds->rest_until < *at) *at = feeds->rest_until;
  return NULL;
}

static void alarm_rings(void *context) {
  StreamFeeds *feeds = context;
  pthread_mutex_lock(&feeds->lock);
  feeds->alarm = 0;
  call_reader(feeds);
  pthread_mutex_unlock(&feeds->lock);
}

static void set_alarm(StreamFeeds *feeds, uint64_t now, uint64_t at) {
  if (!at || (feeds->alarm && feeds->alarm <= at)) return;
  feeds->alarm = at;
  aza_run_later(feeds->core->readers, (uint32_t)(at > now ? at - now : 1), alarm_rings, feeds);
}

// ---- before it's written --------------------------------------------------------------------------

static void put_items(AzaArena *arena, StreamItems *items, StreamItemList *list) {
  StreamItem *all = AZA_PUTS(arena, StreamItem, list->count + 1);
  if (list->count) memcpy(all, list->items, list->count * sizeof *all);
  *items = (StreamItems){.count = (uint32_t)list->count, .items = list->count ? all : NULL};
  free(list->items);
}

static bool has_item(const StreamItems *items, StreamId id) {
  for (uint32_t i = 0; i < items->count; i++) {
    if (items->items[i].id == id) return true;
  }
  return false;
}

static void rename_in(AzaArena *arena, StreamItems *items, const Shown *shown) {
  if (!has_item(items, shown->id)) return;
  StreamItemList list = {0};
  for (uint32_t i = 0; i < items->count; i++) {
    AZA_PUSH(&list, items->items[i]);
    if (items->items[i].id == shown->id) list.items[i].title = aza_put_text(arena, aza_str(shown->name));
  }
  put_items(arena, items, &list);
}

// Another with one thing changed: it points into the one before, and holds it. NULL when nothing is.
static const void *changed_home(StreamCore *core, const StreamHomeHeld *before, const Shown *shown) {
  bool pins = shown->what == STREAM_SHOW_PIN;
  bool named = shown->what == STREAM_SHOW_NAME && (has_item(&before->shown.pins, shown->id) || has_item(&before->shown.recents, shown->id));
  bool pinned = false;
  for (uint32_t i = 0; i < before->pinned_count; i++) pinned = pinned || before->pinned[i] == shown->id;
  if (!named && !(pins && pinned != shown->on)) return NULL;
  AzaArena *arena;
  StreamHomeHeld *home = aza_snap_with_arena(sizeof *home, &arena);
  *home = *before;
  aza_snap_also(home, aza_snap_hold(before));
  if (named) {
    rename_in(arena, &home->shown.pins, shown);
    rename_in(arena, &home->shown.recents, shown);
    return home;
  }
  StreamItemList list = {0};
  StreamId *ids = AZA_PUTS(arena, StreamId, before->pinned_count + 1);
  home->pinned_count = 0;
  for (uint32_t i = 0; i < before->pinned_count; i++) {
    if (before->pinned[i] != shown->id) ids[home->pinned_count++] = before->pinned[i];
  }
  for (uint32_t i = 0; i < before->shown.pins.count; i++) {
    if (before->shown.pins.items[i].id != shown->id) AZA_PUSH(&list, before->shown.pins.items[i]);
  }
  if (shown->on) {
    ids[home->pinned_count++] = shown->id;
    if (stream_is_on(core, shown->item->source)) AZA_PUSH(&list, stream_put_item(arena, shown->item));
  }
  home->pinned = ids;
  put_items(arena, &home->shown.pins, &list);
  return home;
}

static const void *changed_page(const StreamPage *before, const Shown *shown) {
  bool same = shown->what == STREAM_SHOW_PIN ? before->pinned == shown->on : shown->what == STREAM_SHOW_SAVED ? before->saved == shown->on : same_text(before->item.title, shown->name);
  if (same) return NULL;
  AzaArena *arena;
  StreamPage *page = aza_snap_with_arena(sizeof *page, &arena);
  *page = *before;
  aza_snap_also(page, aza_snap_hold(before));
  if (shown->what == STREAM_SHOW_PIN) page->pinned = shown->on;
  if (shown->what == STREAM_SHOW_SAVED) page->saved = shown->on;
  if (shown->what == STREAM_SHOW_NAME) page->item.title = aza_put_text(arena, aza_str(shown->name));
  return page;
}

static const void *changed_shelf(const StreamItems *before, const Shown *shown) {
  if (shown->what != STREAM_SHOW_NAME || !has_item(before, shown->id)) return NULL;
  AzaArena *arena;
  StreamItems *items = aza_snap_with_arena(sizeof *items, &arena);
  *items = *before;
  aza_snap_also(items, aza_snap_hold(before));
  rename_in(arena, items, shown);
  return items;
}

static const void *changed_by(const Feed *feed, const void *before, const Shown *shown) {
  if (!before) return NULL;
  if (feed->key.kind == HOME) return changed_home(feed->core, before, shown);
  if (feed->key.kind == PAGE && feed->key.id == shown->id) return changed_page(before, shown);
  if (feed->key.kind == SHELF && feed->key.shelf == STREAM_PLAYLISTS) return changed_shelf(before, shown);
  return NULL;
}

// What was read before some of it was written has it all the same. Takes over `snap`.
static const void *as_shown(StreamFeeds *feeds, const Feed *feed, const void *snap, uint64_t version) {
  for (size_t i = 0; i < feeds->shown.count; i++) {
    const Shown *shown = &feeds->shown.items[i];
    if (shown->written && version >= shown->version) continue;
    const void *changed = changed_by(feed, snap, shown);
    if (!changed) continue;
    aza_snap_drop(snap);
    snap = changed;
  }
  return snap;
}

// ---- publishing -----------------------------------------------------------------------------------

// With the lock held. Takes over `snap`.
static void put_latest(StreamFeeds *feeds, Feed *feed, const void *snap) {
  const void *before = feed->latest;
  feed->latest = snap;
  // A page that's gone stays on the screen that shows it.
  for (Handle *handle = snap ? feed->handles : NULL; handle; handle = handle->next) aza_publish(&handle->place, aza_snap_hold(snap));
  aza_snap_drop(before);
  if (feeds->warming && (feed == feeds->home_feed || feed == feeds->playlists)) stream_again_raise(&feeds->warm);
}

static StreamTopic topic_of(const Feed *feed) {
  return feed->key.kind == HOME ? STREAM_HOME : STREAM_LISTS;
}

uint64_t stream_lists_generation(const StreamFeeds *feeds) {
  return atomic_load(&feeds->generation);
}

void stream_lists_moved(StreamCore *core) {
  atomic_fetch_add(&core->feeds->generation, 1);
  stream_tell(core, STREAM_LISTS);
}

static void tell(StreamCore *core, StreamTopic topic) {
  if (topic == STREAM_LISTS) stream_lists_moved(core);
  else stream_tell(core, topic);
}

uint64_t stream_show(StreamCore *core, StreamShowing what, StreamId id, bool on, const StreamItem *item, const char *name) {
  StreamFeeds *feeds = core->feeds;
  AzaArena *arena;
  void *held = aza_snap_with_arena(0, &arena);
  Shown shown = {.what = what, .id = id, .on = on, .held = held, .item = stream_put_item_of(arena, item), .name = aza_put_text(arena, aza_str(name))};
  bool home = false;
  bool lists = false;
  uint64_t now = aza_ticks_ms();
  pthread_mutex_lock(&feeds->lock);
  size_t kept = 0;
  for (size_t i = 0; i < feeds->shown.count; i++) {
    Shown *one = &feeds->shown.items[i];
    if (one->written && one->at + SHOWN_KEPT_MS < now) aza_snap_drop(one->held);
    else feeds->shown.items[kept++] = *one;
  }
  feeds->shown.count = kept;
  shown.number = ++feeds->shows;
  AZA_PUSH(&feeds->shown, shown);
  for (size_t i = 0; i < feeds->all.count; i++) {
    Feed *feed = feeds->all.items[i];
    const void *changed = changed_by(feed, feed->latest, &shown);
    if (!changed) continue;
    put_latest(feeds, feed, changed);
    if (feed->key.kind == HOME) home = true;
    else lists = true;
  }
  pthread_mutex_unlock(&feeds->lock);
  if (home) tell(core, STREAM_HOME);
  if (lists) tell(core, STREAM_LISTS);
  return shown.number;
}

void stream_shown(StreamCore *core, uint64_t showing) {
  StreamFeeds *feeds = core->feeds;
  uint64_t version = aza_store_version(core->lib->store);
  pthread_mutex_lock(&feeds->lock);
  StreamId id = 0;
  for (size_t i = 0; i < feeds->shown.count; i++) {
    Shown *one = &feeds->shown.items[i];
    if (one->number != showing) continue;
    one->written = true;
    one->version = version;
    one->at = aza_ticks_ms();
    id = one->id;
  }
  // Read again whether or not the write changed anything: it may have been refused.
  for (size_t i = 0; i < feeds->all.count; i++) {
    Feed *feed = feeds->all.items[i];
    bool its = feed->key.kind == HOME || (feed->key.kind == PAGE && feed->key.id == id) || (feed->key.kind == SHELF && feed->key.shelf == STREAM_PLAYLISTS);
    if (its) raise(feed);
  }
  pthread_mutex_unlock(&feeds->lock);
}

// ---- reading --------------------------------------------------------------------------------------

typedef struct {
  Feed *feed;
  uint32_t off;
  const void *snap;
} Reading;

static bool read_feed(AzaDb *db, void *context) {
  Reading *its = context;
  Feed *feed = its->feed;
  StreamCore *core = feed->core;
  StreamListing listing = {0};
  AzaArena *arena;
  switch (feed->key.kind) {
    case HOME: its->snap = stream_read_home(db, core->device, its->off, feed->watch); break;
    case HISTORY: its->snap = stream_read_history(db, core->lib, core->device, feed->watch); break;
    case SHELF:
      stream_list_shelf(&listing, feed->key.shelf, feed->key.order.find, its->off);
      its->snap = stream_read_items(db, &listing, feed->watch);
      break;
    case SONGS:
      stream_list_songs(&listing, &feed->key.list, &feed->key.order, its->off);
      its->snap = stream_read_rows(db, core->lib, &listing, feed->watch);
      break;
    case PAGE: {
      StreamPage *page = stream_read_page(db, core->lib, feed->key.id, its->off, &arena, feed->watch);
      if (page && page->coming) page->current = stream_downloading(core);
      if (page && page->yours) stream_db_copies(core, db, arena, feed->key.id, page, feed->watch);
      its->snap = page;
      break;
    }
  }
  stream_listing_free(&listing);
  if (aza_db_good(db)) return true;
  aza_snap_drop(its->snap);
  its->snap = NULL;
  return false;
}

static bool is_same(FeedKind kind, const void *a, const void *b) {
  if (!a || !b) return a == b;
  switch (kind) {
    case HOME: return stream_same_home(a, b);
    case SHELF: return stream_same_items(a, b);
    case SONGS: return stream_same_rows(a, b);
    case PAGE: return stream_same_page(a, b);
    case HISTORY: return stream_same_history(a, b);
  }
  return false;
}

static void read_one(StreamFeeds *feeds, Feed *feed) {
  StreamCore *core = feeds->core;
  if (!feed->watch) feed->watch = aza_watch_new(core->lib->store, feed_changed, feed);
  Reading its = {.feed = feed, .off = stream_off(core)};
  AzaError error = {0};
  uint64_t version = aza_store_version(core->lib->store);
  bool good = aza_read(core->lib->store, core->life, read_feed, &its, &error);
  if (!good && error.problem != AZA_CANCELLED) aza_log("something on screen couldn't be read (%d, %d)", error.problem, error.status);

  pthread_mutex_lock(&feeds->lock);
  const void *snap = good ? as_shown(feeds, feed, its.snap, version) : NULL;
  const void *before = aza_snap_hold(feed->latest);
  pthread_mutex_unlock(&feeds->lock);
  bool same = !good || is_same(feed->key.kind, before, snap);
  pthread_mutex_lock(&feeds->lock);
  // Something was shown before it's written meanwhile: that goes on top.
  bool publish = good && (!same || feed->latest != before);
  if (publish) put_latest(feeds, feed, as_shown(feeds, feed, snap, version));
  bool shown = publish && (feed->handles || feed->always);
  StreamTopic topic = topic_of(feed);
  pthread_mutex_unlock(&feeds->lock);
  if (good && !publish) aza_snap_drop(snap);
  aza_snap_drop(before);
  if (shown) tell(core, topic);
}

static void work(void *context) {
  StreamFeeds *feeds = context;
  for (;;) {
    pthread_mutex_lock(&feeds->lock);
    while (feeds->dead.count) {
      Feed *dead = feeds->dead.items[--feeds->dead.count];
      pthread_mutex_unlock(&feeds->lock);
      free_feed(dead);
      pthread_mutex_lock(&feeds->lock);
    }
    uint64_t now = aza_ticks_ms();
    uint64_t at;
    Feed *feed = aza_cancelled(feeds->core->life) ? NULL : pick(feeds, now, &at);
    if (!feed) {
      if (!aza_cancelled(feeds->core->life)) set_alarm(feeds, now, at);
      feeds->readers--;
      pthread_cond_broadcast(&feeds->read);
      pthread_mutex_unlock(&feeds->lock);
      return;
    }
    bool behind = !is_open(feed);
    feed->reading = true;
    feed->raised = false;
    if (behind) feeds->behind = true;
    pthread_mutex_unlock(&feeds->lock);

    read_one(feeds, feed);

    pthread_mutex_lock(&feeds->lock);
    feed->ended = aza_ticks_ms();
    feed->reading = false;
    feed->read = true;
    if (behind) {
      uint64_t rest = (feed->ended - now) * REST_TIMES;
      feeds->behind = false;
      feeds->rest_until = feed->ended + (rest > REST_MS ? rest : REST_MS);
    }
    pthread_cond_broadcast(&feeds->read);
    pthread_mutex_unlock(&feeds->lock);
  }
}

// ---- opening and closing one ----------------------------------------------------------------------

// Of those that aren't open, the ones opened longest ago go. With the lock held.
static void let_go(StreamFeeds *feeds) {
  for (;;) {
    size_t kept = 0;
    size_t oldest = SIZE_MAX;
    for (size_t i = 0; i < feeds->all.count; i++) {
      Feed *feed = feeds->all.items[i];
      if (is_open(feed) || feed->warm || feed->reading) continue;
      kept++;
      // A search in a list isn't come back to.
      bool passing = feed->key.list.kind == STREAM_THESE || feed->key.order.find[0];
      if (passing) feed->opened = 0;
      if (oldest == SIZE_MAX || feed->opened < feeds->all.items[oldest]->opened) oldest = i;
    }
    if (oldest == SIZE_MAX || (kept <= KEPT && feeds->all.items[oldest]->opened)) return;
    AZA_PUSH(&feeds->dead, feeds->all.items[oldest]);
    feeds->all.items[oldest] = feeds->all.items[--feeds->all.count];
    call_reader(feeds);
  }
}

static void attach(Handle *handle, const FeedKey *key) {
  StreamFeeds *feeds = handle->core->feeds;
  Feed *feed = find_feed(feeds, key);
  handle->feed = feed;
  handle->next = feed->handles;
  feed->handles = handle;
  feed->opened = ++feeds->opens;
  if (feed->latest) aza_publish(&handle->place, aza_snap_hold(feed->latest));
  if (feed->raised) call_reader(feeds);
}

static void detach(Handle *handle) {
  Handle **at = &handle->feed->handles;
  while (*at != handle) at = &(*at)->next;
  *at = handle->next;
}

static void open_handle(StreamCore *core, Handle *handle, const FeedKey *key) {
  handle->core = core;
  pthread_mutex_lock(&core->feeds->lock);
  attach(handle, key);
  bool there = handle->feed->latest;
  pthread_mutex_unlock(&core->feeds->lock);
  if (there) stream_lists_moved(core);
}

static void change_handle(Handle *handle, const FeedKey *key) {
  StreamFeeds *feeds = handle->core->feeds;
  pthread_mutex_lock(&feeds->lock);
  bool another = !same_key(&handle->feed->key, key);
  if (another) {
    detach(handle);
    attach(handle, key);
    let_go(feeds);
  }
  bool there = another && handle->feed->latest;
  pthread_mutex_unlock(&feeds->lock);
  if (there) stream_lists_moved(handle->core);
}

static void close_handle(Handle *handle) {
  StreamFeeds *feeds = handle->core->feeds;
  pthread_mutex_lock(&feeds->lock);
  detach(handle);
  let_go(feeds);
  pthread_mutex_unlock(&feeds->lock);
  aza_publish(&handle->place, NULL);
  free(handle);
}

// ---- lists of songs -------------------------------------------------------------------------------

static FeedKey songs_key(StreamList list, StreamOrder order) {
  FeedKey key = {.kind = SONGS, .list = {.kind = list.kind}, .order = order};
  if (list.kind == STREAM_SONGS_OF) key.list.of = list.of;
  if (list.kind == STREAM_THESE) {
    key.list.ids = list.ids;
    key.list.count = list.count;
  }
  return key;
}

StreamSongs *stream_songs_open(StreamCore *core, StreamList list, StreamOrder order) {
  StreamSongs *songs = AZA_NEW(StreamSongs);
  FeedKey key = songs_key(list, order);
  open_handle(core, &songs->handle, &key);
  return songs;
}

void stream_songs_reorder(StreamSongs *songs, StreamOrder order) {
  FeedKey key = songs_key(songs->handle.feed->key.list, order);
  change_handle(&songs->handle, &key);
}

uint64_t stream_songs_generation(const StreamSongs *songs) {
  return aza_generation(&songs->handle.place);
}

const StreamRows *stream_songs(const StreamSongs *songs) {
  return aza_look(&songs->handle.place);
}

void stream_songs_close(StreamSongs *songs) {
  if (songs) close_handle(&songs->handle);
}

// ---- shelves --------------------------------------------------------------------------------------

static FeedKey shelf_key(StreamShelfKind kind, const char *find) {
  return (FeedKey){.kind = SHELF, .shelf = kind, .order = {.find = find}};
}

StreamShelf *stream_shelf_open(StreamCore *core, StreamShelfKind kind, const char *find) {
  StreamShelf *shelf = AZA_NEW(StreamShelf);
  FeedKey key = shelf_key(kind, find);
  open_handle(core, &shelf->handle, &key);
  return shelf;
}

void stream_shelf_find(StreamShelf *shelf, const char *find) {
  FeedKey key = shelf_key(shelf->handle.feed->key.shelf, find);
  change_handle(&shelf->handle, &key);
}

uint64_t stream_shelf_generation(const StreamShelf *shelf) {
  return aza_generation(&shelf->handle.place);
}

const StreamItems *stream_shelf(const StreamShelf *shelf) {
  return aza_look(&shelf->handle.place);
}

void stream_shelf_close(StreamShelf *shelf) {
  if (shelf) close_handle(&shelf->handle);
}

// ---- history --------------------------------------------------------------------------------------

StreamHistoryFeed *stream_history_open(StreamCore *core) {
  StreamHistoryFeed *history = AZA_NEW(StreamHistoryFeed);
  open_handle(core, &history->handle, &(FeedKey){.kind = HISTORY});
  return history;
}

uint64_t stream_history_generation(const StreamHistoryFeed *history) {
  return aza_generation(&history->handle.place);
}

const StreamHistory *stream_history(const StreamHistoryFeed *history) {
  return aza_look(&history->handle.place);
}

void stream_history_close(StreamHistoryFeed *history) {
  if (history) close_handle(&history->handle);
}

// ---- pages ----------------------------------------------------------------------------------------

StreamPageFeed *stream_page_open(StreamCore *core, StreamId id) {
  StreamPageFeed *page = AZA_NEW(StreamPageFeed);
  open_handle(core, &page->handle, &(FeedKey){.kind = PAGE, .id = id});
  return page;
}

uint64_t stream_page_generation(const StreamPageFeed *page) {
  return aza_generation(&page->handle.place);
}

const StreamPage *stream_page(const StreamPageFeed *page) {
  return aza_look(&page->handle.place);
}

void stream_page_close(StreamPageFeed *page) {
  if (page) close_handle(&page->handle);
}

typedef struct {
  StreamCore *core;
  StreamId id;
  bool known;
} Known;

static bool is_known(AzaDb *db, void *context) {
  Known *its = context;
  AzaArena *arena;
  const StreamPage *page = stream_read_page(db, its->core->lib, its->id, stream_off(its->core), &arena, NULL);
  its->known = page != NULL;
  aza_snap_drop(page);
  return aza_db_good(db);
}

static bool page_is_known(StreamCore *core, StreamId id) {
  Known its = {.core = core, .id = id};
  stream_library_read(core->lib, is_known, &its);
  return its.known;
}

static bool refresh_page(StreamAsk *ask, AzaError *error) {
  StreamId id = *STREAM_WITH(StreamId, ask);
  AzaError why = {0};
  // Not being signed in to Spotify only matters while there's nothing to show.
  if (!stream_fetch_page(ask->core, id, ask->cancel, &why)) return (stream_is_signed_out(&why) && page_is_known(ask->core, id)) || aza_failed_with(error, why);
  // Nobody to ask for your own music: what isn't here isn't coming.
  return !aza_starts(stream_str(id), AZA_STR("local:")) || page_is_known(ask->core, id) || stream_fail_not_found(error);
}

StreamTicket stream_page_refresh(StreamPageFeed *page, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(page->handle.core, done, context, sizeof(StreamId));
  *STREAM_WITH(StreamId, ask) = page->handle.feed->key.id;
  return stream_ask_go(ask, refresh_page);
}

// ---- home -----------------------------------------------------------------------------------------

const StreamHome *stream_home_held(StreamCore *core) {
  return aza_look(&core->feeds->home.place);
}

const StreamHome *stream_home(const StreamCore *core) {
  return aza_look(&core->feeds->home.place);
}

bool stream_is_pinned(const StreamCore *core, StreamId id) {
  const StreamHomeHeld *home = aza_look(&core->feeds->home.place);
  bool pinned = false;
  for (uint32_t i = 0; home && i < home->pinned_count; i++) pinned = pinned || home->pinned[i] == id;
  aza_snap_drop(home);
  return pinned;
}

uint64_t stream_home_generation(const StreamFeeds *feeds) {
  return aza_generation(&feeds->home.place);
}

// ---- what's likely opened next --------------------------------------------------------------------

typedef AZA_LIST(FeedKey) KeyList;

static void want_page(KeyList *keys, StreamId id) {
  if (stream_kind_of(id) == STREAM_TRACK) return;
  for (size_t i = 0; i < keys->count; i++) {
    if (keys->items[i].id == id) return;
  }
  AZA_PUSH(keys, ((FeedKey){.kind = PAGE, .id = id}));
  AZA_PUSH(keys, songs_key(stream_songs_of(id), (StreamOrder){0}));
}

static void want_items(KeyList *keys, const StreamItems *items, uint32_t most) {
  for (uint32_t i = 0; items && i < items->count && i < most; i++) want_page(keys, items->items[i].id);
}

static void keep_warm(StreamCore *core) {
  StreamFeeds *feeds = core->feeds;
  KeyList keys = {0};
  const StreamHome *home = aza_look(&feeds->home.place);
  const StreamItems *lists = aza_look(&feeds->shelves[STREAM_PLAYLISTS].place);
  AZA_PUSH(&keys, songs_key((StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0}));
  AZA_PUSH(&keys, songs_key((StreamList){.kind = STREAM_DOWNLOADED}, (StreamOrder){0}));
  want_items(&keys, home ? &home->pins : NULL, UINT32_MAX);
  want_items(&keys, home ? &home->recents : NULL, UINT32_MAX);
  want_items(&keys, lists, WARM_LISTS);
  pthread_mutex_lock(&feeds->lock);
  for (size_t i = 0; i < feeds->all.count; i++) feeds->all.items[i]->warm = false;
  pthread_mutex_unlock(&feeds->lock);
  // A look at a time, so that nobody waits for all of them.
  for (size_t i = 0; i < keys.count; i++) {
    pthread_mutex_lock(&feeds->lock);
    Feed *feed = find_feed(feeds, &keys.items[i]);
    feed->warm = true;
    if (feed->raised) call_reader(feeds);
    pthread_mutex_unlock(&feeds->lock);
  }
  pthread_mutex_lock(&feeds->lock);
  let_go(feeds);
  pthread_mutex_unlock(&feeds->lock);
  aza_snap_drop(home);
  aza_snap_drop(lists);
  free(keys.items);
}

void stream_feeds_warm(StreamFeeds *feeds) {
  pthread_mutex_lock(&feeds->lock);
  feeds->warming = true;
  pthread_mutex_unlock(&feeds->lock);
  stream_again_raise(&feeds->warm);
}

void stream_feeds_moved(StreamCore *core, StreamFeedsMoved which) {
  StreamFeeds *feeds = core->feeds;
  pthread_mutex_lock(&feeds->lock);
  for (size_t i = 0; i < feeds->all.count; i++) {
    Feed *feed = feeds->all.items[i];
    const StreamPage *page = feed->key.kind == PAGE ? feed->latest : NULL;
    bool its = which == STREAM_FEEDS_ALL || (which == STREAM_FEEDS_COMING && page && (page->coming || page->current)) || (which == STREAM_FEEDS_YOURS && page && page->yours);
    if (its) raise(feed);
  }
  pthread_mutex_unlock(&feeds->lock);
}

// ---- all of them ----------------------------------------------------------------------------------

StreamFeeds *stream_feeds_new(StreamCore *core) {
  StreamFeeds *feeds = AZA_NEW(StreamFeeds);
  feeds->core = core;
  pthread_mutex_init(&feeds->lock, NULL);
  pthread_cond_init(&feeds->read, NULL);
  stream_again_init(&feeds->warm, core, REST_MS, keep_warm);
  return feeds;
}

static Feed *open_always(StreamFeeds *feeds, Handle *handle, const FeedKey *key) {
  handle->core = feeds->core;
  attach(handle, key);
  handle->feed->always = true;
  return handle->feed;
}

void stream_feeds_begin(StreamFeeds *feeds) {
  pthread_mutex_lock(&feeds->lock);
  feeds->open = true;
  for (int kind = STREAM_SHELVES - 1; kind >= 0; kind--) {
    FeedKey key = shelf_key((StreamShelfKind)kind, NULL);
    Feed *shelf = open_always(feeds, &feeds->shelves[kind], &key);
    if (kind == STREAM_PLAYLISTS) feeds->playlists = shelf;
  }
  feeds->home_feed = open_always(feeds, &feeds->home, &(FeedKey){.kind = HOME});
  call_reader(feeds);
  call_reader(feeds);
  call_reader(feeds);
  for (;;) {
    bool all = true;
    for (size_t i = 0; i < feeds->all.count; i++) all = all && (!feeds->all.items[i]->always || feeds->all.items[i]->read);
    if (all || aza_cancelled(feeds->core->life)) break;
    pthread_cond_wait(&feeds->read, &feeds->lock);
  }
  pthread_mutex_unlock(&feeds->lock);
}

void stream_feeds_stop(StreamFeeds *feeds) {
  for (size_t i = 0; i < feeds->all.count; i++) {
    aza_watch_free(feeds->all.items[i]->watch);
    feeds->all.items[i]->watch = NULL;
  }
}

void stream_feeds_free(StreamFeeds *feeds) {
  aza_publish(&feeds->home.place, NULL);
  for (int kind = 0; kind < STREAM_SHELVES; kind++) aza_publish(&feeds->shelves[kind].place, NULL);
  for (size_t i = 0; i < feeds->all.count; i++) free_feed(feeds->all.items[i]);
  for (size_t i = 0; i < feeds->dead.count; i++) free_feed(feeds->dead.items[i]);
  for (size_t i = 0; i < feeds->shown.count; i++) aza_snap_drop(feeds->shown.items[i].held);
  free(feeds->all.items);
  free(feeds->dead.items);
  free(feeds->shown.items);
  pthread_mutex_destroy(&feeds->lock);
  pthread_cond_destroy(&feeds->read);
  free(feeds);
}
