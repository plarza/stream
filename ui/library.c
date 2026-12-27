// What the library says, looked at each frame. Everything here is a snapshot the core made: looking costs an atomic load.
#include "app.h"

const char LIST_UPLOADS[] = "list:uploads", LIST_DOWNLOADED[] = "list:downloaded", LIST_HISTORY[] = "list:history";

static const StreamPage *podcast(const Feed *f) { return f->page && f->page->item.kind == STREAM_SHOW ? f->page : NULL; }

// ---- pages and their songs. Lately opened ones stay open, so that going back to one shows it whole.

enum { FEEDS = 64 };
static Feed feeds[FEEDS];
static uint32_t frame_no;

static StreamList list_of(StreamId id) {
  if (id == stream_id(LIST_UPLOADS)) return (StreamList){.kind = STREAM_UPLOADS};
  if (id == stream_id(LIST_DOWNLOADED)) return (StreamList){.kind = STREAM_DOWNLOADED};
  return stream_songs_of(id);
}
StreamList feed_list(const Feed *f) { return list_of(f->id); }
StreamOrder feed_order(const Feed *f) { return (StreamOrder){.sort = f->sort, .reversed = f->reversed}; }

static void feed_close(Feed *f) {
  if (!f->id) return;
  stream_release(f->page);
  stream_release(f->rows);
  if (f->head_feed) stream_page_close(f->head_feed);
  stream_songs_close(f->songs_feed);
  *f = (Feed){};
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
    stream_release(f->rows);
    f->rows = stream_songs(f->songs_feed);
  }
}

