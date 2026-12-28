// What the library says, looked at each frame. Everything here is a snapshot the core made: looking costs an atomic load.
#include "app.h"

const char LIST_UPLOADS[] = "list:uploads", LIST_DOWNLOADED[] = "list:downloaded", LIST_HISTORY[] = "list:history";

// ---- pages and their songs. Lately opened ones stay open, so that going back to one shows it whole.

enum { FEEDS = 64 };
static Feed feeds[FEEDS];
static uint32_t frame_no;
static const StreamPage *podcast(const Feed *f) { return f->page && f->page->item.kind == STREAM_SHOW ? f->page : NULL; }

static StreamList list_of(StreamId id) {
  if (id == stream_id(LIST_UPLOADS)) return (StreamList){.kind = STREAM_UPLOADS};
  if (id == stream_id(LIST_DOWNLOADED)) return (StreamList){.kind = STREAM_DOWNLOADED};
  return stream_songs_of(id);
}
StreamList feed_list(const Feed *f) { return list_of(f->id); }
StreamOrder feed_order(const Feed *f) { return (StreamOrder){.sort = f->sort, .reversed = f->reversed, .find = *f->find ? f->find : NULL}; }

// ---- the app's own preferences, as JSON

static bool preference(const char *key, char *out, size_t n) {
  const StreamPreferences *p = stream_preferences(core);
  bool there = false;
  for (uint32_t i = 0; p && i < p->app_count && !there; i++)
    if (!strcmp(p->app[i].key, key)) there = snprintf(out, n, "%s", p->app[i].json) > 0;
  stream_release(p);
  return there;
}
bool preference_text(const char *key, char *out, size_t n) {
  char json[128];
  if (!preference(key, json, sizeof json) || *json != '"') return false;
  json[strcspn(json + 1, "\"") + 1] = 0;
  snprintf(out, n, "%s", json + 1);
  return true;
}
bool preference_on(const char *key, bool otherwise) {
  char json[16];
  return preference(key, json, sizeof json) ? !strcmp(json, "true") || !strcmp(json, "1") : otherwise;
}

// How a list is sorted is kept for its kind: every playlist, every album, every artist, your files, what is downloaded.
static const char *sort_kind(StreamId id) {
  if (id == stream_id(LIST_UPLOADS)) return "Uploads";
  if (id == stream_id(LIST_DOWNLOADED)) return "Downloaded";
  StreamKind k = stream_kind_of(id);
  return k == STREAM_ALBUM ? "album" : k == STREAM_ARTIST ? "artist" : "playlist";
}
static const char *const sorts[] = {"playlist", "title", "artist", "album", "length"};
static void sort_as_left(Feed *f) {
  char key[64], text[32];
  snprintf(key, sizeof key, "%sSort", sort_kind(f->id));
  if (preference_text(key, text, sizeof text))
    for (int i = 0; i < 5; i++)
      if (!strcmp(text, sorts[i])) f->sort = (StreamSort)i;
  strcat(key, "Reversed");
  f->reversed = preference_on(key, false);
}
void sort_feed(Feed *f, StreamSort s) {
  f->editing = false;                                         // songs are only moved in their own order
  f->reversed = f->sort == s ? !f->reversed : false;
  f->sort = s;
  picked_clear(f);
  stream_songs_reorder(f->songs_feed, feed_order(f));
  char key[64], json[32];
  snprintf(key, sizeof key, "%sSort", sort_kind(f->id));
  snprintf(json, sizeof json, "\"%s\"", sorts[s]);
  stream_set_app_preference(core, key, json);
  strcat(key, "Reversed");
  stream_set_app_preference(core, key, f->reversed ? "true" : "false");
}
void feed_find(Feed *f, const char *words) {
  if (!strcmp(f->find, words)) return;
  copy_text(f->find, sizeof f->find, words);
  f->editing = false;
  picked_clear(f);
  stream_songs_reorder(f->songs_feed, feed_order(f));
}

static void feed_close(Feed *f) {
  if (!f->id) return;
  stream_release(f->page);
  stream_release(f->rows);
  if (f->head_feed) stream_page_close(f->head_feed);
  stream_songs_close(f->songs_feed);
  free(f->picked);
  *f = (Feed){};
}

