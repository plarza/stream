#include "queue.h"

#include <arm_neon.h>
#include <stdlib.h>

enum { MANY = 1 << 12 };
_Static_assert(sizeof(Entry) == 16 && offsetof(Entry, key) == 8, "as `queue_index` reads it");

// ---- pieces of memory -----------------------------------------------------------------------------

static Songs *songs_new(size_t room) {
  Songs *songs = aza_alloc(sizeof(Songs) + aza_times(room, sizeof(Entry)));
  songs->room = room;
  songs->items = songs->all;
  return songs;
}

static Gone *gone_new(size_t count) {
  Gone *gone = malloc(sizeof(Gone) + aza_times(count, sizeof(gone->tracks[0])));
  if (!gone) abort();
  gone->next = NULL;
  gone->songs = NULL;
  gone->first = 0;
  gone->count = 0;
  return gone;
}

static void add_gone(Queue *queue, Gone *gone) {
  if (!gone) return;
  gone->next = queue->gone;
  queue->gone = gone;
}

// Songs that go with the piece they're in: nothing has to be done for each of them now.
static void leave_with(Queue *queue, Songs *songs, size_t first, size_t count) {
  Gone *gone = gone_new(0);
  gone->songs = songs;
  gone->first = first;
  gone->count = count;
  songs->leaving = true;
  add_gone(queue, gone);
}

// Never frees one here: giving so much memory back takes longer than anyone should wait.
static void put_aside(Queue *queue, Songs *songs) {
  if (songs->readers) return;  // whoever reads last does it
  songs->room += (size_t)(songs->items - songs->all);
  songs->items = songs->all;
  Songs *worse = songs;
  if (!queue->spare || queue->spare->room < songs->room) {
    worse = queue->spare;
    queue->spare = songs;
  }
  if (worse) leave_with(queue, worse, 0, 0);
}

static void replace(Queue *queue, Songs *songs) {
  Songs *before = queue->songs;
  queue->songs = songs;
  put_aside(queue, before);
}

// Room for so many more, in a piece that nobody reads.
static Entry *to_change(Queue *queue, size_t more) {
  Songs *songs = queue->songs;
  size_t need = songs->count + more;
  if (songs->readers == 0 && songs->room >= need) return songs->items;
  Songs *copy = NULL;
  if (queue->spare && queue->spare->room >= need) {
    copy = queue->spare;
    queue->spare = NULL;
  } else {
    copy = songs_new(need + need / 4 + 16);
  }
  copy->count = songs->count;
  memcpy(copy->items, songs->items, songs->count * sizeof(Entry));
  replace(queue, copy);
  return copy->items;
}

void queue_free_gone(Gone *gone) {
  while (gone) {
    Gone *next = gone->next;
    for (size_t i = 0; i < gone->count; i++) aza_snap_drop(gone->songs ? gone->songs->items[gone->first + i].track : gone->tracks[i]);
    free(gone->songs);
    free(gone);
    gone = next;
  }
}

Gone *queue_take_gone(Queue *queue) {
  if (queue->reading) return NULL;
  Gone *gone = queue->gone;
  queue->gone = NULL;
  return gone;
}

void queue_open(Queue *queue) {
  *queue = (Queue){.songs = songs_new(0)};
}

void queue_close(Queue *queue) {
  leave_with(queue, queue->songs, 0, queue->songs->count);
  queue_free_gone(queue->gone);
  aza_snap_drop(queue->title);
  free(queue->spare);
}

const char *counted_text(const char *text) {
  if (!text) return NULL;
  size_t size = strlen(text) + 1;
  return memcpy(aza_snap_new(size, NULL), text, size);
}

// ---- looking --------------------------------------------------------------------------------------