// What couldn't be asked for again only matters while there is nothing to show.
static void refreshed(void *id, const StreamAnswer *a) {
  if (a->error == STREAM_OK) return;
  for (Feed *f = feeds; f < feeds + FEEDS; f++)
    if (f->id == (StreamId)(uintptr_t)id && f->uses && !feed_count(f)) say(a->message);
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
  *f = (Feed){.id = id, .seen = frame_no};
  StreamList list = list_of(id);
  if (list.kind == STREAM_SONGS_OF) {
    f->head_feed = stream_page_open(core, id);
    stream_page_refresh(f->head_feed, refreshed, (void *)(uintptr_t)id);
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
  return f->rows ? (int)f->rows->count : f->page ? (int)f->page->songs : 0;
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

float row_height(RowLook look) { return look == ROW_COVER ? 60 : look == ROW_TABLE ? 44 : on.wide ? 40 : 50; }

RowLook row_look(const Feed *f, float w) {
  if (f->page && f->page->item.kind == STREAM_ALBUM) return ROW_NUMBER;
  return on.wide && w > 620 && !podcast(f) ? ROW_TABLE : ROW_COVER;
}

// Three bars that dance while it plays, and lie still while it doesn't.
static void dancing(float x, float y, Color c, bool playing) {
  for (int i = 0; i < 3; i++) {
    float t = (float)fmod(on.now, 60), high = playing ? 4 + 8 * fabsf(sinf(t * (3.1f + i * 1.3f) + i * 1.7f)) : 4;
    az_fill((Rect){x - 7 + i * 5.5f, y + 6 - high, 3, high}, 1.5f, c);
  }
  if (playing) on.moving = true;
}

// On an album only who else is on a song needs saying.
static const char *guests(const char *all, const char *owner) {
  size_t n = strlen(owner);
  if (strncmp(all, owner, n)) return all;
  return !strncmp(all + n, ", ", 2) ? all + n + 2 : !strncmp(all + n, " feat. ", 7) ? all + n + 1 : all;
}

// A song that is carried to another place in its playlist. The others make way.
static struct { StreamId list; int n, to; float y, from; bool on; } carried;
void song_grip(Feed *f, AzPhase phase, int n, float y) {
  if (phase == AZ_TOUCH && f) carried = (typeof(carried)){.list = f->id, .n = n, .to = n, .y = y, .from = y, .on = true};
  carried.y = y;
  if (phase < AZ_UP || !carried.on) return;
  carried.on = false;
  if (phase != AZ_UP || !f || f->id != carried.list || !f->rows || carried.to == carried.n) return;
  int count = (int)f->rows->count, before = carried.to > carried.n ? carried.to + 1 : carried.to;
  if (carried.n < count) stream_move_song(core, f->id, f->rows->rows[carried.n].key, before < count ? f->rows->rows[before].key : 0);
}

void song_row(Feed *f, int i, float x, float w, float mid, float alpha, RowLook look) {
  const StreamTrack *t = feed_track(f, i);
  float h = row_height(look);
  Rect r = {x, mid - h / 2, w, h};
  if (!t) return;
  bool editing = f->editing && f->rows;
  if (carried.on && carried.list == f->id) {
    int by = (int)roundf((carried.y - carried.from) / h), to = (int)clampf(carried.n + by, 0, feed_count(f) - 1);
    carried.to = to;
    if (i == carried.n) mid += carried.y - carried.from;
    else if (i > carried.n && i <= to) mid -= h;
    else if (i < carried.n && i >= to) mid += h;
    r.y = mid - h / 2;
    if (i == carried.n) az_fill((Rect){x + 4, r.y, w - 8, h}, 12, (Color){.20f, .20f, .22f, alpha});
    on.moving = true;
  }
  if (!editing) az_hot(r, H_ROW, i, t->title);
  const StreamPlayer *p = stream_player(core);
  bool heard = p && p->track && p->track->id == t->id, playing = heard && p->status == STREAM_PLAYING;
  stream_release(p);
  bool lit = over(r), down = pressed(H_ROW, i);
  if (lit || down) az_fill((Rect){x + 4, r.y + 1, w - 8, h - 2}, 10, fade(WHITE, (down ? .11f : .065f) * alpha));
  Color ink = heard ? ink_of(cover(t->art, 0).color) : WHITE;
  float left = x + 20, right = x + w - 20, title = heard ? 640 : 480;
  char text[24];

  // What is on the left: its number, or its cover.
  if (look == ROW_NUMBER) {
    if (heard) dancing(left + 9, mid, fade(ink, alpha), playing);
    else if (lit && on.wide) az_icon(AZ_PLAY, left + 9, mid, 12, fade(WHITE, .9f * alpha));
    else {
      snprintf(text, sizeof text, "%d", t->track_number ? t->track_number : i + 1);
      az_text(left + 9, mid + 5, text, in_middle(numbers(type(14, 450, .38f * alpha))));
    }
    left += 38;
  } else {
    float s = look == ROW_TABLE ? 32 : 44;
    cover_flat((Rect){left, mid - s / 2, s, s}, 4, t->art, alpha, AZ_NOTE);
    if (heard) {
      az_fill((Rect){left, mid - s / 2, s, s}, 4, fade(BLACK, .55f * alpha));
      dancing(left + s / 2, mid, fade(WHITE, alpha), playing);
    }
    left += s + 14;
  }

  // What is on the right: how long it is, and whether it is on this device.
  clock_text(text, t->duration_ms / 1000.f);
  if (editing) {
    az_icon(AZ_GRIP, right - 6, mid, 15, fade(WHITE, .5f * alpha));
    az_icon(AZ_CLEAR, right - 46, mid, 11, fade(WHITE, .5f * alpha));
    az_hot((Rect){right - 24, r.y, 44, h}, H_SONG_GRIP, i, "Move");
    az_hot((Rect){right - 66, r.y, 40, h}, H_SONG_OUT, i, "Remove from playlist");
    right -= 24;
  } else if (on.wide && lit) {
    Rect more = {right - 34, mid - 16, 40, 32};
    az_icon(AZ_MORE, right - 12, mid, 15, fade(WHITE, (over(more) ? 1 : .6f) * alpha));
    az_hot(more, H_ROW_MORE, i, "More");
  } else az_text(right, mid + 5, text, at_right(numbers(type(13.5f, 420, .40f * alpha))));
  right -= 52;
  float coming = stream_download_of(core, t->id);
  if (coming >= 0) {
    az_fill((Rect){right - 18, mid - 1.5f, 18, 3}, 1.5f, fade(WHITE, .18f * alpha));
    az_fill((Rect){right - 18, mid - 1.5f, 18 * clampf(coming, 0, 1), 3}, 1.5f, fade(WHITE, .9f * alpha));
    right -= 28;
  } else if (t->downloaded) {
    az_icon(AZ_SAVED, right - 6, mid, 12, fade(WHITE, .34f * alpha));
    right -= 24;
  }

  // Its name, and whose it is.
  TextStyle name = type(on.wide ? 15 : 16.5f, title, alpha);
  name.color = fade(ink, (heard ? 1 : .94f) * alpha);
  const char *owner = f->page && f->page->item.kind == STREAM_ALBUM ? f->page->by.name : "";
  bool guest = look == ROW_NUMBER && owner && *owner && strcmp(owner, t->artist);
  if (look == ROW_TABLE) {
    float end = x + w - 20 - 52, room_ = end - left, a = room_ * .42f, b = room_ * .28f;
    az_text(left, mid + 5, t->title, within(name, a - 16));
    az_text(left + a, mid + 5, t->artist, within(type(14, 430, .56f * alpha), b - 16));
    az_text(left + a + b, mid + 5, t->album, within(type(14, 430, .56f * alpha), right - left - a - b - 8));
  } else if (look == ROW_COVER || (guest && !on.wide)) {
    az_text(left, mid - 3, t->title, within(name, right - left));
    char left_off[96];
    const StreamPage *show = podcast(f);
    if (show) {                                               // an episode: when, and how much of it is left
      const StreamEpisode *e = show->episodes + i;
      if (e->played) snprintf(left_off, sizeof left_off, "%s · Played", e->released);
      else if (e->resume_ms) snprintf(left_off, sizeof left_off, "%s · %u min left", e->released, (t->duration_ms - e->resume_ms) / 60000 + 1);
      else snprintf(left_off, sizeof left_off, "%s", e->released);
      az_text(left, mid + 15, left_off, within(type(13.5f, 430, .52f * alpha), right - left));
    } else az_text(left, mid + 15, look == ROW_NUMBER ? guests(t->artist, owner) : t->artist, within(type(13.5f, 430, .52f * alpha), right - left));
  } else {
    float wide = az_text(left, mid + 5.5f, t->title, within(name, right - left));
    if (guest && right - left - wide > 90) az_text(left + wide + 10, mid + 5.5f, guests(t->artist, owner), within(type(13.5f, 420, .40f * alpha), right - left - wide - 10));
  }
}

// ---- the shelf: pinned, then played lately, then every playlist and album, once each

enum { MOST = 1024, NEWEST = 4 };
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
} Pile;
static Pile piles[64];

const StreamItem *shelf(int *n) {
  *n = count;
  return all;
}
bool library_known(void) { return lists[0] && lists[1]; }
int shelf_place(StreamId id) {
  for (int i = 0; i < count; i++)
    if (all[i].id == id) return i;
  return -1;
}

static bool known(StreamId id, int n) {
  for (int i = 0; i < n; i++)
    if (all[i].id == id) return true;
  return false;
}
static void add(const StreamItem *it) {
  if ((it->kind == STREAM_ALBUM || it->kind == STREAM_PLAYLIST) && count < MOST && !known(it->id, count)) all[count++] = *it;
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
  static StreamId middle;
  int was = count, flow = flow_middle();
  middle = flow < was ? all[flow].id : 0;
  memcpy(before, all, was * sizeof *all);
  count = 0;
  if (home) {
    for (uint32_t i = 0; i < home->pins.count; i++) add(home->pins.items + i);
    for (uint32_t i = 0; i < home->recents.count; i++) add(home->recents.items + i);
  }
  uint32_t a = lists[0]->count, b = lists[1]->count, c = lists[2] ? lists[2]->count : 0;
  for (uint32_t i = 0; i < a || i < b + c; i++) {
    if (i < a) add(lists[0]->items + i);
    if (i < b) add(lists[1]->items + i);
    else if (i < b + c) add(lists[2]->items + i - b);
  }
  // The same things, only in another order, wait. Their words are the new snapshots' either way.
  bool same = was == count && was > 0;
  for (int i = 0; i < was && same; i++) same = known(before[i].id, count);
  waiting = same && !hidden;
  if (waiting) {
    static StreamItem now[MOST];
    memcpy(now, all, count * sizeof *all);
    for (int i = 0; i < was; i++)
      for (int k = 0; k < count; k++)
        if (now[k].id == before[i].id) all[i] = now[k];
  }
  int place = shelf_place(middle);
  if (place >= 0 && place != flow) flow_to(place, true);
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
  while (p < piles + 64 && p->id && p->id != id) p++;
  if (p == piles + 64) return none;
  if (!p->id) *p = (Pile){.id = id, .songs = stream_songs_open(core, stream_songs_of(id), (StreamOrder){})};
  pile_look(p);
  return p->arts;
}

void library_close(void) {
  for (Pile *p = piles; p < piles + 64 && p->id; p++) {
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
}