static struct { StreamId list; uint64_t key; int n, to; float y, from, h, scrolled; bool on; } carried;   // a song on its way to another place in its playlist
static void pick(Feed *f, int i, bool on_);
static int place_of(const StreamRows *rows, uint64_t key, int near) {
  if (rows && near >= 0 && near < (int)rows->count && rows->rows[near].key == key) return near;   // most often nothing moved
  for (uint32_t i = 0; rows && i < rows->count; i++)
    if (rows->rows[i].key == key) return (int)i;
  return -1;
}
// The list is another: what was picked still is, wherever it stands now, and so is what is in the hand.
static void rows_moved(Feed *f, const StreamRows *was) {
  int n = 0, anchor = was && f->anchor >= 0 && f->anchor < (int)was->count ? place_of(f->rows, was->rows[f->anchor].key, f->anchor) : -1;
  int *places = NULL;
  if (f->picked_n && was && f->rows && f->rows->count) {      // each is looked up, not looked for: there can be very many
    uint32_t room = 16;
    while (room < f->rows->count * 2) room *= 2;
    int *at = calloc(room, sizeof *at);                       // the place and one, by its key
    places = malloc(sizeof *places * (f->picked_n + 1));
    for (uint32_t i = 0; i < f->rows->count; i++) {
      uint32_t k = (uint32_t)(f->rows->rows[i].key * 0x9E3779B97F4A7C15 >> 32) & (room - 1);
      while (at[k]) k = (k + 1) & (room - 1);
      at[k] = (int)i + 1;
    }
    for (int i = 0; i < f->picked_room && i < (int)was->count && n < f->picked_n; i++) {
      if (!f->picked[i]) continue;
      uint32_t k = (uint32_t)(was->rows[i].key * 0x9E3779B97F4A7C15 >> 32) & (room - 1);
      while (at[k] && f->rows->rows[at[k] - 1].key != was->rows[i].key) k = (k + 1) & (room - 1);
      if (at[k]) places[n++] = at[k] - 1;
    }
    free(at);
  }
  picked_clear(f);
  for (int i = 0; i < n; i++) pick(f, places[i], true);
  free(places);
  f->anchor = anchor;
  if (!carried.on || carried.list != f->id) return;
  int was_at = carried.n;
  carried.n = place_of(f->rows, carried.key, carried.n);
  carried.from += (carried.n - was_at) * carried.h;             // it stays under the finger
  if (carried.n < 0) carried.on = false;
}

static void feed_look(Feed *f) {
  if (f->head_feed) {
    uint64_t at = stream_page_generation(f->head_feed);
    if (at != f->head_at || !f->page) {
      f->head_at = at;
      stream_release(f->page);
      f->page = stream_page(f->head_feed);
    }
  }
  uint64_t at = stream_songs_generation(f->songs_feed);
  if (at != f->songs_at || !f->rows) {
    f->songs_at = at;
    const StreamRows *was = f->rows;
    f->rows = stream_songs(f->songs_feed);
    rows_moved(f, was);
    stream_release(was);
  }
}

// What couldn't be asked for again only matters while there is nothing to show.
static void refreshed(void *id, const StreamAnswer *a) {
  for (Feed *f = feeds; f < feeds + FEEDS; f++) {
    if (f->id != (StreamId)(uintptr_t)id) continue;
    snprintf(f->problem, sizeof f->problem, "%s", a->error == STREAM_OK ? "" : *a->message ? a->message : "That isn’t there any more");
    f->no_spotify = a->error == STREAM_NOT_SIGNED_IN;
  }
}
void feed_again(Feed *f) {
  *f->problem = 0;
  if (f->head_feed) stream_page_refresh(f->head_feed, refreshed, (void *)(uintptr_t)f->id);
}

Feed *feed(StreamId id) {
  Feed *free_ = NULL;
  for (Feed *f = feeds; f < feeds + FEEDS; f++) {
    if (f->id == id) {
      if (f->seen != frame_no) feed_look(f);
      f->seen = frame_no;
      return f;
    }
    if (!f->uses && (!f->id || f->seen + 1 < frame_no) && (!free_ || f->seen < free_->seen)) free_ = f;
  }
  Feed *f = free_ ? free_ : feeds;
  feed_close(f);
  *f = (Feed){.id = id, .seen = frame_no, .anchor = -1};
  sort_as_left(f);
  StreamList list = list_of(id);
  if (list.kind == STREAM_SONGS_OF) {
    f->head_feed = stream_page_open(core, id);
    feed_again(f);
  }
  f->songs_feed = stream_songs_open(core, list, feed_order(f));
  feed_look(f);
  return f;
}
void feed_keep(Feed *f) { f->uses++; }
void feed_let_go(Feed *f) {
  if (f->uses) f->uses--;
}
void feeds_frame(void) { frame_no++; }
void feeds_close(void) {
  for (Feed *f = feeds; f < feeds + FEEDS; f++) feed_close(f);
}

int feed_count(const Feed *f) {
  if (podcast(f)) return f->page->episode_count;
  int n = f->rows ? (int)f->rows->count : f->page ? (int)f->page->songs : 0;
  return f->page && f->page->item.kind == STREAM_ARTIST && n > 10 ? 10 : n;   // the ones people play
}
const StreamTrack *feed_track(const Feed *f, int i) {
  if (podcast(f)) return i < (int)f->page->episode_count ? f->page->episodes[i].track : NULL;
  return f->rows && i < (int)f->rows->count ? f->rows->rows[i].track : NULL;
}

void play_row(Feed *f, int i) {
  const StreamTrack *t = feed_track(f, i);
  if (!t) return;
  const StreamPlayer *p = stream_player(core);
  bool this_one = p && p->track && p->track->id == t->id && p->context_id == f->id;
  stream_release(p);
  if (this_one) return stream_toggle(core);
  const StreamItem *from = f->page ? &f->page->item : NULL;
  if (podcast(f)) stream_play(core, stream_these(&t->id, 1), (StreamOrder){}, 0, from, false, answered, NULL);
  else stream_play(core, feed_list(f), feed_order(f), f->rows->rows[i].key, from, false, answered, NULL);
}

