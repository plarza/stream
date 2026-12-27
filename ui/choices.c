// What can be done with a song or an album: a short list, from the foot on the iPhone, by the pointer on the Mac.
#include "app.h"

typedef enum { DO_NOTHING, DO_PLAY, DO_SHUFFLE, DO_NEXT, DO_LATER, DO_ADD, DO_NEW, DO_ADD_TO, DO_OPEN, DO_DOWNLOAD, DO_REMOVE_DOWNLOAD, DO_SHOW_FILE, DO_TAKE_OUT, DO_PIN, DO_UNPIN, DO_SAVE, DO_UNSAVE, DO_RENAME, DO_ASK_DELETE, DO_DELETE, DO_SORT, DO_SORTED, DO_EDIT } What;
typedef struct {
  What what;
  AzIcon icon;
  char title[160];
  StreamId id;
  bool red, ticked;
} Choice;
enum { MOST = 256 };
static Choice choices[MOST];
static int count;
static char title[256], subtitle[256], art[512];
static StreamItem subject;                                    // its words are `title`, `subtitle` and `art`
static StreamId row_key, in_list;
static Feed *sorted;
static Spring in_;
static Scroll list;
static bool pulled;
static float at_x, at_y;

static const float HIGH = 50;

bool choices_open(void) { return in_.to > 0; }
void choices_close(void) { in_.to = 0; }

static Choice *add(What what, AzIcon icon, const char *name) {
  Choice *c = choices + (count < MOST ? count++ : MOST - 1);
  *c = (Choice){.what = what, .icon = icon};
  snprintf(c->title, sizeof c->title, "%s", name);
  return c;
}

static void begin(const StreamItem *it) {
  char t[256], s[256], a[512];                                // `it` may be ours
  snprintf(t, sizeof t, "%s", it->title);
  snprintf(s, sizeof s, "%s", it->subtitle ? it->subtitle : "");
  snprintf(a, sizeof a, "%s", it->art ? it->art : "");
  memcpy(title, t, sizeof t);
  memcpy(subtitle, s, sizeof s);
  memcpy(art, a, sizeof a);
  subject = *it;
  subject.title = title;
  subject.subtitle = subtitle;
  subject.art = art;
  count = 0;
  row_key = in_list = 0;
  list = (Scroll){};
  in_.to = 1;
  at_x = on.px;
  at_y = on.py;
}

static bool own(StreamId id) { return !strncmp(stream_text(id), "stream:playlist:", 16); }

void choices_for_track(const StreamTrack *t, Feed *f, StreamId key) {
  StreamItem it = stream_item_of(t);
  begin(&it);
  row_key = key;
  in_list = f ? f->id : 0;
  add(DO_NEXT, AZ_NEXT, "Play next");
  add(DO_LATER, AZ_QUEUE, "Add to queue");
  add(DO_ADD, AZ_PLUS, "Add to playlist");
  if (t->album_id && t->album_id != in_list) add(DO_OPEN, AZ_DISC, "Go to album")->id = t->album_id;
  for (uint32_t i = 0; i < t->artist_count && i < 4; i++)
    if (t->artists[i].id != in_list) add(DO_OPEN, AZ_ARTIST, t->artists[i].name)->id = t->artists[i].id;
  if (t->downloaded && (t->source != STREAM_LOCAL || t->remote)) add(DO_REMOVE_DOWNLOAD, AZ_SAVED, "Remove download");
  else if (!t->downloaded && (t->source != STREAM_LOCAL || t->remote)) add(DO_DOWNLOAD, AZ_SAVE, "Download");
  if (on.wide && (t->downloaded || t->source == STREAM_LOCAL)) add(DO_SHOW_FILE, AZ_FOLDER, "Show in Finder");
  if (in_list && own(in_list) && key) add(DO_TAKE_OUT, AZ_CLEAR, "Remove from playlist")->red = true;
}

