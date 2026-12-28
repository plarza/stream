// What can be done with a song or an album: a short list, from the foot on the iPhone, by the pointer on the Mac.
#include "app.h"

typedef enum { DO_NOTHING, DO_PLAY, DO_SHUFFLE, DO_NEXT, DO_LATER, DO_ADD, DO_NEW, DO_ADD_TO, DO_OPEN, DO_DOWNLOAD, DO_REMOVE_DOWNLOAD, DO_SHOW_FILE, DO_TAKE_OUT, DO_PIN, DO_UNPIN, DO_SAVE, DO_UNSAVE, DO_RENAME, DO_ASK_DELETE, DO_DELETE, DO_SORT, DO_SORTED, DO_EDIT, DO_KEEP_SPOTIFY, DO_KEEP_SOUNDCLOUD, DO_FIND, DO_SLEEP, DO_SLEEP_IN, DO_SHARE } What;
typedef struct {
  What what;
  AzIcon icon;
  char title[160];
  StreamId id;
  bool red, ticked;
  char by[160], art[256];                                     // of a thing to open: what is known of it already
} Choice;
enum { MOST = 4096 };
static Choice choices[MOST];
static int count;
static char title[256], subtitle[256], art[512];
static StreamItem subject;                                    // its words are `title`, `subtitle` and `art`
static StreamId row_key, in_list;
static StreamId *many;                                        // what it is about, when that is more than one song
static uint32_t many_n;
static Feed *sorted;
static Spring in_;
static Scroll list;
static bool pulled;
static float at_x, at_y;
static int under = -1;                                       // the finger that asked for them is on it
static Spring high;

#define HIGH (on.wide ? 34.f : 50.f)

bool choices_open(void) { return in_.to > 0; }
void choices_close(void) { in_.to = 0; }

static Choice *add(What what, AzIcon icon, const char *name) {
  Choice *c = choices + (count < MOST ? count++ : MOST - 1);
  *c = (Choice){.what = what, .icon = icon};
  copy_text(c->title, sizeof c->title, name);
  return c;
}

static void to_open(Choice *c, StreamId id, const char *name, const char *picture) {
  c->id = id;
  copy_text(c->by, sizeof c->by, name ? name : "");
  copy_text(c->art, sizeof c->art, picture ? picture : "");
}

static void begin(const StreamItem *it) {
  char t[256], s[256], a[512];                                // `it` may be ours
  copy_text(t, sizeof t, it->title);
  copy_text(s, sizeof s, it->subtitle ? it->subtitle : "");
  copy_text(a, sizeof a, it->art ? it->art : "");
  memcpy(title, t, sizeof t);
  memcpy(subtitle, s, sizeof s);
  memcpy(art, a, sizeof a);
  subject = *it;
  subject.title = title;
  subject.subtitle = subtitle;
  subject.art = art;
  count = 0;
  row_key = in_list = 0;
  many_n = 0;
  list = (Scroll){};
  in_.to = 1;
  under = -1;
  at_x = on.px;
  at_y = on.py;
}

// What Spotify has can be sent to someone.
static bool web_link(StreamId id, char out[128]) {
  const char *text = stream_text(id), *kind = strncmp(text, "spotify:", 8) ? NULL : text + 8, *colon = kind ? strchr(kind, ':') : NULL;
  if (!colon || !strncmp(kind, "local:", 6)) return false;
  return snprintf(out, 128, "https://open.spotify.com/%.*s/%s", (int)(colon - kind), kind, colon + 1) < 128;
}
static void share_choice(StreamId id) {
  char link[128];
  if (web_link(id, link)) add(DO_SHARE, on.wide ? AZ_LINK : AZ_SHARE, on.wide ? "Copy link" : "Share");
}

static bool own(StreamId id) { return !strncmp(stream_text(id), "stream:playlist:", 16); }

static void pin_choice(StreamId id) {
  bool pinned = stream_is_pinned(core, id);
  add(pinned ? DO_UNPIN : DO_PIN, pinned ? AZ_PIN : AZ_PINS, pinned ? "Unpin" : "Pin");
}