// ---- song rows

float row_height(RowLook look) { return look == ROW_EPISODE ? 116 : look == ROW_COVER ? on.wide ? 54 : 60 : look == ROW_TABLE ? 44 : on.wide ? 40 : 50; }

RowLook row_look(const Feed *f, float w) {
  if (podcast(f)) return ROW_EPISODE;
  if (stream_kind_of(f->id) == STREAM_ALBUM) return ROW_NUMBER;
  if (stream_kind_of(f->id) == STREAM_ARTIST) return ROW_COVER;
  return on.wide && w > 620 ? ROW_TABLE : ROW_COVER;
}

// Three bars on waves of their own. How loud the song is sets how far they go, and its beats kick them.
void dancing(float x, float y, Color c, bool playing) {
  static const float speeds[] = {1, 1.43f, .79f}, offsets[] = {0, 2.1f, 4.3f}, kicks[] = {.8f, 1, .65f}, rest[] = {.36f, .62f, .48f};
  const Heard *h = playing ? hear() : NULL;
  for (int i = 0; i < 3; i++) {
    float k = rest[i];
    if (h) {
      float p = h->flow * 2.6f * speeds[i] + offsets[i], wave = .5f + .3f * sinf(p) + .2f * sinf(p * 2.37f + offsets[i] * 1.7f);
      k = .26f + .74f * fminf(h->energy * (.35f + .65f * wave) + .4f * h->kick * kicks[i], 1);
    }
    float high = 13 * k;
    az_fill((Rect){x - 7 + i * 5.5f, y + 6 - high, 3, high}, 1.5f, c);
  }
  if (playing) on.slow = true;
}

// ---- picking rows, in a window

void picked_clear(Feed *f) {
  if (f->picked_n) memset(f->picked, 0, f->picked_room);
  f->picked_n = 0;
  f->anchor = -1;
}
bool row_picked(const Feed *f, int i) { return i >= 0 && f->picked_n && i < f->picked_room && f->picked[i]; }
static void pick(Feed *f, int i, bool on_) {
  int n = feed_count(f);
  if (i < 0 || i >= n) return;
  if (f->picked_room < n) {
    f->picked = realloc(f->picked, n);
    memset(f->picked + f->picked_room, 0, n - f->picked_room);
    f->picked_room = n;
  }
  f->picked_n += on_ - f->picked[i];
  f->picked[i] = on_;
}
void pick_to(Feed *f, int i) {                                // from where the pick began
  int from = f->anchor < 0 ? i : f->anchor;
  picked_clear(f);
  for (int k = from < i ? from : i; k <= (from < i ? i : from); k++) pick(f, k, true);
  f->anchor = from;
  f->reach = i;
}
void pick_only(Feed *f, int i) {
  picked_clear(f);
  pick(f, i, true);
  f->anchor = f->reach = i;
}
void press_row(Feed *f, int i) {
  if (!on.wide || podcast(f) || !(az_shift || az_command)) {
    picked_clear(f);
    f->anchor = f->reach = i;
    return play_row(f, i);
  }
  int from = f->anchor < 0 ? i : f->anchor;
  if (az_command) pick(f, i, !row_picked(f, i));
  else {
    picked_clear(f);
    for (int k = from < i ? from : i; k <= (from < i ? i : from); k++) pick(f, k, true);
  }
  f->anchor = az_command ? i : from;
}

static StreamId *chosen_ids;
static uint32_t gather(Feed *f, bool keys) {
  uint32_t n = 0;
  chosen_ids = realloc(chosen_ids, sizeof(StreamId) * (f->picked_n + 1));
  for (int i = 0; f->rows && i < f->picked_room && i < (int)f->rows->count; i++)
    if (f->picked[i]) chosen_ids[n++] = keys ? f->rows->rows[i].key : f->rows->rows[i].track->id;
  return n;
}
StreamList picked_songs(Feed *f, int i) {
  if (row_picked(f, i)) {
    uint32_t n = gather(f, false);
    return stream_these(chosen_ids, n);
  }
  static StreamId one;
  const StreamTrack *t = feed_track(f, i);
  one = t ? t->id : 0;
  return stream_these(&one, t != NULL);
}
void take_out(StreamId playlist, const StreamId *keys, uint32_t n) {
  char what[48];
  if (!n) return;
  snprintf(what, sizeof what, n == 1 ? "Removed 1 song" : "Removed %u songs", n);
  stream_remove_songs(core, playlist, keys, n);
  say_undo(what);
}
void take_out_picked(Feed *f, int i) {
  if (!f->page || !f->page->yours || !f->rows) return;
  if (row_picked(f, i) || (i < 0 && f->picked_n)) {
    uint32_t n = gather(f, true);
    take_out(f->id, chosen_ids, n);
  } else if (i >= 0 && i < (int)f->rows->count) take_out(f->id, &f->rows->rows[i].key, 1);
  picked_clear(f);
}