void choices_for_item(const StreamItem *it) {
  begin(it);
  if (it->kind == STREAM_TRACK) {
    add(DO_PLAY, AZ_PLAY, "Play");
    add(DO_NEXT, AZ_NEXT, "Play next");
    add(DO_LATER, AZ_QUEUE, "Add to queue");
    add(DO_ADD, AZ_PLUS, "Add to playlist");
    if (it->source != STREAM_LOCAL) add(it->downloaded ? DO_REMOVE_DOWNLOAD : DO_DOWNLOAD, it->downloaded ? AZ_SAVED : AZ_SAVE, it->downloaded ? "Remove download" : "Download");
    return;
  }
  add(DO_PLAY, AZ_PLAY, "Play");
  bool songs = it->kind == STREAM_ALBUM || it->kind == STREAM_PLAYLIST;
  const StreamPage *p = NULL;
  if (songs) {
    Feed *f = feed(it->id);
    p = f->page;
    add(DO_SHUFFLE, AZ_SHUFFLE, "Shuffle");
    add(DO_NEXT, AZ_NEXT, "Play next");
    add(DO_LATER, AZ_QUEUE, "Add to queue");
    add(DO_ADD, AZ_PLUS, "Add to playlist");
    bool here = p && p->can_download && p->downloaded >= p->can_download;
    if (!p || p->can_download) add(here ? DO_REMOVE_DOWNLOAD : DO_DOWNLOAD, here ? AZ_SAVED : AZ_SAVE, here ? "Remove download" : "Download");
    if (it->kind == STREAM_PLAYLIST) add(DO_SORT, AZ_SORT, "Sort");
  }
  if (p && p->by.id) add(DO_OPEN, AZ_ARTIST, "Go to artist")->id = p->by.id;
  bool pinned = stream_is_pinned(core, it->id);
  add(pinned ? DO_UNPIN : DO_PIN, AZ_PIN, pinned ? "Unpin" : "Pin");
  if (p && !own(it->id) && it->source != STREAM_LOCAL) add(p->saved ? DO_UNSAVE : DO_SAVE, p->saved ? AZ_CHECK : AZ_PLUS, p->saved ? "Remove from library" : "Add to library");
  if (own(it->id)) {
    add(DO_EDIT, AZ_GRIP, "Edit songs");
    add(DO_RENAME, AZ_NOTE, "Rename");
    add(DO_ASK_DELETE, AZ_CLEAR, "Delete playlist")->red = true;
  }
}

static StreamId adding[256];
static StreamList added;
static void remember(StreamList songs) {                      // the list outlives what it was made of
  added = songs;
  if (songs.kind != STREAM_THESE) return;
  added.count = songs.count < 256 ? songs.count : 256;
  memcpy(adding, songs.ids, added.count * sizeof *adding);
  added.ids = adding;
}

void choose_playlist(StreamList songs) {
  remember(songs);
  StreamItem head = {.title = "Add to playlist", .subtitle = "", .art = "", .kind = STREAM_TRACK};
  begin(&head);
  add(DO_NEW, AZ_PLUS, "New playlist");
  int n;
  const StreamItem *all = shelf(&n);
  for (int i = 0; i < n; i++)
    if (own(all[i].id)) add(DO_ADD_TO, AZ_PLAYLIST, all[i].title)->id = all[i].id;
}

void choose_sort(Feed *f) {
  StreamItem head = {.title = "Sort", .subtitle = "", .art = "", .kind = STREAM_TRACK};
  static const char *names[] = {"Its own order", "Title", "Artist", "Album", "Length"};
  begin(&head);
  sorted = f;
  for (int s = STREAM_OWN_ORDER; s <= STREAM_BY_LENGTH; s++) {
    Choice *c = add(DO_SORTED, s == (int)f->sort ? f->reversed ? AZ_RISE : AZ_DOWN : AZ_SORT, names[s]);
    c->id = s;
    c->ticked = s == (int)f->sort;
  }
}

void sort_feed(Feed *f, StreamSort s) {
  f->reversed = f->sort == s ? !f->reversed : false;
  f->sort = s;
  stream_songs_reorder(f->songs_feed, feed_order(f));
}

static void file_found(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->text) host.wish(UI_SHOW_FILE, a->text);
}
static void looked_up(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->item) open_thing(a->item);
  else if (a->error) say(a->message);
}

void choices_pick(int n) {
  if (n < 0 || n >= count) return;
  Choice c = choices[n];
  StreamList songs = subject.kind == STREAM_TRACK ? stream_these(&subject.id, 1) : stream_songs_of(subject.id);
  in_.to = 0;
  switch (c.what) {
  case DO_NOTHING: break;
  case DO_PLAY: stream_play_item(core, subject.id, false, answered, NULL); break;
  case DO_SHUFFLE: stream_play_item(core, subject.id, true, answered, NULL); break;
  case DO_NEXT: stream_play_next(core, songs, answered, NULL); say("Plays next"); break;
  case DO_LATER: stream_play_later(core, songs, answered, NULL); say("Added to the queue"); break;
  case DO_ADD: choose_playlist(songs); break;
  case DO_NEW: name_playlist(0, &added, false); break;
  case DO_ADD_TO: stream_add_songs(core, c.id, added, answered, NULL); say("Added"); break;
  case DO_OPEN: stream_look_up(core, c.id, looked_up, NULL); break;
  case DO_DOWNLOAD: stream_download(core, songs, answered, NULL); break;
  case DO_REMOVE_DOWNLOAD: stream_remove_download(core, songs); break;
  case DO_SHOW_FILE: stream_file_path(core, subject.id, file_found, NULL); break;
  case DO_TAKE_OUT: stream_remove_songs(core, in_list, &row_key, 1); break;
  case DO_PIN:
  case DO_UNPIN: stream_set_pinned(core, &subject, c.what == DO_PIN); break;
  case DO_SAVE:
  case DO_UNSAVE: stream_set_saved(core, subject.id, c.what == DO_SAVE, answered, NULL); break;
  case DO_RENAME: name_playlist(subject.id, NULL, false); break;
  case DO_ASK_DELETE:
    begin(&subject);
    add(DO_DELETE, AZ_CLEAR, "Delete")->red = true;
    add(DO_NOTHING, AZ_CHECK, "Keep");
    break;
  case DO_DELETE: stream_delete_playlist(core, subject.id); break;
  case DO_SORT: choose_sort(feed(subject.id)); break;
  case DO_EDIT: {
    Feed *f = feed(subject.id);
    if (f->sort != STREAM_OWN_ORDER || f->reversed) {
      f->sort = STREAM_BY_TITLE;                              // so that this puts it back in its own order
      sort_feed(f, STREAM_OWN_ORDER);
    }
    f->editing = true;
    if (!pages_open() && !on.wide) open_thing(&subject);
    break;
  }
  case DO_SORTED: sort_feed(sorted, (StreamSort)c.id); break;
  }
}