// Picked songs together: what can be done with all of them.
void choices_for_picked(Feed *f, StreamList songs) {
  char name[48];
  snprintf(name, sizeof name, "%u songs", songs.count);
  StreamItem head = {.title = name, .subtitle = "", .art = "", .kind = STREAM_TRACK};
  begin(&head);
  many_n = songs.count;
  many = realloc(many, (many_n + 1) * sizeof *many);
  memcpy(many, songs.ids, many_n * sizeof *many);
  in_list = f->id;
  add(DO_NEXT, AZ_FIRST, "Play next");
  add(DO_LATER, AZ_QUEUE, "Add to queue");
  add(DO_ADD, AZ_PLUS, "Add to playlist");
  add(DO_DOWNLOAD, AZ_SAVE, "Download");
  if (own(in_list)) add(DO_TAKE_OUT, AZ_CLEAR, "Remove from playlist")->red = true;
}

void choices_for_track(const StreamTrack *t, Feed *f, StreamId key) {
  StreamItem it = stream_item_of(t);
  begin(&it);
  row_key = key;
  in_list = f ? f->id : 0;
  add(DO_NEXT, AZ_FIRST, "Play next");
  add(DO_LATER, AZ_QUEUE, "Add to queue");
  add(DO_ADD, AZ_PLUS, "Add to playlist");
  if (t->album_id && t->album_id != in_list) to_open(add(DO_OPEN, AZ_DISC, "Go to album"), t->album_id, t->album, t->art);
  for (uint32_t i = 0; i < t->artist_count && i < 4; i++)
    if (t->artists[i].id != in_list) to_open(add(DO_OPEN, AZ_ARTIST, t->artists[i].name), t->artists[i].id, t->artists[i].name, NULL);
  if (t->downloaded && (t->source != STREAM_LOCAL || t->remote)) add(DO_REMOVE_DOWNLOAD, AZ_SAVED, "Remove download");
  else if (!t->downloaded && (t->source != STREAM_LOCAL || t->remote)) add(DO_DOWNLOAD, AZ_SAVE, "Download");
  if (on.wide && (t->downloaded || (t->source == STREAM_LOCAL && !t->remote))) add(DO_SHOW_FILE, AZ_FOLDER, "Show in Finder");
  share_choice(t->id);
  if (!f) add(DO_SLEEP, AZ_CLOCK, "Sleep timer");
  pin_choice(t->id);
  if (in_list && own(in_list) && key) add(DO_TAKE_OUT, AZ_CLEAR, "Remove from playlist")->red = true;
}

void choices_for_item(const StreamItem *it) {
  begin(it);
  if (it->kind == STREAM_TRACK) {
    add(DO_PLAY, AZ_PLAY, "Play");
    add(DO_NEXT, AZ_FIRST, "Play next");
    add(DO_LATER, AZ_QUEUE, "Add to queue");
    add(DO_ADD, AZ_PLUS, "Add to playlist");
    if (it->source != STREAM_LOCAL) add(it->downloaded ? DO_REMOVE_DOWNLOAD : DO_DOWNLOAD, it->downloaded ? AZ_SAVED : AZ_SAVE, it->downloaded ? "Remove download" : "Download");
    share_choice(it->id);
    pin_choice(it->id);
    return;
  }
  add(DO_PLAY, AZ_PLAY, "Play");
  bool songs = it->kind == STREAM_ALBUM || it->kind == STREAM_PLAYLIST;
  const StreamPage *p = NULL;
  if (songs) {
    Feed *f = feed(it->id);
    p = f->page;
    add(DO_SHUFFLE, AZ_SHUFFLE, "Shuffle");
    add(DO_NEXT, AZ_FIRST, "Play next");
    add(DO_LATER, AZ_QUEUE, "Add to queue");
    add(DO_ADD, AZ_PLUS, "Add to playlist");
    bool here = p && p->can_download && p->downloaded >= p->can_download;
    if (!p || p->can_download) add(here ? DO_REMOVE_DOWNLOAD : DO_DOWNLOAD, here ? AZ_SAVED : AZ_SAVE, here ? "Remove download" : "Download");
    add(DO_SORT, AZ_SORT, "Sort");
  }
  if (p && p->by.id) to_open(add(DO_OPEN, AZ_ARTIST, "Go to artist"), p->by.id, p->by.name, NULL);
  if (it->kind == STREAM_ARTIST) {
    add(DO_SHUFFLE, AZ_SHUFFLE, "Shuffle");
    add(DO_SORT, AZ_SORT, "Sort");
  }
  share_choice(it->id);
  pin_choice(it->id);
  if (p && !own(it->id) && it->source != STREAM_LOCAL) add(p->saved ? DO_UNSAVE : DO_SAVE, p->saved ? AZ_CHECK : AZ_PLUS, p->item.kind == STREAM_ARTIST ? p->saved ? "Unfollow" : "Follow" : p->saved ? "Remove from library" : "Add to library");
  if (own(it->id)) {
    add(DO_EDIT, AZ_GRIP, "Edit songs");
    add(DO_RENAME, AZ_PENCIL, "Rename");
    const StreamAccount *a = stream_account(core);
    for (uint32_t i = 0; p && a && i < p->copy_count; i++) {  // where else it is kept
      const StreamCopy *c = p->copies + i;
      bool spotify = c->service == STREAM_SPOTIFY;
      if (!c->on && !(spotify ? a->spotify_web : a->soundcloud_user != NULL)) continue;
      char name[64];
      if (c->on && c->found < c->total) snprintf(name, sizeof name, "Keep on %s, %u of %u", spotify ? "Spotify" : "SoundCloud", c->found, c->total);
      else snprintf(name, sizeof name, "Keep on %s", spotify ? "Spotify" : "SoundCloud");
      Choice *k = add(spotify ? DO_KEEP_SPOTIFY : DO_KEEP_SOUNDCLOUD, c->on ? AZ_CHECK : AZ_LINK, name);
      k->ticked = c->on;
    }
    stream_release(a);
    add(DO_ASK_DELETE, AZ_TRASH, "Delete playlist")->red = true;
  }
}