// Copied songs are links or names on the clipboard, for anywhere else, and themselves in one of your playlists.
static bool copy(Feed *f) {
  if (!f->picked_n || !f->rows) return false;
  size_t room_ = 1, at = 0;
  const StreamTrack *only = NULL;
  for (int i = 0; i < f->picked_room && i < (int)f->rows->count; i++)
    if (f->picked[i]) only = f->rows->rows[i].track, room_ += strlen(only->title) + strlen(only->artist) + 80;
  char *text = malloc(room_), said[256];
  *text = 0;
  for (int i = 0; i < f->picked_room && i < (int)f->rows->count; i++) {
    if (!f->picked[i]) continue;
    const StreamTrack *t = f->rows->rows[i].track;
    const char *id = stream_text(t->id);
    if (!strncmp(id, "spotify:track:", 14)) at += snprintf(text + at, room_ - at, "%shttps://open.spotify.com/track/%s", at ? "\n" : "", id + 14);
    else at += snprintf(text + at, room_ - at, "%s%s — %s", at ? "\n" : "", t->title, t->artist);
  }
  copied_songs(text, picked_songs(f, f->picked_n ? (int)((uint8_t *)memchr(f->picked, 1, f->picked_room) - f->picked) : 0));
  host.wish(UI_COPY, text);
  free(text);
  if (f->picked_n == 1) snprintf(said, sizeof said, "Copied “%s”", only->title);
  else snprintf(said, sizeof said, "Copied %d songs", f->picked_n);
  say(said);
  return true;
}
bool edit_key(Feed *f, int key) {
  if (!f || podcast(f)) return false;
  switch (key) {
  case 'a':
    for (int i = 0; i < feed_count(f); i++) pick(f, i, true);
    return true;
  case 'c': return copy(f);
  case 'x':
    if (!copy(f)) return false;
    take_out_picked(f, -1);
    return true;
  case 'v':
    if (!f->page || !f->page->yours) return say("Paste songs into one of your playlists"), true;
    pasting = f->id;
    host.wish(UI_PASTE, NULL);
    return true;
  case 127:
    if (!f->picked_n || !f->page || !f->page->yours) return false;
    take_out_picked(f, -1);
    return true;
  }
  return false;
}

// ---- a row pulled to the side, on a phone

struct Swipe swipe = {.n = -1};
static Spring pulled = {};
static const float FAR = 76;
uint64_t shelf_key(int n);
// Which song a row is. When it is another all at once, because the list changed, the finger has nothing on it any more.
uint64_t thing_key(int what, int n) {
  if (what == H_JUMP || what == H_TAKE_OUT) return queue_key(n);
  if (what == H_ITEM || what == H_ITEM_PLAY) return shelf_key(n);
  if (what == H_LINE) {
    const StreamPlayer *p = stream_player(core);
    StreamId id = p && p->track ? p->track->id : 0;
    stream_release(p);
    return id;
  }
  if (what == H_RELEASE) {
    const StreamItem *it = page_release_item(n);
    return it ? it->id : 0;
  }
  Feed *f = what == H_ROW || what == H_ROW_MORE || what == H_ROW_NEXT || what == H_SONG_OUT ? page_feed() : NULL;
  if (f && f->rows) return n < (int)f->rows->count ? f->rows->rows[n].key : 0;
  const StreamItem *it = what == H_FOUND || what == H_FORGET ? search_item(n) : NULL;
  const StreamTrack *t = f ? feed_track(f, n) : NULL;
  return it ? it->id : t ? t->id : 0;
}
static bool swipe_lost(void) {
  if (!swipe.lost && thing_key(swipe.what, swipe.n) != swipe.key) swipe.lost = true, swipe.at = 0;
  return swipe.lost;
}
void swipe_drag(AzHot h, float dx, bool out, uint64_t touched) {
  if (swipe.n != h.n || swipe.what != h.what) swipe = (struct Swipe){.what = h.what, .n = h.n, .out = out, .key = touched};
  if (swipe_lost()) return;
  bool was = fabsf(swipe.at) > FAR;
  swipe.at += dx * (was && swipe.at * dx > 0 ? .4f : 1);
  if (!out) swipe.at = fmaxf(swipe.at, 0);
  if (was != (fabsf(swipe.at) > FAR)) host.wish(UI_FELT, NULL);
  pulled = (Spring){swipe.at, 0, 0};
}
void swipe_drop(bool gone) {
  if (swipe.n < 0 || swipe.what < 0) return;
  if (!swipe_lost() && !gone && fabsf(swipe.at) > FAR) swiped(swipe.what, swipe.n, swipe.at > 0);
  pulled = (Spring){swipe.at, 0, 0};
  swipe.what = -swipe.what;                                   // let go
}
bool swipe_step(float dt) {
  if (swipe.n >= 0 && swipe.what > 0) swipe_lost();
  if (swipe.n < 0 || swipe.what > 0) return swipe.n >= 0;
  bool moving = az_spring(&pulled, dt, .30f, 0);
  swipe.at = pulled.at;
  if (!moving) swipe = (struct Swipe){.n = -1};
  return moving;
}
float swipe_draw(int what, int n, Rect r) {
  if (swipe.n != n || abs(swipe.what) != what || fabsf(swipe.at) < .5f) return 0;
  bool far = fabsf(swipe.at) > FAR, next = swipe.at > 0;
  Color c = next ? WHITE : RED;
  Rect box = {next ? r.x + 6 : r.x + r.w + swipe.at + 6, r.y + 3, fabsf(swipe.at) - 12, r.h - 6};
  if (box.w < 4) return swipe.at;
  az_fill(box, fminf(14, box.w / 2), fade(c, far ? 1 : .22f));
  if (box.w > 34) az_icon(next ? AZ_FIRST : AZ_CLEAR, box.x + box.w / 2, r.y + r.h / 2, 18, far && next ? BLACK : WHITE);
  return swipe.at;
}