size_t queue_index_near(const Queue *queue, uint64_t key, size_t at) {
  const Songs *songs = queue->songs;
  for (size_t i = at ? at - 1 : 0; i < at + 2 && i < songs->count; i++) {
    if (songs->items[i].key == key) return i;
  }
  const Entry *items = songs->items;
  if (key > UINT32_MAX) return QUEUE_NONE;
  size_t i = 0;
  // Eight at a time: only the third of an entry's four words is looked at.
  uint32x4_t wanted = vdupq_n_u32((uint32_t)key);
  for (; i + 8 <= songs->count; i += 8) {
    uint32x4_t a = vceqq_u32(vld4q_u32((const uint32_t *)(const void *)&items[i]).val[2], wanted);
    uint32x4_t b = vceqq_u32(vld4q_u32((const uint32_t *)(const void *)&items[i + 4]).val[2], wanted);
    if (vmaxvq_u32(vorrq_u32(a, b))) break;
  }
  for (; i < songs->count; i++) {
    if (items[i].key == key) return i;
  }
  return QUEUE_NONE;
}

// Nearly always the current one or the next.
size_t queue_index(const Queue *queue, uint64_t key) {
  return queue_index_near(queue, key, queue->current);
}

size_t queue_after(const Queue *queue, size_t at) {
  size_t next = queue->repeat ? at : at + 1;
  return at < queue->songs->count && next < queue->songs->count ? next : QUEUE_NONE;
}

size_t queue_skip(const Queue *queue) {
  if (queue->current + 1 < queue->songs->count) return queue->current + 1;
  return queue->repeat && queue->songs->count ? 0 : QUEUE_NONE;
}

static size_t less(size_t a, size_t b) {
  return a > b ? a - b : 0;
}

size_t queue_remaining(const Queue *queue) {
  return less(queue->songs->count, queue->current + 1);
}

static size_t upcoming(const Songs *songs, size_t current) {
  return current + 1 < songs->count ? current + 1 : songs->count;
}

// The end of the added songs after the current one.
static size_t added_end(const Songs *songs, size_t current) {
  size_t at = upcoming(songs, current);
  while (at < songs->count && songs->items[at].user) at++;
  return at;
}

// ---- new songs ------------------------------------------------------------------------------------

static void shuffle_items(Entry *items, size_t count) {
  for (size_t i = count; i > 1; i--) {
    size_t k = (size_t)aza_random_below(i);
    Entry one = items[i - 1];
    items[i - 1] = items[k];
    items[k] = one;
  }
}

// So that copying a long queue later doesn't have to wait for memory.
Songs *spare_for(size_t count) {
  if (count < MANY) return NULL;
  Songs *spare = songs_new(count + count / 4 + 16);
  memset(spare->items, 0xff, (count + count / 8) * sizeof(Entry));
  return spare;
}

size_t queue_wants_spare(const Queue *queue) {
  size_t count = queue->songs->count;
  return count >= MANY && (!queue->spare || queue->spare->room < count + count / 8) ? count : 0;
}

void queue_put_spare(Queue *queue, Songs *spare) {
  put_aside(queue, spare);
}

// Their keys are counted from 0, until they are in a queue.
Made made_of(const StreamTrack *const *tracks, size_t count, size_t start, const char *title, StreamId context, bool shuffle) {
  if (count > NOWHERE) count = NOWHERE;
  Songs *songs = songs_new(count + count / 4 + 16);
  for (size_t i = 0; i < count; i++) {
    songs->items[i] = (Entry){.track = aza_snap_hold(tracks[i]), .key = (uint32_t)i, .order = (uint32_t)i & NOWHERE};
  }
  songs->count = count;
  Made made = {.songs = songs, .spare = spare_for(count), .current = start < count ? start : less(count, 1), .shuffle = shuffle, .title = counted_text(title), .context = context};
  if (shuffle && count > 1) {
    // The song picked first, then the rest in any order.
    Entry first = songs->items[made.current];
    songs->items[made.current] = songs->items[0];
    songs->items[0] = first;
    made.current = 0;
    shuffle_items(songs->items + 1, count - 1);
  }
  return made;
}

static void give_keys(Queue *queue, Songs *songs) {
  for (size_t i = 0; i < songs->count; i++) songs->items[i].key += queue->next_key + 1;
  queue->next_key += (uint32_t)songs->count;
}