static StreamId *adding;
static StreamList added;
static void remember(StreamList songs) {                      // the list outlives what it was made of
  added = songs;
  if (songs.kind != STREAM_THESE) return;
  adding = realloc(adding, (songs.count + 1) * sizeof *adding);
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
  bool album = f->page && f->page->item.kind == STREAM_ALBUM, artist = f->page && f->page->item.kind == STREAM_ARTIST;
  const char *names[] = {album ? "Album order" : artist ? "Popularity" : f->page ? "Playlist order" : "Newest first", "Title", "Artist", "Album", "Length"};
  begin(&head);
  sorted = f;
  for (int s = STREAM_OWN_ORDER; s <= STREAM_BY_LENGTH; s++) {
    Choice *c = add(DO_SORTED, s == (int)f->sort ? f->reversed ? AZ_RISE : AZ_DOWN : AZ_SORT, names[s]);
    c->id = s;
    c->ticked = s == (int)f->sort;
  }
}

static void pauses_at(char out[256], int64_t ms) {
  time_t when = ms / 1000;
  struct tm t;
  localtime_r(&when, &t);
  strftime(out, 256, "Pauses at %H:%M", &t);
}
static void choose_sleep(void) {
  StreamItem head = {.title = "Sleep timer", .subtitle = "", .art = "", .kind = STREAM_TRACK};
  const StreamPlayer *p = stream_player(core);
  int64_t at = p ? p->sleeps_at : 0;
  stream_release(p);
  begin(&head);
  Choice *c = add(DO_SLEEP_IN, AZ_DISC, "After this song");
  c->id = STREAM_AFTER_SONG;
  c->ticked = at == STREAM_AFTER_SONG;
  for (int minutes = 16; minutes <= 64; minutes *= 2) {
    char name[32];
    snprintf(name, sizeof name, "In %d minutes", minutes);
    add(DO_SLEEP_IN, AZ_CLOCK, name)->id = minutes * 60000;
  }
  if (!at) return;
  if (at != STREAM_AFTER_SONG) pauses_at(title, at);
  add(DO_SLEEP_IN, AZ_CLEAR, "Off")->id = 0;
}

static void file_found(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->text) host.wish(UI_SHOW_FILE, a->text);
}