// On an album only who else is on a song needs saying.
static const char *guests(const char *all, const char *owner) {
  size_t n = strlen(owner);
  if (strncmp(all, owner, n)) return all;
  return !strncmp(all + n, ", ", 2) ? all + n + 2 : !strncmp(all + n, " feat. ", 7) ? all + n + 1 : all;
}

// A song that is carried to another place in its playlist. The others make way.
int song_in_hand(const Feed *f) { return carried.on && carried.list == f->id && carried.n < feed_count((Feed *)f) ? carried.n : -1; }
// Songs of a playlist of yours, in their own order, all of them.
bool song_can_move(const Feed *f) { return f && f->page && f->page->yours && f->rows && f->sort == STREAM_OWN_ORDER && !f->reversed && !*f->find; }
int song_goes_to(void) { return carried.on ? carried.to : -1; }
static float carried_to(Feed *f) {                             // how far it is from where it stood
  float gone = carried.y - carried.from + (page_scroll() ? page_scroll()->at - carried.scrolled : 0);   // the list may be scrolled under it
  if (f && carried.h > 0) carried.to = (int)clampf(carried.n + roundf(gone / carried.h), 0, feed_count(f) - 1);
  return gone;
}
void song_grip(Feed *f, AzPhase phase, int n, float y, float high) {
  if (phase == AZ_TOUCH && f) carried = (typeof(carried)){.list = f->id, .key = f->rows && n < (int)f->rows->count ? f->rows->rows[n].key : 0, .n = n, .to = n, .y = y, .from = y, .h = high, .scrolled = page_scroll() ? page_scroll()->at : 0, .on = true};
  carried.y = y;
  carried_to(f);
  if (phase < AZ_UP || !carried.on) return;
  carried.on = false;
  if (phase != AZ_UP || !f || f->id != carried.list || !f->rows || carried.to == carried.n) return;
  int count = (int)f->rows->count, before = carried.to > carried.n ? carried.to + 1 : carried.to;
  if (carried.n < count) stream_move_song(core, f->id, f->rows->rows[carried.n].key, before < count ? f->rows->rows[before].key : 0);
}

void day_text(char out[32], const char *released) {     // "Today", "3 Nov", "3 Nov 2024"; sometimes only a year or a month is known
  static const char *months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  int y = 0, m = 0, d = 0, n = sscanf(released, "%d-%d-%d", &y, &m, &d);
  time_t now = time(NULL), before = now - 86400;
  struct tm today, yesterday;
  localtime_r(&now, &today);
  localtime_r(&before, &yesterday);
  if (n < 3 || m < 1 || m > 12) snprintf(out, 32, "%s", released);
  else if (y == today.tm_year + 1900 && m == today.tm_mon + 1 && d == today.tm_mday) snprintf(out, 32, "Today");
  else if (y == yesterday.tm_year + 1900 && m == yesterday.tm_mon + 1 && d == yesterday.tm_mday) snprintf(out, 32, "Yesterday");
  else if (y == today.tm_year + 1900) snprintf(out, 32, "%d %s", d, months[m - 1]);
  else snprintf(out, 32, "%d %s %d", d, months[m - 1], y);
}
static void minutes_text(char out[32], uint32_t ms) {
  int m = (int)fmaxf(1, roundf(ms / 60000.f));
  if (m >= 60) snprintf(out, 32, "%d hr %d min", m / 60, m % 60);
  else snprintf(out, 32, "%d min", m);
}