const char *choices_subject(void) { return title; }

// ---- drawing

static float head(void) { return *art ? 76 : 50; }
static float tall(void) { return fminf(head() + count * HIGH + 10, on.h * .72f); }
static float end(void) { return fmaxf(0, head() + count * HIGH + 10 - tall()); }

void choices_draw(void) {
  float q = clampf(in_.at, 0, 1);
  if (q <= .002f) return;
  float w = on.wide ? 300 : on.w - 20, h = tall(), foot = fmaxf(on.foot - 8, 12);
  float x = on.wide ? clampf(at_x < 0 ? on.w / 2 - w / 2 : at_x, 12, on.w - w - 12) : 10;
  float y = on.wide ? clampf(at_y < 0 ? on.h / 2 - h / 2 : at_y, 12, on.h - h - 12) : mix(on.h, on.h - foot - h, in_.at), a = on.wide ? ease(q, 0, 1) : 1;
  Rect box = {x, y, w, h};
  float round = on.wide ? 16 : 32;
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, (on.wide ? .25f : .55f) * q));
  az_hot((Rect){0, 0, on.w, on.h}, H_AWAY, 0, "Close");
  if (on.wide) az_shadow((Rect){x, y + 12, w, h}, round, 36, fade(BLACK, .6f * a));
  az_fill(box, round, fade(RGB(0x17171a), a));
  az_stroke(box, round, .5f, fade(WHITE, .14f * a));
  az_hot(box, H_NONE, 0, NULL);
  if (*art) {
    cover_flat((Rect){x + 16, y + 14, 48, 48}, 5, art, a, AZ_NOTE);
    az_text(x + 78, y + 35, title, within(type(15.5f, 640, a), w - 96));
    az_text(x + 78, y + 54, subtitle, within(type(13, 430, .52f * a), w - 96));
  } else az_text(x + 22, y + 32, title, within(display(16, a), w - 44));
  az_clip((Rect){x, y + head(), w, h - head() - 6});
  for (int i = 0; i < count; i++) {
    float m = y + head() + i * HIGH + HIGH / 2 - list.at;
    if (m < y - HIGH || m > y + h + HIGH) continue;
    const Choice *c = choices + i;
    Rect r = {x + 6, m - HIGH / 2 + 1, w - 12, HIGH - 2};
    Color ink = c->red ? RGB(0xff5c5c) : WHITE;
    if (pressed(H_CHOICE, i)) az_fill(r, 12, fade(WHITE, .13f * a));
    else if (over(r)) az_fill(r, 12, fade(WHITE, .08f * a));
    az_icon(c->icon, x + 34, m, 16, fade(ink, (c->ticked || c->what != DO_SORTED ? .9f : .3f) * a));
    az_text(x + 62, m + 5.5f, c->title, within((TextStyle){.size = 16, .weight = c->ticked ? 640 : 500, .color = fade(ink, a)}, w - 80));
    az_hot(r, H_CHOICE, i, c->title);
  }
  az_unclip();
}

bool choices_step(float dt) {
  bool moving = pulled ? false : az_spring(&in_, dt, .32f, in_.to > 0 && !on.wide ? .08f : 0);
  moving |= scroll_step(&list, end(), dt);
  list.held = false;
  return moving;
}
void choices_drag(float dy, float speed) {
  if (!pulled && (dy < 0 || list.at > 0) && end() > 0) {
    list.held = true;
    scroll_drag(&list, dy, speed, end(), tall());
    if (list.at >= 0) return;
    list = (Scroll){};
  }
  pulled = true;
  in_.at = clampf(in_.at - dy / tall(), 0, 1);
  in_.speed = 0;
}
void choices_drop(float speed) {
  if (pulled && (in_.at < .75f || speed > 400)) in_.to = 0;
  pulled = false;
}
void choices_wheel(AzWheel how, float dy) { scroll_wheel(&list, how, dy, end()); }