static void take_spare(Queue *queue, Made *made) {
  if (made->spare) put_aside(queue, made->spare);
}

void queue_set(Queue *queue, Made *made) {
  give_keys(queue, made->songs);
  leave_with(queue, queue->songs, 0, queue->songs->count);
  queue->songs = made->songs;
  take_spare(queue, made);
  aza_snap_drop(queue->title);
  queue->title = made->title;
  queue->context = made->context;
  queue->current = made->current;
  queue->shuffle = made->shuffle;
  queue->unsorted = false;
  queue->version++;
}

static void insert(Queue *queue, Made *made, size_t at) {
  Songs *new = made->songs;
  give_keys(queue, new);
  Entry *items = to_change(queue, new->count);
  memmove(items + at + new->count, items + at, (queue->songs->count - at) * sizeof(Entry));
  memcpy(items + at, new->items, new->count * sizeof(Entry));
  queue->songs->count += new->count;
  put_aside(queue, new);
  take_spare(queue, made);
  aza_snap_drop(made->title);
  queue->version++;
}

static void insert_added(Queue *queue, Made *made, size_t at) {
  for (size_t i = 0; i < made->songs->count; i++) {
    made->songs->items[i].user = true;
    made->songs->items[i].order = NOWHERE;
  }
  insert(queue, made, at);
}

void queue_play_next(Queue *queue, Made *made) {
  insert_added(queue, made, upcoming(queue->songs, queue->current));
}

void queue_play_later(Queue *queue, Made *made) {
  insert_added(queue, made, added_end(queue->songs, queue->current));
}

void queue_add_autoplay(Queue *queue, Made *made) {
  uint32_t from = 0;
  for (size_t i = 0; i < queue->songs->count; i++) {
    uint32_t order = queue->songs->items[i].order;
    if (order != NOWHERE && order >= from) from = order + 1;
  }
  for (size_t i = 0; i < made->songs->count; i++) {
    made->songs->items[i].autoplay = true;
    made->songs->items[i].order = (from + (uint32_t)i) & NOWHERE;
  }
  insert(queue, made, queue->songs->count);
}

// ---- changes --------------------------------------------------------------------------------------

// Takes out `count` from `at`. Their songs are put into `gone`.
static void take_range(Queue *queue, size_t at, size_t count, Gone *gone) {
  Entry *items = to_change(queue, 0);
  for (size_t i = 0; i < count; i++) gone->tracks[gone->count++] = items[at + i].track;
  Songs *songs = queue->songs;
  size_t behind = songs->count - at - count;
  songs->count -= count;
  // Whichever side is shorter closes the gap.
  if (at < behind) {
    memmove(items + count, items, at * sizeof(Entry));
    songs->items += count;
    songs->room -= count;
  } else {
    memmove(items + at, items + at + count, behind * sizeof(Entry));
  }
}

static void remove_few(Queue *queue, const uint64_t *keys, size_t count) {
  Gone *gone = gone_new(count);
  for (size_t i = 0; i < count; i++) {
    size_t at = queue_index(queue, keys[i]);
    if (at == QUEUE_NONE || at == queue->current) continue;
    take_range(queue, at, 1, gone);
    if (at < queue->current) queue->current--;
  }
  add_gone(queue, gone);
}

// Which they are is in a bit for each key there can be.
static void remove_many(Queue *queue, const uint64_t *keys, size_t count) {
  uint8_t *marked = AZA_ARRAY(uint8_t, queue->next_key / 8 + 1);
  for (size_t i = 0; i < count; i++) {
    if (keys[i] <= queue->next_key) marked[keys[i] / 8] |= (uint8_t)(1 << keys[i] % 8);
  }
  Gone *gone = gone_new(count < queue->songs->count ? count : queue->songs->count);
  Entry *items = to_change(queue, 0);
  size_t to = 0;
  size_t now = queue->current;
  for (size_t i = 0; i < queue->songs->count; i++) {
    uint32_t key = items[i].key;
    if (i == queue->current) {
      now = to;
    } else if (marked[key / 8] >> key % 8 & 1) {
      gone->tracks[gone->count++] = items[i].track;
      continue;
    }
    items[to++] = items[i];
  }
  queue->songs->count = to;
  queue->current = now;
  add_gone(queue, gone);
  free(marked);
}