// An episode: when, what it is about, and how much of it is left.
static void episode_row(Feed *f, int i, Rect r, float alpha) {
  const StreamEpisode *e = f->page->episodes + i;
  const StreamTrack *t = e->track;
  const StreamPlayer *p = stream_player(core);
  bool heard_ = p && p->track && p->track->id == t->id, playing = heard_ && p->status == STREAM_PLAYING;
  stream_release(p);
  if (alpha > .9f) az_hot(r, H_ROW, i, t->title);
  bool picked = row_picked(f, i);
  float in = az_press(H_ROW, i);
  if (picked || az_over(r) || in > 0) az_fill((Rect){r.x + 4, r.y + 2, r.w - 8, r.h - 4}, 12, fade(WHITE, (picked ? .14f : fmaxf(az_over(r) ? .06f : 0, .11f * in)) * alpha));
  float x = r.x + 20, w = r.w - 40, y = r.y;
  char when[32], left[40], long_[32], line[96];
  day_text(when, e->released);
  minutes_text(long_, t->duration_ms - (e->resume_ms < t->duration_ms ? e->resume_ms : 0));
  bool begun = e->resume_ms && !e->played;
  snprintf(left, sizeof left, begun ? "%s left" : "%s", long_);
  snprintf(line, sizeof line, "%s  ·  %s", when, e->played ? "Played" : left);
  if (playing) dancing(x + 7, y + 20, fade(WHITE, alpha), true);
  float lx = playing ? x + 24 : x, wide = az_text(lx, y + 24, line, type(12.5f, 480, .50f * alpha));
  if (begun) {
    az_fill((Rect){lx + wide + 12, y + 18, 48, 3}, 1.5f, fade(WHITE, .18f * alpha));
    az_fill((Rect){lx + wide + 12, y + 18, 48 * clampf(e->resume_ms / fmaxf(t->duration_ms, 1), .04f, 1), 3}, 1.5f, fade(WHITE, .85f * alpha));
  }
  TextStyle name = type(16, heard_ ? 660 : 580, alpha);
  name.color = fade(WHITE, (e->played && !heard_ ? .55f : 1) * alpha);
  az_text(x, y + 47, t->title, within(name, w));
  az_clip((Rect){r.x, y + 52, r.w, 42});
  paragraph(x, y + 68, w, e->description, type(13.5f, 420, .50f * alpha), 18, true);
  az_unclip();
}