void choices_pick(int n) {
  if (n < 0 || n >= count || !choices_open()) return;         // one was chosen: it only fades
  Choice c = choices[n];
  StreamList songs = many_n ? stream_these(many, many_n) : subject.kind == STREAM_TRACK ? stream_these(&subject.id, 1) : stream_songs_of(subject.id);
  in_.to = 0;
  switch (c.what) {
  case DO_NOTHING: break;
  case DO_PLAY: stream_play_item(core, subject.id, false, answered, NULL); break;
  case DO_SHUFFLE: stream_play_item(core, subject.id, true, answered, NULL); break;
  case DO_NEXT: stream_play_next(core, songs, answered, NULL); say("Plays next"); break;
  case DO_LATER: stream_play_later(core, songs, answered, NULL); say("Added to the queue"); break;
  case DO_ADD: choose_playlist(songs); break;
  case DO_NEW: name_playlist(0, &added, false); break;
  case DO_ADD_TO: {
    char what[256];
    snprintf(what, sizeof what, "Added to “%s”", c.title);
    stream_add_songs(core, c.id, added, answered, NULL);
    say_undo(what);
    break;
  }
  case DO_KEEP_SPOTIFY:
  case DO_KEEP_SOUNDCLOUD: stream_set_copy_on(core, subject.id, c.what == DO_KEEP_SPOTIFY ? STREAM_SPOTIFY : STREAM_SOUNDCLOUD, !c.ticked); break;
  case DO_FIND: page_find(); break;
  case DO_OPEN: open_thing(&(StreamItem){.id = c.id, .kind = stream_kind_of(c.id), .source = stream_source_of(c.id), .title = c.by, .subtitle = "", .art = c.art}); break;
  case DO_DOWNLOAD: stream_download(core, songs, answered, NULL); break;
  case DO_REMOVE_DOWNLOAD: stream_remove_download(core, songs); say("Download removed"); break;
  case DO_SHOW_FILE: stream_file_path(core, subject.id, file_found, NULL); break;
  case DO_TAKE_OUT:
    if (many_n) take_out_picked(feed(in_list), -1);
    else take_out(in_list, &row_key, 1);
    break;
  case DO_PIN:
  case DO_UNPIN: stream_set_pinned(core, &subject, c.what == DO_PIN); break;
  case DO_SAVE:
  case DO_UNSAVE: stream_set_saved(core, subject.id, c.what == DO_SAVE, answered, NULL); break;
  case DO_RENAME: name_playlist(subject.id, NULL, false); break;
  case DO_ASK_DELETE:
    begin(&subject);
    add(DO_DELETE, AZ_TRASH, "Delete")->red = true;
    add(DO_NOTHING, AZ_CHECK, "Keep");
    break;
  case DO_DELETE:
    stream_delete_playlist(core, subject.id);
    page_gone(subject.id);
    {
      char what[256];
      snprintf(what, sizeof what, "Deleted “%.160s”", title);
      say_undo(what);
    }
    break;
  case DO_SORT: choose_sort(feed(subject.id)); break;
  case DO_SLEEP: choose_sleep(); break;
  case DO_SLEEP_IN:
    stream_sleep_in(core, (uint32_t)c.id);
    {
      char what[256];
      pauses_at(what, (int64_t)time(NULL) * 1000 + (int64_t)c.id);
      say(c.id == STREAM_AFTER_SONG ? "Pauses after this song" : c.id ? what : "Sleep timer off");
    }
    break;
  case DO_EDIT: {
    Feed *f = feed(subject.id);
    if (f->sort != STREAM_OWN_ORDER || f->reversed) {
      f->sort = STREAM_BY_TITLE;                              // so that this puts it back in its own order
      sort_feed(f, STREAM_OWN_ORDER);
    }
    feed_find(f, "");                                         // a place among some of its songs says nothing about its place among all
    az_type_end();
    f->editing = true;
    if (!page_is_open() || page_keyed()->id != subject.id) open_thing(&subject);
    break;
  }
  case DO_SHARE: {
    char link[128];
    if (!web_link(subject.id, link)) break;
    host.wish(on.wide ? UI_COPY : UI_SHARE, link);
    if (on.wide) say("Link copied");
    break;
  }
  case DO_SORTED: sort_feed(sorted, (StreamSort)c.id); break;
  }
}

const char *choices_subject(void) { return title; }

// ---- drawing