void queue_remove(Queue *queue, const uint64_t *keys, size_t count) {
  (count <= 4 ? remove_few : remove_many)(queue, keys, count);
  queue->version++;
}

void queue_clear_added(Queue *queue) {
  size_t from = upcoming(queue->songs, queue->current);
  size_t to = added_end(queue->songs, queue->current);
  queue->version++;
  Songs *songs = queue->songs;
  size_t rest = songs->count - (to - from);
  if (to - from < MANY || !queue->spare || queue->spare->room < rest) {
    Gone *gone = gone_new(to - from);
    take_range(queue, from, to - from, gone);
    add_gone(queue, gone);
    return;
  }
  // The others move out instead.
  Songs *kept = queue->spare;
  queue->spare = NULL;
  memcpy(kept->items, songs->items, from * sizeof(Entry));
  memcpy(kept->items + from, songs->items + to, (songs->count - to) * sizeof(Entry));
  kept->count = rest;
  queue->songs = kept;
  leave_with(queue, songs, from, to - from);
}

void queue_move(Queue *queue, uint64_t key, uint64_t before) {
  size_t from = queue_index(queue, key);
  if (from == QUEUE_NONE || from <= queue->current) return;
  Entry *items = to_change(queue, 0);
  Entry one = items[from];
  size_t count = queue->songs->count - 1;
  size_t to = before && before != key ? queue_index(queue, before) : QUEUE_NONE;
  if (to == QUEUE_NONE) to = count;
  else if (to > from) to--;
  if (to <= queue->current) to = queue->current + 1;
  // As without it, then back in.
  if (to > from) memmove(items + from, items + from + 1, (to - from) * sizeof(Entry));
  else memmove(items + to + 1, items + to, (from - to) * sizeof(Entry));
  items[to] = one;
  // The end of the added ones, with this one not among them.
  size_t end = queue->current + 1;
  for (size_t i = end; i < count + 1 && (i == to || items[i].user); i++) end += i != to;
  items[to].user = to < end || (to == end && one.user);
  queue->version++;
}

// ---- order and none -------------------------------------------------------------------------------

static int by_order(const void *a, const void *b) {
  uint32_t x = ((const Entry *)a)->order;
  uint32_t y = ((const Entry *)b)->order;
  return x < y ? -1 : x > y;
}

// The songs after the added ones in any order; or back in their own, those left from where the current one is.
// Answers how many there are then; those that aren't left are behind them.
static size_t arrange(Entry *items, size_t count, size_t current, size_t start, bool shuffle) {
  if (start >= count) return count;
  if (shuffle) {
    shuffle_items(items + start, count - start);
    return count;
  }
  mergesort(items + start, count - start, sizeof(Entry), by_order);
  uint32_t now = items[current].order;
  if (now == NOWHERE) return count;
  size_t first = start;
  while (first < count && items[first].order <= now) first++;
  if (first == start) return count;
  // Those that were: to the end, to be let go of.
  size_t past = first - start;
  Entry *some = AZA_ARRAY(Entry, past);
  memcpy(some, items + start, past * sizeof(Entry));
  memmove(items + start, items + first, (count - first) * sizeof(Entry));
  memcpy(items + count - past, some, past * sizeof(Entry));
  free(some);
  return count - past;
}

static Gone *gone_behind(Songs *songs, size_t count) {
  if (count == songs->count) return NULL;
  Gone *gone = gone_new(songs->count - count);
  for (size_t i = count; i < songs->count; i++) gone->tracks[gone->count++] = songs->items[i].track;
  songs->count = count;
  return gone;
}