static bool row_lit(int i) { return !on.wide || az_under_mouse(H_ROW, i) || az_under_mouse(H_ROW_MORE, i) || az_under_mouse(H_ROW_NEXT, i); }
void song_row(Feed *f, int i, float x, float w, float mid, float alpha, RowLook look) {
  if (look == ROW_EPISODE) return episode_row(f, i, (Rect){x, mid - row_height(look) / 2, w, row_height(look)}, alpha);
  const StreamTrack *t = feed_track(f, i);
  float h = row_height(look);
  Rect r = {x, mid - h / 2, w, h};
  if (!t) return;
  bool editing = f->editing && f->rows;
  if (carried.on && carried.list == f->id) {
    carried.h = h;
    float gone = carried_to(f);
    int to = carried.to;
    if (i == carried.n) mid += gone;
    else if (i > carried.n && i <= to) mid -= h;
    else if (i < carried.n && i >= to) mid += h;
    r.y = mid - h / 2;
    if (i == carried.n) az_fill((Rect){x + 4, r.y, w - 8, h}, 12, (Color){.20f, .20f, .22f, alpha});
    on.moving = true;
  }
  if (!editing && alpha > .9f) az_hot(r, H_ROW, i, t->title);
  x += swipe_draw(H_ROW, i, r);
  const StreamPlayer *p = stream_player(core);
  bool heard = p && p->track && p->track->id == t->id, playing = heard && p->status == STREAM_PLAYING;
  stream_release(p);
  bool lit = row_lit(i) && az_over(r), down = az_pressed(H_ROW, i);
  float in = az_press(H_ROW, i);
  if ((lit && on.wide) || down) about_to(t->id, down);
  if (row_picked(f, i)) az_fill((Rect){x + 4, r.y + 1, w - 8, h - 2}, h / 2, fade(WHITE, .17f * alpha));
  else if (lit || in > 0) az_fill((Rect){x + 4, r.y + 1, w - 8, h - 2}, 10, fade(WHITE, fmaxf(lit ? .065f : 0, .11f * in) * alpha));
  float left = x + 20, right = x + w - 20, title = heard ? 680 : 480;
  char text[24];

  // What is on the left: its number, or its cover.
  if (look == ROW_NUMBER) {
    if (heard) dancing(left + 9, mid, fade(WHITE, alpha), playing);
    else if (lit && on.wide) az_icon(AZ_PLAY, left + 9, mid, 12, fade(WHITE, .9f * alpha));
    else {
      snprintf(text, sizeof text, "%d", t->track_number ? t->track_number : i + 1);
      az_text(left + 9, mid + 5, text, in_middle(numbers(type(14, 450, .38f * alpha))));
    }
    left += 38;
  } else {
    float s = look == ROW_TABLE ? 32 : 44;
    cover_flat((Rect){left, mid - s / 2, s, s}, 4, art_of_song(t), alpha, AZ_NOTE);
    if (heard) {
      az_fill((Rect){left, mid - s / 2, s, s}, 4, fade(BLACK, .55f * alpha));
      dancing(left + s / 2, mid, fade(WHITE, alpha), playing);
    }
    left += s + 14;
  }

  // What is on the right: how long it is, and whether it is on this device.
  clock_text(text, t->duration_ms / 1000.f);
  if (editing) {
    az_icon(AZ_GRIP, right - 6, mid, 15, fade(WHITE, (az_under_mouse(H_SONG_GRIP, i) ? .9f : .5f) * alpha));
    az_icon(AZ_CLEAR, right - 46, mid, 11 * (1 - .2f * az_press(H_SONG_OUT, i)), fade(WHITE, (az_under_mouse(H_SONG_OUT, i) ? .9f : .5f) * alpha));
    az_hot((Rect){right - 24, r.y, 44, h}, H_SONG_GRIP, i, "Move");
    az_hot((Rect){right - 66, r.y, 40, h}, H_SONG_OUT, i, "Remove from playlist");
    right -= 24;
  } else if (on.wide && lit) {
    Rect more = {right - 34, mid - 16, 40, 32};
    az_icon(AZ_MORE, right - 12, mid, 15, fade(WHITE, (az_over(more) ? 1 : .6f) * alpha));
    az_hot(more, H_ROW_MORE, i, "More");
    Rect next = {right - 74, mid - 16, 38, 32};
    az_icon(AZ_FIRST, right - 54, mid, 14, fade(WHITE, (az_over(next) ? 1 : .6f) * alpha));
    az_hot(next, H_ROW_NEXT, i, "Play next");
    if (look != ROW_TABLE) right -= 40;
  } else az_text(right, mid + 5, text, at_right(numbers(type(13.5f, 420, .40f * alpha))));
  right -= 52;
  float coming = stream_download_of(core, t->id);
  if (coming == 0) {
    for (int d = 0; d < 3; d++) az_fill((Rect){right - 16 + d * 6, mid - 1.5f, 3, 3}, 1.5f, fade(WHITE, .34f * alpha));
    right -= 28;
  } else if (coming > 0) {
    az_fill((Rect){right - 18, mid - 1.5f, 18, 3}, 1.5f, fade(WHITE, .18f * alpha));
    az_fill((Rect){right - 18, mid - 1.5f, 18 * clampf(coming, 0, 1), 3}, 1.5f, fade(WHITE, .9f * alpha));
    right -= 28;
  } else if (t->downloaded) {
    az_icon(AZ_SAVED, right - 6, mid, 12, fade(WHITE, .34f * alpha));
    right -= 24;
  }

  // Its name, and whose it is.
  TextStyle name = type(on.wide ? 15 : 16.5f, title, alpha);
  name.color = fade(WHITE, (heard ? 1 : .88f) * alpha);
  const char *owner = f->page && f->page->item.kind == STREAM_ALBUM ? f->page->by.name : "";
  bool guest = look == ROW_NUMBER && owner && *owner && strcmp(owner, t->artist);
  if (look == ROW_TABLE) {
    float end = x + w - 20 - 52, room_ = end - left, a = room_ * .42f, b = room_ * .28f;
    az_text(left, mid + 5, t->title, within(name, a - 16));
    az_text(left + a, mid + 5, who(t), within(type(14, 430, .56f * alpha), b - 16));
    az_text(left + a + b, mid + 5, t->album, within(type(14, 430, .56f * alpha), right - left - a - b - 8));
  } else if (look == ROW_COVER || (guest && !on.wide)) {
    az_text(left, mid - 3, t->title, within(name, right - left));
    az_text(left, mid + 15, look == ROW_NUMBER ? guests(t->artist, owner) : who(t), within(type(13.5f, 430, .52f * alpha), right - left));
  } else {
    float wide = az_text(left, mid + 5.5f, t->title, within(name, right - left));
    if (guest && right - left - wide > 90) az_text(left + wide + 10, mid + 5.5f, guests(t->artist, owner), within(type(13.5f, 420, .40f * alpha), right - left - wide - 10));
  }
}

// ---- the shelf: pinned, then what those you follow just brought out, then played lately, then every playlist and album, once each

enum { MOST = SHELF, NEWEST = 4, FRESH = 8 };
static StreamShelf *playlists, *albums, *uploads;
static const StreamItems *lists[3];
static const StreamHome *home;
static uint64_t lists_at[3], home_at;
static StreamItem all[MOST];
static int count;
typedef struct {
  StreamId id;
  StreamSongs *songs;
  uint64_t at;
  const StreamRows *rows;
  const char *arts[NEWEST + 1];
  uint32_t asked;                                             // when it was last looked at
} Pile;
static Pile piles[256];
static uint32_t asks;

const StreamItem *shelf(int *n) {
  *n = count;
  return all;
}
uint64_t shelf_key(int n) { return n < count ? all[n].id : 0; }
bool library_known(void) { return lists[0] && lists[1]; }

static int places[MOST * 2];                                  // the place and one, by what it is
static int *place_for(StreamId id) {
  uint32_t k = (uint32_t)(id * 0x9E3779B97F4A7C15 >> 32) & (MOST * 2 - 1);
  while (places[k] && all[places[k] - 1].id != id) k = (k + 1) & (MOST * 2 - 1);
  return places + k;
}
int shelf_place(StreamId id) { return *place_for(id) - 1; }
static void add(const StreamItem *it) {
  int *at = place_for(it->id);
  if (count == MOST || *at) return;
  all[count++] = *it;
  *at = count;
}