static float head(void) { return *art ? 76 : on.wide ? 44 : 50; }
static float all_of_it(void) { return fminf(head() + count * HIGH + 10, on.h * .72f); }
static float tall(void) { return on.wide || high.at <= 0 ? all_of_it() : high.at; }   // another list is another height: it grows into it
static float end(void) { return fmaxf(0, head() + count * HIGH + 10 - all_of_it()); }
bool choices_key(int key) {
  if (key == '\n' && under >= 0) {
    int n = under;
    under = -1;
    choices_pick(n);
    return true;
  }
  if (key != 'd' && key != 'u') return false;
  under = under < 0 ? key == 'd' ? 0 : count - 1 : (int)clampf(under + (key == 'd' ? 1 : -1), 0, count - 1);
  float y = under * HIGH, view = tall() - head() - 10;
  list.at = clampf(list.at, fmaxf(0, y + HIGH - view), y);
  list.speed = 0;
  return true;
}
int choices_under(int n) {
  int was = under;
  under = n;
  return was;
}

void choices_draw(void) {
  float q = clampf(in_.at, 0, 1);
  if (q <= .002f) return;
  float w = on.wide ? 300 : on.w - 20, h = tall(), foot = fmaxf(on.foot - 8, 12);
  float x = on.wide ? clampf(at_x < 0 ? on.w / 2 - w / 2 : at_x, 12, on.w - w - 12) : 10;
  float y = on.wide ? clampf(at_y < 0 ? on.h / 2 - h / 2 : at_y, 12, on.h - h - 12) : mix(on.h, on.h - foot - h, az_still && !pulled ? 1 : in_.at), a = on.wide || az_still ? ease(q, 0, 1) : 1;
  Rect box = {x, y, w, h};
  float round = on.wide ? 20 : 34;
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, (on.wide ? .18f : .45f) * q));
  bool live = choices_open();                                 // what fades out isn't there to be touched any more
  if (live) az_hot((Rect){0, 0, on.w, on.h}, H_AWAY, 0, "Close");
  if (on.wide) az_shadow((Rect){x, y + 14, w, h}, round, 40, fade(BLACK, .55f * a));
  az_behind(box);
  if (a > .4f) az_panel(box, round, a);
  else az_fill(box, round, fade(RGB(0x161618), .8f * a));
  az_hot(box, H_NONE, 0, NULL);                               // but nothing is touched through it while it can be seen
  if (*title && *art) {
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
    Color ink = c->red ? RED : WHITE;
    float in = i == under ? 1 : hand(H_CHOICE, i);
    if (in > 0) az_fill(r, 12, fade(WHITE, .13f * a * in));
    else if (over(r)) az_fill(r, 12, fade(WHITE, .08f * a));
    az_icon(c->icon, x + 34, m, on.wide ? 14 : 16, fade(ink, (c->ticked || c->what != DO_SORTED ? .9f : .3f) * a));
    az_text(x + 62, m + 5.5f, c->title, within((TextStyle){.size = on.wide ? 14.5f : 16, .weight = c->ticked ? 640 : 500, .color = fade(ink, a)}, w - 80));
    if (live) az_hot(r, H_CHOICE, i, c->title);
  }
  az_unclip();
}

bool choices_step(float dt) {
  bool moving = pulled ? false : az_spring(&in_, dt, .32f, in_.to > 0 && !on.wide ? .08f : 0);
  high.to = all_of_it();
  if (in_.at < .1f || high.at <= 0) high = (Spring){high.to, high.to, 0};
  moving |= az_spring(&high, dt, .30f, 0);
  moving |= scroll_step(&list, end(), dt);
  return moving;
}
void choices_drag(float dy, float speed) {
  if (!pulled && (dy < 0 || list.at > 0) && end() > 0) {
    scroll_catch(&list);
    scroll_drag(&list, dy, speed, end(), tall());
    if (list.at >= 0) return;
    list = (Scroll){};
  }
  pulled = true;
  in_.at = clampf(in_.at - dy / tall(), 0, 1);
  in_.speed = 0;
}
Scroll *choices_scroll(void) { return &list; }
void choices_drop(float speed, bool gone) {
  if (!gone && pulled && (in_.at < .75f || speed > 400)) {
    in_.to = 0;
    in_.speed = -clampf(speed / tall(), 0, 8);
  }
  pulled = false;
}
void choices_reset(void) {
  in_ = (Spring){};
  pulled = false;
  under = -1;
}
void choices_wheel(AzWheel how, float dy) { scroll_wheel(&list, how, dy, end()); }