void queue_set_shuffle(Queue *queue, bool on) {
  if (on == queue->shuffle) return;
  queue->shuffle = on;
  queue->version++;
  size_t start = added_end(queue->songs, queue->current);
  size_t count = queue->songs->count;
  if (count - start > AT_ONCE || queue->unsorted) {
    queue->unsorted = true;
    return;
  }
  Entry *items = to_change(queue, 0);
  add_gone(queue, gone_behind(queue->songs, arrange(items, count, queue->current, start, on)));
}

Reading queue_read(Queue *queue) {
  queue->songs->readers++;
  queue->reading++;
  return (Reading){.songs = queue->songs, .current = queue->current, .shuffle = queue->shuffle, .version = queue->version};
}

void queue_read_done(Queue *queue, Reading *reading) {
  Songs *songs = reading->songs;
  songs->readers--;
  queue->reading--;
  if (songs != queue->songs && !songs->leaving) put_aside(queue, songs);
  reading->songs = NULL;
}

Sorted sorted_songs(const Reading *reading) {
  const Songs *songs = reading->songs;
  Songs *copy = songs_new(songs->room);
  memcpy(copy->items, songs->items, songs->count * sizeof(Entry));
  copy->count = songs->count;
  size_t count = arrange(copy->items, copy->count, reading->current, added_end(songs, reading->current), reading->shuffle);
  return (Sorted){.songs = copy, .gone = gone_behind(copy, count)};
}

bool queue_put_sorted(Queue *queue, const Reading *reading, Sorted *sorted) {
  if (queue->version != reading->version || queue->current != reading->current) return false;
  replace(queue, sorted->songs);
  add_gone(queue, sorted->gone);
  queue->unsorted = false;
  *sorted = (Sorted){0};
  return true;
}

// Only the memory: the songs in it are still the queue's.
void sorted_free(Sorted *sorted) {
  free(sorted->songs);
  free(sorted->gone);
}

// ---- as it's kept ---------------------------------------------------------------------------------

static void write_places(AzaJsonOut *out, const Songs *songs, const char *key, bool autoplay) {
  aza_json_key(out, key);
  aza_json_open_list(out);
  for (size_t i = 0; i < songs->count; i++) {
    if (autoplay ? songs->items[i].autoplay : songs->items[i].user) aza_json_put_uint(out, i);
  }
  aza_json_close_list(out);
}

void write_saved(AzaBuf *buf, const Reading *reading, bool repeat, const char *title, StreamId context) {
  const Songs *songs = reading->songs;
  AzaJsonOut out = {.buf = buf};
  aza_json_open(&out);
  aza_json_key(&out, "ids");
  aza_json_open_list(&out);
  for (size_t i = 0; i < songs->count; i++) aza_json_put_str(&out, stream_str(songs->items[i].track->id));
  aza_json_close_list(&out);
  aza_json_key(&out, "order");
  aza_json_open_list(&out);
  for (size_t i = 0; i < songs->count; i++) aza_json_put_uint(&out, songs->items[i].order == NOWHERE ? UINT32_MAX : songs->items[i].order);
  aza_json_close_list(&out);
  write_places(&out, songs, "user", false);
  write_places(&out, songs, "autoplay", true);
  aza_json_key(&out, "shuffle");
  aza_json_put_bool(&out, reading->shuffle);
  aza_json_key(&out, "repeat");
  aza_json_put_bool(&out, repeat);
  aza_json_key(&out, "context_title");
  aza_json_put_text(&out, title);
  aza_json_key(&out, "context_id");
  if (context) aza_json_put_str(&out, stream_str(context));
  else aza_json_put_null(&out);
  aza_json_close(&out);
}

// The numbers of a list go up: `at` is where among them it was.
static bool is_in(const AzaJson **at, uint64_t place) {
  while (*at && aza_json_int(*at, -1) < (int64_t)place) *at = (*at)->next;
  return *at && aza_json_int(*at, -1) == (int64_t)place;
}