bool shelf_is_new(int n) {
  for (uint32_t i = 0; home && i < home->fresh.count; i++)
    if (n < count && home->fresh.items[i].id == all[n].id) return true;
  return false;
}

static void look_at(StreamShelf *s, int i, bool *changed) {
  uint64_t at = stream_shelf_generation(s);
  if (at == lists_at[i] && lists[i]) return;
  lists_at[i] = at;
  stream_release(lists[i]);
  lists[i] = stream_shelf(s);
  *changed = true;
}

// Playing something makes it the latest. Nothing moves under a finger for that: the order is looked at again while the shelf is out of sight.
void library_frame(bool hidden) {
  if (!playlists) {
    playlists = stream_shelf_open(core, STREAM_PLAYLISTS, NULL);
    albums = stream_shelf_open(core, STREAM_ALBUMS, NULL);
    uploads = stream_shelf_open(core, STREAM_UPLOADED_ALBUMS, NULL);
  }
  static bool waiting;
  bool changed = waiting;
  look_at(playlists, 0, &changed);
  look_at(albums, 1, &changed);
  look_at(uploads, 2, &changed);
  uint64_t at = stream_generation(core, STREAM_HOME);
  if (at != home_at || !home) {
    home_at = at;
    stream_release(home);
    home = stream_home(core);
    changed = true;
  }
  if (!changed || !lists[0] || !lists[1]) return;

  static StreamItem before[MOST];
  int was = count;
  memcpy(before, all, was * sizeof *all);
  count = 0;
  memset(places, 0, sizeof places);
  if (home) {
    for (uint32_t i = 0; i < home->pins.count; i++) add(home->pins.items + i);
    for (uint32_t i = 0; i < home->fresh.count && i < FRESH; i++) add(home->fresh.items + i);
    for (uint32_t i = 0; i < home->recents.count; i++)
      if (home->recents.items[i].kind == STREAM_ALBUM || home->recents.items[i].kind == STREAM_PLAYLIST) add(home->recents.items + i);
  }
  uint32_t a = lists[0]->count, b = lists[1]->count, c = lists[2] ? lists[2]->count : 0;
  for (uint32_t i = 0; i < a || i < b + c; i++) {
    if (i < a) add(lists[0]->items + i);
    if (i < b) add(lists[1]->items + i);
    else if (i < b + c) add(lists[2]->items + i - b);
  }
  // The same things, only in another order, wait. Their words are the new snapshots' either way.
  bool same = was == count && was > 0;
  for (int i = 0; i < was && same; i++) same = *place_for(before[i].id);
  waiting = same && !hidden;
  if (waiting) {
    static StreamItem now[MOST];
    memcpy(now, all, count * sizeof *all);
    static int from[MOST];
    for (int i = 0; i < was; i++) from[i] = *place_for(before[i].id) - 1;
    for (int i = 0; i < was; i++) all[i] = now[from[i]];
    memset(places, 0, sizeof places);
    for (int i = 0; i < count; i++) *place_for(all[i].id) = i + 1;
  }
}

static void pile_look(Pile *p) {
  uint64_t at = stream_songs_generation(p->songs);
  if (at == p->at && p->rows) return;
  p->at = at;
  stream_release(p->rows);
  p->rows = stream_songs(p->songs);
  int n = 0;
  memset(p->arts, 0, sizeof p->arts);
  if (!p->rows) return;
  for (uint32_t i = p->rows->count; i-- && n < NEWEST;) {
    const char *art = p->rows->rows[i].track->art;
    bool seen = !art || !*art;
    for (int k = 0; k < n; k++) seen |= art && !strcmp(p->arts[k], art);
    if (!seen) p->arts[n++] = art;
  }
}

const char *const *newest_in(StreamId id) {
  static const char *none[1];
  Pile *p = piles;
  if (!id) return none;
  for (Pile *q = piles; q < piles + 256 && p->id != id; q++)
    if (q->id == id || q->asked < p->asked) p = q;            // it, or else the place that was looked at longest ago
  if (p->id != id) {
    stream_release(p->rows);
    if (p->id) stream_songs_close(p->songs);
    *p = (Pile){.id = id, .songs = stream_songs_open(core, stream_songs_of(id), (StreamOrder){})};
  }
  p->asked = ++asks;
  pile_look(p);
  return p->arts;
}

void library_close(void) {
  for (Pile *p = piles; p < piles + 256; p++) {
    if (!p->id) continue;
    stream_release(p->rows);
    stream_songs_close(p->songs);
  }
  memset(piles, 0, sizeof piles);
  for (int i = 0; i < 3; i++) stream_release(lists[i]);
  stream_release(home);
  stream_shelf_close(playlists);
  stream_shelf_close(albums);
  stream_shelf_close(uploads);
  playlists = albums = uploads = NULL;
  memset(lists, 0, sizeof lists);
  memset(lists_at, 0, sizeof lists_at);
  home = NULL;
  home_at = 0;
  count = 0;
  carried = (typeof(carried)){};
  memset(places, 0, sizeof places);
}