bool made_from(AzaStr saved, size_t current, const StreamTrack *(*track)(void *context, StreamId id), void *context, Made *made) {
  AzaArena arena = {0};
  const AzaJson *json = aza_json_read(&arena, saved, NULL);
  const AzaJson *ids = aza_json_get(json, "ids");
  const AzaJson *order = aza_json_get(json, "order");
  const AzaJson *user = aza_json_get(json, "user");
  const AzaJson *autoplay = aza_json_get(json, "autoplay");
  bool good = aza_json_is(ids, AZA_LISTED) && aza_json_is(order, AZA_LISTED) && aza_json_is(user, AZA_LISTED) && aza_json_is(autoplay, AZA_LISTED);
  if (!good || ids->count > NOWHERE) {
    aza_arena_free(&arena);
    return false;
  }
  Songs *songs = songs_new(ids->count + ids->count / 4 + 16);
  const AzaJson *place = order->first;
  const AzaJson *next_user = user->first;
  const AzaJson *next_autoplay = autoplay->first;
  size_t now = 0;
  uint32_t i = 0;
  AZA_EACH(id, ids) {
    if (i == current) now = songs->count;
    const StreamTrack *found = track(context, stream_id_str(aza_json_str(id)));
    int64_t said = place ? aza_json_int(place, i) : i;
    if (found) {
      songs->items[songs->count] = (Entry){
          .track = found,
          .key = (uint32_t)songs->count,
          .order = said < 0 || said >= NOWHERE ? NOWHERE : (uint32_t)said & NOWHERE,
          .user = is_in(&next_user, i),
          .autoplay = is_in(&next_autoplay, i),
      };
      songs->count++;
    }
    if (place) place = place->next;
    i++;
  }
  AzaStr title = aza_json_str(aza_json_get(json, "context_title"));
  *made = (Made){
      .songs = songs,
      .spare = spare_for(songs->count),
      .current = now < songs->count ? now : less(songs->count, 1),
      .shuffle = aza_json_true(aza_json_get(json, "shuffle")),
      .repeat = aza_json_true(aza_json_get(json, "repeat")),
      .title = counted_text(title.at),
      .context = stream_id_str(aza_json_str(aza_json_get(json, "context_id"))),
  };
  aza_arena_free(&arena);
  return true;
}

// ---- as it's shown --------------------------------------------------------------------------------

static void show(StreamQueue *shown, AzaArena *arena, const Songs *songs, size_t from, size_t to, int autoplay, const StreamQueued **out, uint32_t *count) {
  size_t most = 0;
  size_t limit = autoplay < 0 ? to - from : SHOWN;
  for (size_t i = from; i < to && most < limit; i++) most += autoplay < 0 || songs->items[i].autoplay == (uint32_t)autoplay;
  if (most == 0) return;
  StreamQueued *all = AZA_PUTS(arena, StreamQueued, most);
  uint32_t n = 0;
  for (size_t i = from; i < to && n < most; i++) {
    const Entry *entry = &songs->items[i];
    if (autoplay >= 0 && entry->autoplay != (uint32_t)autoplay) continue;
    all[n++] = (StreamQueued){.key = entry->key, .track = entry->track};
    aza_snap_also(shown, aza_snap_hold(entry->track));
  }
  *out = all;
  *count = n;
}

const StreamQueue *make_shown(const Reading *reading, const char *title) {
  const Songs *songs = reading->songs;
  AzaArena *arena = NULL;
  StreamQueue *shown = aza_snap_with_arena(sizeof(StreamQueue), &arena);
  size_t from = upcoming(songs, reading->current);
  size_t end = added_end(songs, reading->current);
  show(shown, arena, songs, from, end, -1, &shown->up_next, &shown->up_next_count);
  show(shown, arena, songs, end, songs->count, 0, &shown->context, &shown->context_count);
  show(shown, arena, songs, end, songs->count, 1, &shown->autoplay, &shown->autoplay_count);
  shown->context_title = title;
  aza_snap_also(shown, aza_snap_hold(title));
  return shown;
}
