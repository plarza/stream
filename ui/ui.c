// The whole of it: which screen is on top, and what a finger, a wheel or a key does there.
#include "app.h"

Screen on = {.px = -1, .py = -1};
StreamCore *core;
UiHost host;

static struct {
  bool down, moved, held, tried, scrub, across, stopped, edge, lifts, slid;
  int carries;                                                // in a window: 1 something that can be dropped, 2 a song on its way to another place in its list      // stopped: it came down on a list that was moving, and only stopped it
  float x0, y0, x, y, speed_x, speed_y;
  double began, last;
  AzHot on;
  uint64_t key;                                               // what that was: another may stand there by the time it is let go of
} finger;                                                     // edge: it came in from the side, and has the page. lifts: it pulls the player up out of the bar. slid: held, it went on to a choice
static char said[256];
static double said_at = -100;
static bool said_undo;                                         // and it can be taken back
static const float PRESS = .42f;                              // seconds until a still finger holds
static const float SLACK = 8;                                 // a finger that moves less than this touches

// What is dragged in a window: songs, or all of a record.
static struct { StreamId *ids; StreamList songs; char title[128], art[256]; } load;
static int did_last;                                          // what the last click did something with
static AzHot found_there;                                     // by the mouse, as it was last drawn
bool under_mouse(int what, int n) { return found_there.what == what && found_there.n == n; }
bool pressed(int what, int n) { return finger.down && !finger.stopped && !finger.moved && !finger.held && finger.on.what == what && finger.on.n == n; }

void say(const char *text) {
  if (!text || !*text) return;
  snprintf(said, sizeof said, "%s", text);
  said_at = on.now;
  said_undo = false;
}
void say_undo(const char *text) {
  say(text);
  said_undo = true;
}
static void undone(void *context, const StreamAnswer *a) {
  (void)context;
  say(a->error == STREAM_OK ? a->text : a->message);
  host.wish(UI_FELT, a->error == STREAM_OK ? "done" : "no");
}
void answered(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->error != STREAM_OK) say(a->message), host.wish(UI_FELT, "no");
}

void open_thing(const StreamItem *it) {
  if (!it) return;
  az_menu_close();
  choices_close();
  see_cover_end();
  player_close();
  if (it->kind == STREAM_TRACK) {
    stream_play_item(core, it->id, false, answered, NULL);
    return;
  }
  int place = shelf_place(it->id);
  page_open(it, place >= 0 && !pages_open() && !search_on() ? wall_spot(place) : (Spot){.x = on.w / 2, .y = on.h + 140, .size = 140});
}

// What a song says of its album or artist is enough to open them with: their pages know the rest, or ask for it.
void open_album_of(const StreamTrack *t) {
  if (t->album_id) open_thing(&(StreamItem){.id = t->album_id, .kind = STREAM_ALBUM, .source = stream_source_of(t->album_id), .title = t->album, .subtitle = t->artist, .art = t->art});
}
void open_artist(StreamId id, const char *name) {
  if (id) open_thing(&(StreamItem){.id = id, .kind = STREAM_ARTIST, .source = stream_source_of(id), .title = name ? name : "", .subtitle = "Artist"});
}

// ---- the clipboard

static char *copied;
static StreamId *copied_ids;
static uint32_t copied_n;
StreamId pasting;
void copied_songs(const char *text, StreamList songs) {
  free(copied);
  copied = strdup(text);
  copied_n = songs.count;
  copied_ids = realloc(copied_ids, (copied_n + 1) * sizeof *copied_ids);
  memcpy(copied_ids, songs.ids, copied_n * sizeof *copied_ids);
}
void ui_pasted(const char *text) {
  if (!core || !text) return;
  if (!pasting) return settings_link(text);
  StreamId to = pasting;
  pasting = 0;
  if (!copied || strcmp(copied, text)) {                      // not ours: links to songs on Spotify are songs too
    copied_n = 0;
    copied_ids = realloc(copied_ids, (strlen(text) / 5 + 1) * sizeof *copied_ids);
    for (const char *at = text; (at = strstr(at, "track"));) {
      char id[40] = "spotify:track:";
      at += 5;
      if (*at) at++;                                          // the ":" or "/"
      size_t n = strspn(at, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
      if (n != 22) continue;
      memcpy(id + 14, at, n);
      copied_ids[copied_n++] = stream_id(id);
    }
    free(copied);
    copied = strdup(text);
  }
  if (!copied_n) return say("Copy songs to paste them here");
  stream_add_songs(core, to, stream_these(copied_ids, copied_n), answered, NULL);
  char what[48];
  snprintf(what, sizeof what, copied_n == 1 ? "Added 1 song" : "Added %u songs", copied_n);
  say(what);
}

// ---- a frame

static void draw_said(void) {
  if (!*said) return;
  float t = (float)(on.now - said_at);
  float stays = said_undo ? 4.8f : 2.1f;
  if (t > stays + .3f) {
    *said = 0;
    return;
  }
  TextStyle type_ = {.size = 14.5f, .weight = 600, .color = BLACK};
  float back = said_undo ? 74 : 0;
  float a = ease(t, 0, .16f) * (1 - ease(t, stays, stays + .3f)), most = fminf(on.page - 76, 520) - back, wide = az_text_width(said, type_), w = fminf(wide, most);
  int lines = wide > most && !said_undo ? 2 : 1;
  float h = 22 + lines * 18, from = 10 * (1 - ease(t, 0, .2f));
  // Over what plays it is at the top: its buttons are at the foot. Over the keyboard, where there is one.
  float y = player_in() > .5f ? on.top + 18 - from : az_typing() && !on.wide ? on.h * .5f - h : on.h - dock_height() - (dock_height() ? 0 : on.foot) - 18 - h + from;
  Rect r = {on.page / 2 - (w + back) / 2 - 18, y, w + back + 36, h};
  az_shadow((Rect){r.x, r.y + 5, r.w, r.h}, 20, 18, fade(BLACK, .4f * a));
  az_fill(r, 20, (Color){.92f, .92f, .94f, a});
  type_.color.a = a;
  if (lines == 1) az_text(r.x + 18, y + 25, said, within(type_, w));
  else {
    az_clip(r);
    paragraph(r.x + 18, y + 24, most, said, type_, 18, true);
    az_unclip();
  }
  if (said_undo) {
    Rect undo = {r.x + r.w - 72, y, 72, h};
    bool live = t < stays;
    float in = live ? fmaxf(hand(H_UNDO, 0), over(undo) ? .5f : 0) : 0;
    az_fill((Rect){undo.x + 5, y + 5, undo.w - 10, h - 10}, (h - 10) / 2, fade(BLACK, (.88f - .2f * in) * a));
    az_text(undo.x + undo.w / 2, y + 25, "Undo", in_middle((TextStyle){.size = 13.5f, .weight = 640, .color = fade(WHITE, a)}));
    if (live) az_hot(undo, H_UNDO, 0, "Undo");
  }
  if (t < .2f || t > stays - .05f) on.moving = true;
  else az_wake_in(stays - t);
}

// Nothing yet: where music can come from.
static void way_in(const char *name, float y, float a, int what) {
  float w = az_text_width(name, type(16.5f, 620, 1)) + 56;
  Rect r = {on.page / 2 - w / 2, y, w, 48};
  bool first = what == H_CONNECT;
  az_fill(r, 24, fade(WHITE, (first ? pressed(what, 0) ? .75f : 1 : pressed(what, 0) || over(r) ? .20f : .12f) * a));
  az_text(on.page / 2, y + 30, name, in_middle((TextStyle){.size = 16.5f, .weight = 620, .color = fade(first ? BLACK : WHITE, a)}));
  if (a > .9f) az_hot(r, what, 0, name);
}
static void draw_empty(float a) {
  way_in("Connect Spotify", on.h / 2 - 54, a, H_CONNECT);
  if (on.wide) way_in("Add a music folder", on.h / 2 + 8, a, H_FOLDERS);
}

// With the mouse, what it carries: one cover, and how many there are.
static void draw_load(void) {
  if (finger.carries != 1 && !(finger.carries == 2 && finger.x > on.page)) return;
  float x = finger.x + 10, y = finger.y + 8;
  TextStyle t = {.size = 13.5f, .weight = 600, .color = WHITE, .max = 200};
  float wide = fminf(az_text_width(load.title, (TextStyle){.size = 13.5f, .weight = 600}), 200) + 58;
  if (x + wide > on.w - 8) x = finger.x - wide - 6;
  az_shadow((Rect){x, y + 6, wide, 44}, 12, 20, fade(BLACK, .6f));
  az_fill((Rect){x, y, wide, 44}, 12, RGB(0x242428));
  cover_flat((Rect){x + 6, y + 6, 32, 32}, 4, load.art, 1, AZ_NOTE);
  az_text(x + 46, y + 27, load.title, t);
}

static void draw(float w, float h, float scale, double now, Rect safe) {
  if (!core) return;
  on.scale = scale;
  on.w = w;
  on.h = h;
  on.top = on.wide ? 0 : safe.y;
  on.foot = on.wide ? 0 : h - safe.y - safe.h;
  on.now = now;
  on.page = w - beside_width();
  covers_frame();
  kept_frame();
  feeds_frame();
  const AzHot *there = on.px >= 0 ? az_hot_at(on.px, on.py) : NULL;
  found_there = there ? *there : (AzHot){};
  az_at_once = (Rect){};
  az_hot_begin();
  on.covered = az_menu_is_open() || choices_open() || player_is_open() || seeing_cover();

  float player = clampf(player_in(), 0, 1), opened = pages_open() ? clampf(page_in(0), 0, 1) : 0;
  bool player_covers = player >= .985f;
  int all = on.wide ? 0 : az_card_begin(), lowest = on.wide ? 0 : az_card_begin();
  int from = 0;                                               // the first page that isn't wholly under another
  for (int i = 0; i < pages_open(); i++)
    if (page_in(i) >= .985f) from = i;
  bool covered = player_covers || (pages_open() && page_in(from) >= .985f);
  float away = on.wide ? fmaxf(opened, player * .9f) : 0;
  library_frame(covered || search_on());
  int things;
  shelf(&things);

  if (!covered) {
    // One of the two is under the other: only what can be seen is drawn.
    if (search_in() < .985f) {
      wall_draw(fmaxf(away, search_in()));
    } else az_scene_skip();
    if (search_in() > .003f) search_draw(away);
    else az_scene_skip();
    float a = 1 - ease(away, 0, .35f), solid = search_on() ? head_height() + 34 : head_height() * .0f;   // nothing is read through the filters
    if (!things && library_known() && !search_on()) draw_empty(a);
    if (a > 0) {
      Rect strip = {0, 0, w, head_height() + (search_on() ? 38 : 0) + (16)};
      {
        az_behind(strip);
        az_edge(strip, 14, fade(BLACK, .95f * a), 0, -1);
        if (solid > 0) az_fill((Rect){0, 0, w, solid}, 0, fade(BLACK, a * ease(search_in(), .5f, 1)));
        az_gradient((Rect){0, solid, w, solid > 0 ? 18 : head_height()}, 0, fade(BLACK, (solid > 0 ? ease(search_in(), .5f, 1) : .8f) * a), fade(BLACK, 0), 0, 1);
      }
      if (search_in() > .3f) search_chips_draw(away);
      az_behind((Rect){0, 0, w, head_height()});
      head_draw(a);
    }
  } else {
    az_scene_skip();
    az_scene_skip();
  }

  float over_all = 0;                                         // one may be on its way back while the next one comes
  for (int i = 0; i < pages_open(); i++) over_all = fmaxf(over_all, page_over(i));
  if (!on.wide) steps_back(lowest, covered ? 0 : over_all);

  int drawn = 0;
  if (!player_covers)
    for (int i = from; i < pages_open() && drawn < 2; i++, drawn++) {
      int under = on.wide ? 0 : az_card_begin();
      page_draw(i);
      if (!on.wide) steps_back(under, page_over(i + 1));
    }
  for (; drawn < 2; drawn++) {
    az_scene_skip();
    az_scene_skip();
  }
  if (!player_covers) {
    if (beside_width() > 0) beside_draw();
    dock_draw(on.wide ? ease(player, 0, .3f) : 0);
  }
  if (!on.wide) steps_back(all, player_covers || player <= .002f ? 0 : player_over());
  on.covered = az_menu_is_open() || choices_open() || seeing_cover();
  if (player > .002f) player_draw();
  on.covered = az_menu_is_open() || choices_open();
  seen_cover_draw();
  if (az_menu_is_open()) az_menu_draw(w, h, on.wide, safe);
  on.covered = false;
  choices_draw();
  draw_load();
  tip_draw();
  draw_said();
}

static bool step(float dt, double now) {
  if (!core) return false;
  on.now = now;
  bool was = on.moving, slow = on.slow;
  on.moving = on.slow = false;
  library_frame(false);
  settings_frame();
  bool pull = finger.down && finger.moved, moving = was;
  moving |= beside_step(dt);
  on.page = on.w - beside_width();
  moving |= wall_step(dt);
  moving |= search_step(dt);
  moving |= page_step(dt, pull && page_is_pulled());
  moving |= dock_step(dt);
  moving |= player_step(dt, pull);
  moving |= choices_step(dt);
  moving |= seen_cover_step(dt);
  moving |= swipe_step(dt);
  moving |= az_menu_step(dt);
  if (!finger.down) scroll_let_go(true);
  if (!on.wide && finger.down && !finger.moved && !finger.tried && !finger.stopped) {   // a mouse has another button for that
    moving = true;
    if (now - finger.began > PRESS) {
      finger.tried = true;
      finger.held = thing_key(finger.on.what, finger.on.n) != finger.key || hold(finger.on);   // where there is nothing to hold it is a touch yet
    }
  }
  const StreamPlayer *p = stream_player(core);
  hear_step(dt, p && p->status == STREAM_PLAYING);
  stream_release(p);
  moving = moving || on.moving || finger.scrub;
  static double lively;                                       // between two pushes of a wheel nothing moves, and it isn't over
  if (moving || finger.down || now < lively) lively = now;
  az_calm = now - lively > .25;
  return moving || slow || on.slow;
}

// ---- a finger

static Feed *open_feed(void) { return page_feed(); }
static bool key(int k, bool command);

bool hold(AzHot h) {
  int n;
  const StreamItem *all = shelf(&n);
  const StreamItem *it = NULL;
  Feed *f = open_feed();
  if (az_menu_is_open() || choices_open()) return false;
  const StreamPlayer *p = stream_player(core);
  switch (h.what) {
  case H_ROW:
  case H_ROW_MORE:
    if (f && f->picked_n > 1 && row_picked(f, h.n)) choices_for_picked(f, picked_songs(f, h.n));
    else if (f && feed_track(f, h.n)) choices_for_track(feed_track(f, h.n), f, f->rows && h.n < (int)f->rows->count ? f->rows->rows[h.n].key : 0);
    break;
  case H_ITEM:
  case H_ITEM_PLAY: it = h.n < n ? all + h.n : NULL; break;
  case H_FOUND: it = search_item(h.n); break;
  case H_RELEASE: it = page_release_item(h.n); break;
  case H_SEE_COVER: it = f && f->page ? &f->page->item : NULL; break;
  case H_BAR:
  case H_COVER:
  case H_PLAYER_MORE:
    if (p && p->track) choices_for_track(p->track, NULL, 0);
    break;
  default: stream_release(p); return false;
  }
  if (it) choices_for_item(it);
  host.wish(UI_FELT, "grab");
  stream_release(p);
  return true;
}

static void toggle_download(Feed *f) {
  if (!f || !f->page) return;
  if (f->page->coming) stream_stop_download(core, feed_list(f));   // what is here already stays
  else if (f->page->downloaded >= f->page->can_download) {
    stream_remove_download(core, feed_list(f));
    say("Download removed");
  }
  else stream_download(core, feed_list(f), answered, NULL);
}

static void play_feed(Feed *f, bool shuffled) {
  if (!f) return;
  bool now;
  if (!shuffled && plays_from(f->id, &now)) stream_toggle(core);
  else if (f->page && f->page->item.kind == STREAM_SHOW) stream_play_item(core, f->id, shuffled, answered, NULL);
  else stream_play(core, feed_list(f), feed_order(f), 0, f->page ? &f->page->item : NULL, shuffled, answered, NULL);
}


static void act(AzHot h, float y) {
  Feed *f = open_feed();
  const StreamPlayer *p = stream_player(core);
  const StreamTrack *t = p ? p->track : NULL;
  int n;
  const StreamItem *all = shelf(&n);
  switch (h.what) {
  case H_SEARCH: search_begin(NULL); break;
  case H_CLEAR: search_end(); break;
  case H_ME:
    az_type_end();
    settings_open("");
    break;
  case H_SHORTCUT: search_shortcut(h.n); break;
  case H_ITEM:
    if (h.n >= n) break;
    if (all[h.n].kind == STREAM_TRACK) stream_play_item(core, all[h.n].id, false, answered, NULL);
    else page_open(all + h.n, wall_spot(h.n));
    break;
  case H_ITEM_PLAY:
    if (h.n >= n) break;
    if (plays_from(all[h.n].id, NULL)) stream_toggle(core);
    else stream_play_item(core, all[h.n].id, false, answered, NULL);
    break;
  case H_FOUND: search_open(h.n); break;
  case H_RELEASE: page_release(h.n); break;
  case H_NEWEST: page_newest(h.r.y + h.r.h / 2); break;
  case H_ROW:
    if (f) press_row(f, h.n);
    break;
  case H_ROW_MORE:
  case H_PLAYER_MORE: hold(h); break;
  case H_ROW_NEXT:
    if (!f) break;
    stream_play_next(core, picked_songs(f, h.n), answered, NULL);
    say("Plays next");
  host.wish(UI_FELT, "done");
    break;
  case H_SEE_COVER:
    if (f) see_cover(page_art(), page_cover_spot());
    break;
  case H_COVER_AWAY: see_cover_end(); break;
  case H_PILL: page_pill(h.n); break;
  case H_FIND: page_find(); break;
  case H_FIND_END:
    if (f) feed_find(f, "");
    az_type_end();
    break;
  case H_BIO:
    if (f) f->all = !f->all;
    break;
  case H_AGAIN:
    if (f) feed_again(f);
    break;
  case H_PIN:
    if (f && f->page) stream_set_pinned(core, &f->page->item, !stream_is_pinned(core, f->id));
    break;
  case H_STOP_DOWNLOADS: stream_stop_downloads(core); break;
  case H_FORGET: search_forget(h.n); break;
  case H_FORGET_ALL: search_forget(-1); break;
  case H_PROBLEM: settings_open("Spotify"); break;
  case H_QUEUE_CLEAR: stream_queue_clear(core); break;
  case H_ROUTE: {
    char where[64];
    snprintf(where, sizeof where, "%.0f %.0f %.0f %.0f", h.r.x, h.r.y, h.r.w, h.r.h);
    host.wish(UI_ROUTE, where);
    break;
  }
  case H_COLOURS: {
    const char *key = on.wide ? "visualizerMac" : "visualizer";
    stream_set_app_preference(core, key, preference_on(key, !on.wide) ? "false" : "true");
    break;
  }
  case H_MUTE: volume_mute(); break;
  case H_BESIDE_AWAY: beside_close(); break;
  case H_SCRUB:                                               // the top edge of the bar on a phone: touched, not moved
    if (on.wide || player_is_open()) break;
    [[fallthrough]];
  case H_BAR: player_open(PLAYER_COVER); break;
  case H_TOGGLE: stream_toggle(core); break;
  case H_NEXT: stream_next(core); break;
  case H_PREVIOUS: stream_previous(core); break;
  case H_SHUFFLE: stream_set_shuffle(core, !(p && p->shuffle)); break;
  case H_REPEAT: stream_set_repeat(core, !(p && p->repeat)); break;
  case H_LYRICS: beside_choose(PLAYER_LYRICS); break;
  case H_QUEUE: beside_choose(PLAYER_QUEUE); break;
  case H_ADD:
    if (t) choose_playlist(stream_these(&t->id, 1));
    break;
  case H_DISC:
  case H_COVER:
    if (t) open_album_of(t);
    break;
  case H_WHO_ELSE:
    if (t && h.n < (int)t->artist_count) open_artist(t->artists[h.n].id, t->artists[h.n].name);
    break;
  case H_WHO: {
    if (player_is_open() || y > on.h - dock_height()) {
      if (t) open_artist(t->artist_id, t->artist_count ? t->artists[0].name : t->artist);
    } else if (f && f->page) open_artist(f->page->by.id, f->page->by.name);
    break;
  }
  case H_SLEEVE: player_mode(PLAYER_COVER); break;
  case H_LINE: player_line(h.n); break;
  case H_JUMP: queue_jump(h.n); break;
  case H_TAKE_OUT: queue_take_out(h.n); break;
  case H_PLAY: play_feed(f, false); break;
  case H_PLAY_SHUFFLED: play_feed(f, true); break;
  case H_DOWNLOAD: toggle_download(f); break;
  case H_SAVE:
    if (f && f->page) stream_set_saved(core, f->id, !f->page->saved, answered, NULL);
    break;
  case H_MORE:
    if (f && f->page) choices_for_item(&f->page->item);
    else if (f) choose_sort(f);
    break;
  case H_SORT:
    if (f) sort_feed(f, (StreamSort)h.n);
    break;
  case H_CONNECT: settings_open("Spotify"); break;
  case H_FOLDERS: settings_open("Music folders"); break;
  case H_SONG_OUT:
    if (f && f->rows && h.n < (int)f->rows->count) take_out(f->id, &f->rows->rows[h.n].key, 1);
    break;
  case H_DONE:
    if (f) f->editing = false;
    break;
  case H_UNDO:
    said_at = on.now - 60;
    stream_undo(core, undone, NULL);
    break;
  case H_BACK: page_back(); break;
  case H_TOP: page_top(); break;
  case H_CLOSE: player_close(); break;
  case H_CHOICE: choices_pick(h.n); break;
  case H_AWAY:
    if (choices_open()) choices_close();
    else if (az_typing()) az_type_end();
    else if (search_on() && on.wide) search_end();
    break;
  default: az_type_end();
  }
  static const bool felt[] = {[H_ROW] = 1, [H_TOGGLE] = 1, [H_NEXT] = 1, [H_PREVIOUS] = 1, [H_PLAY] = 1, [H_PLAY_SHUFFLED] = 1, [H_SHUFFLE] = 1, [H_REPEAT] = 1, [H_SAVE] = 1, [H_AWAY] = 0};
  if (h.what < (int)sizeof felt && felt[h.what]) host.wish(UI_FELT, NULL);
  stream_release(p);
}

// On a phone the song is moved through by going along its line, from wherever it is: touching the line does nothing.
static bool scrubs_across(void) { return finger.on.what == H_SCRUB && player_is_open() && !on.wide; }

// A drag goes to whatever is on top.
static void drag(float dx, float dy) {
  if (!dy && !finger.across && !finger.edge && !seeing_cover() && !page_is_pulled()) return scroll_slows(-finger.speed_y);   // neither up nor down yet: which of the two it is decides what the finger has
  if (choices_open()) {
    if (!on.wide) choices_drag(dy, finger.speed_y);
  } else if (seeing_cover()) seen_cover_turn(dx, dy);
  else if (finger.edge) page_pull(dx, dy, finger.x0, finger.y0);
  else if (finger.across) {
    int what = finger.on.what;
    if (what == H_ROW || what == H_FOUND || what == H_JUMP) swipe_drag(finger.on, dx, what == H_JUMP || (what == H_ROW && page_feed() && page_feed()->page && page_feed()->page->yours), finger.key);
    else if (search_on_chips(finger.y0) && !pages_open() && !player_is_open()) search_chips_pull(dx);
    else if (scrubs_across()) scrub_part(AZ_MOVE, dx / fmaxf(finger.on.r.w, 1));
    else player_pull(AZ_MOVE, dx, finger.speed_x);
  } else if (player_is_open()) player_drag(finger.x0, finger.y0, dy, finger.speed_y);
  else if (on.wide) return;                                 // a mouse scrolls with its wheel
  else if (page_is_open()) page_drag(dx, dy, finger.x0, finger.y0, finger.speed_y);
  else if (search_on()) {
    az_type_end();
    search_drag(dy, finger.speed_y);
  } else wall_drag(dy, finger.speed_y);
}
static void drop(bool gone, double t) {                       // `gone`: it was taken from us, and nothing was let go of
  bool rests = gone || t - finger.last > .08;                 // by the finger's own time: with nothing moving there are no frames to go by
  float v = rests ? 0 : finger.speed_y, across = rests ? 0 : finger.speed_x;
  scroll_let_go(v != 0);
  choices_drop(v, gone);
  player_drop(v, gone);
  page_drop(across, v, gone);
  search_drop(v, gone);
  if (!gone && !page_is_open() && !player_is_open() && !search_on() && !finger.across) wall_drop();
  swipe_drop(gone);
  if (finger.across && scrubs_across()) scrub_part(gone ? AZ_GONE : AZ_UP, 0);
  if (player_pulls()) player_pull(gone ? AZ_GONE : AZ_UP, 0, across);
}

void swiped(int what, int n, bool right) {
  Feed *f = page_feed();
  const StreamItem *it = what == H_FOUND ? search_item(n) : NULL;
  if (what == H_JUMP) {
    if (!right) return queue_take_out(n);
    const StreamQueue *q = stream_queue(core);
    const StreamTrack *t = queue_track(n);
    if (t) stream_play_next(core, stream_these(&t->id, 1), answered, NULL);
    stream_release(q);
  } else if (what == H_ROW && f && !right) return take_out_picked(f, n);
  else if (what == H_ROW && f) stream_play_next(core, picked_songs(f, n), answered, NULL);
  else if (it && it->kind == STREAM_TRACK) stream_play_next(core, stream_these(&it->id, 1), answered, NULL);
  say("Plays next");
  host.wish(UI_FELT, "done");
}

// Whether a finger that sets off sideways has something to move.
static bool goes_across(void) {
  int what = finger.on.what;
  if (on.wide || choices_open() || az_menu_is_open()) return false;
  if (what == H_ROW) return page_feed() && !player_is_open();
  if (what == H_FOUND) return search_item(finger.on.n) && search_item(finger.on.n)->kind == STREAM_TRACK;
  if (what == H_JUMP || what == H_COVER || what == H_BAR || what == H_SCRUB) return true;
  return search_on_chips(finger.y0) && !pages_open() && !player_is_open();
}

// The list a finger there is on. In a window the wheel moves them, and only what a finger moves there too is held.
static Scroll *list_under(float x, float y) {
  if (finger.on.what == H_CLOSE || finger.on.what == H_SHORTCUT || finger.on.what == H_TOP || (finger.on.what == H_AWAY && choices_open())) return NULL;   // these don't move with it
  if (choices_open()) return choices_scroll();
  if (player_is_open()) return player_scroll(x, y);
  if (on.wide || y > on.h - dock_height() || finger.on.what == H_SEARCH || finger.on.what == H_ME || finger.on.what == H_CLEAR) return NULL;
  return page_is_open() ? page_scroll() : search_on() ? search_scroll() : wall_scroll();
}
// Something in a window is taken along: a song within its own list, or whatever can be put into another.
static bool can_drop(StreamId playlist) { return !strncmp(stream_text(playlist), "stream:playlist:", 16); }
static void lift_load(void) {
  AzHot h = finger.on;
  Feed *f = page_feed();
  if (thing_key(h.what, h.n) != finger.key) return;           // another stands there by now
  int n;
  const StreamItem *all = shelf(&n), *it = h.what == H_ITEM && h.n < n ? all + h.n : h.what == H_FOUND ? search_item(h.n) : h.what == H_RELEASE ? page_release_item(h.n) : NULL;
  const StreamTrack *t = h.what == H_ROW && f ? feed_track(f, h.n) : NULL;
  if (!t && (!it || it->kind == STREAM_ARTIST || it->kind == STREAM_SHOW)) return;
  load.songs = t ? picked_songs(f, h.n) : it->kind == STREAM_TRACK ? stream_these(&it->id, 1) : stream_songs_of(it->id);
  if (load.songs.kind == STREAM_THESE) {
    load.ids = realloc(load.ids, (load.songs.count + 1) * sizeof *load.ids);
    memcpy(load.ids, load.songs.ids, load.songs.count * sizeof *load.ids);
    load.songs.ids = load.ids;
  }
  if (load.songs.kind == STREAM_THESE && load.songs.count > 1) snprintf(load.title, sizeof load.title, "%u songs", load.songs.count);
  else copy_text(load.title, sizeof load.title, t ? t->title : it->title);
  copy_text(load.art, sizeof load.art, t ? art_of_song(t) : art_of(it));
  finger.carries = t && load.songs.count == 1 && song_can_move(f) ? 2 : 1;
  if (finger.carries == 2) song_grip(f, AZ_TOUCH, h.n, finger.y0, h.r.h);
}
static void drop_load(float x, float y) {
  if (beside_open() && beside_mode() == PLAYER_QUEUE && x > on.page) {
    stream_play_later(core, load.songs, answered, NULL);
    return say("Added to the queue");
  }
  const AzHot *h = az_hot_at(x, y);
  int n;
  const StreamItem *all = shelf(&n);
  if (!h || h->what != H_ITEM || h->n >= n || !can_drop(all[h->n].id)) return;
  if (load.songs.kind == STREAM_SONGS_OF && load.songs.of == all[h->n].id) return;
  char what[256];
  snprintf(what, sizeof what, "Added to “%.200s”", all[h->n].title);
  stream_add_songs(core, all[h->n].id, load.songs, answered, NULL);
  say_undo(what);
}

static void touch(AzPhase phase, float x, float y, double t) {
  if (!core) return;
  if (on.wide && phase <= AZ_UP) on.px = x, on.py = y;        // a button held down doesn't stop it from being there
  if (on.wide && phase == AZ_TOUCH && az_clicks > 1 && (did_last == H_ITEM || did_last == H_ROW || did_last == H_RELEASE || did_last == H_NEWEST || did_last == H_FOUND || did_last == H_JUMP || did_last == H_COVER || did_last == H_DISC)) {
    finger.down = false;                                      // the second click of two means the first
    return;
  }
  if (az_menu_is_open() && !choices_open()) {
    az_menu_touch(phase == AZ_GONE ? 2 : (int)phase, x, y, t);
    return;
  }
  if (phase == AZ_TOUCH) {
    const AzHot *h = az_hot_at(x, y);
    finger = (typeof(finger)){.down = true, .x0 = x, .y0 = y, .x = x, .y = y, .began = t, .last = t, .on = h ? *h : (AzHot){}};
    if (finger.on.what == H_SCRUB && on.wide) finger.scrub = true;
    if (finger.scrub) scrub(phase, x, finger.on);
    if (finger.on.what == H_VOLUME) volume_set(x, finger.on);
    if (finger.on.what == H_SCROLL) scroll_bar_touch(phase, finger.on.n, y);
    did_last = 0;
    if (finger.on.what == H_DISC) disc_touch(phase, x, y);
    if (finger.on.what == H_GRIP) queue_grip(phase, finger.on.n, y);
    if (finger.on.what == H_SONG_GRIP) song_grip(open_feed(), phase, finger.on.n, y, finger.on.r.h);
    finger.key = thing_key(finger.on.what, finger.on.n);
    Scroll *list = list_under(x, y);
    finger.stopped = list && scroll_catch(list);
    return;
  }
  if (!finger.down) return;
  if (finger.on.what == H_DISC) {
    bool moved = disc_touch(phase, x, y);
    if (phase >= AZ_UP) finger.down = false;
    if (phase == AZ_UP && !moved) act(finger.on, y);
    return;
  }
  if (finger.on.what == H_SCROLL) {
    scroll_bar_touch(phase, finger.on.n, y);
    if (phase >= AZ_UP) finger.down = false;
    return;
  }
  if (on.wide && !seeing_cover() && finger.on.what != H_GRIP && finger.on.what != H_SONG_GRIP && finger.on.what != H_VOLUME && !finger.scrub) {
    // A click is where it is let go of, however long and shaky it was.
    if (!finger.carries && phase == AZ_MOVE && hypotf(x - finger.x0, y - finger.y0) > SLACK && !finger.slid) finger.slid = true, lift_load();
    bool goes_ = finger.carries == 2 && song_goes_to() >= 0 && song_goes_to() != finger.on.n;
    if (finger.carries == 2) song_grip(open_feed(), phase == AZ_UP && x > on.page ? AZ_GONE : phase, finger.on.n, x > on.page ? finger.y0 : y, finger.on.r.h);
    finger.x = x;
    finger.y = y;
    if (phase < AZ_UP) return;
    int carried_ = finger.carries;
    finger.down = false;
    finger.carries = 0;
    const AzHot *there = az_hot_at(x, y);
    bool same = there && there->what == finger.on.what && there->n == finger.on.n && thing_key(there->what, there->n) == finger.key;
    if (phase == AZ_UP && same && !goes_) did_last = there->what, act(*there, y);
    else if (phase == AZ_UP && carried_) drop_load(x, y);
    return;
  }
  float dx = x - finger.x, dy = y - finger.y, dt = fmaxf((float)(t - finger.last), 1 / 1000.f);
  if (finger.scrub || finger.on.what == H_GRIP || finger.on.what == H_SONG_GRIP || finger.on.what == H_VOLUME) {
    if (finger.scrub) scrub(phase, x, finger.on);
    else if (finger.on.what == H_VOLUME) volume_set(x, finger.on);
    else if (finger.on.what == H_SONG_GRIP) song_grip(open_feed(), phase, finger.on.n, y, finger.on.r.h);
    else queue_grip(phase, finger.on.n, y);
    finger.x = x;
    if (phase >= AZ_UP) finger.down = finger.scrub = false;
    return;
  }
  if (finger.held && choices_open() && !on.wide) {            // the finger that asked goes on to what it wants
    finger.slid |= hypotf(x - finger.x0, y - finger.y0) > SLACK;
    const AzHot *h = finger.slid ? az_hot_at(x, y) : NULL;
    int n = h && h->what == H_CHOICE ? h->n : -1;
    if (n != choices_under(n) && n >= 0) host.wish(UI_FELT, NULL);
    if (phase < AZ_UP) return;
    finger.down = false;
    choices_under(-1);
    if (phase == AZ_UP && n >= 0) act(*h, y);
    return;
  }
  if (finger.lifts) {
    finger.y = y;
    float v = mix(finger.speed_y, dy / dt, 1 - expf(-dt * 60));
    if (phase == AZ_MOVE) finger.speed_y = v;
    player_lift(phase, dy, t - finger.last > .08 ? 0 : finger.speed_y);
    finger.last = phase == AZ_MOVE ? t : finger.last;
    if (phase >= AZ_UP) finger.down = finger.lifts = false;
    return;
  }
  if (!finger.moved && !finger.held && hypotf(x - finger.x0, y - finger.y0) > SLACK) {
    finger.moved = true;
    bool sideways = fabsf(x - finger.x0) > fabsf(y - finger.y0);
    finger.edge = sideways && !on.wide && x > finger.x0 && finger.x0 < 24 && page_is_open() && !player_is_open() && !choices_open() && !seeing_cover();
    finger.across = sideways && !finger.edge && goes_across();
    dx = dy = 0;                                              // it starts from here, without a jump
  }
  if (phase == AZ_MOVE) {
    float k = 1 - expf(-dt * 60);
    finger.speed_x = mix(finger.speed_x, dx / dt, k);
    finger.speed_y = mix(finger.speed_y, dy / dt, k);
    if (finger.moved && !finger.held) {
      bool bar = !on.wide && !finger.across && (finger.on.what == H_BAR || finger.on.what == H_SCRUB) && !player_is_open();
      if (bar) {                                              // the bar is pulled up into the player
        if (y < finger.y0) {
          finger.lifts = true;
          player_lift(AZ_TOUCH, 0, 0);
        }
      } else drag(dx, dy);
    }
    finger.x = x;
    finger.y = y;
    finger.last = t;
    return;
  }
  finger.down = false;
  if (finger.moved) {
    drop(phase == AZ_GONE, t);
    return;
  }
  scroll_let_go(false);
  if (finger.held || finger.stopped || phase == AZ_GONE || thing_key(finger.on.what, finger.on.n) != finger.key) return;
  const AzHot *h = az_hot_at(x, y);
  if (h && h->what == finger.on.what && h->n == finger.on.n) act(*h, y);
}

void finger_ends(void) {
  if (finger.down) touch(AZ_GONE, finger.x, finger.y, finger.last);
}

static void pinch(AzPhase phase, float scale, float x, float y) {
  if (!core) return;
  if (finger.down) touch(AZ_GONE, finger.x, finger.y, finger.last);   // two fingers: the one before let go
  finger.down = false;
  if (phase >= AZ_UP || (!page_is_open() && !player_is_open() && !search_on() && !az_menu_is_open())) wall_pinch(phase, scale, x, y);
}

// Two fingers to the right go back.
static bool goes_back(AzWheel how, float dx, float dy) {
  static float side, down;
  static bool other;                                          // up or down, or done already
  if (how == AZ_LIFTED || how == AZ_STILL) return side = down = 0, other = false;
  if (how != AZ_FINGERS || other) return false;
  side += dx;
  down += dy;
  if (fabsf(side) + fabsf(down) < 8) return false;            // not to be told yet
  if (fabsf(side) < fabsf(down) * 1.5f) return other = true, false;
  if (side > -72) return true;
  other = true;
  if (page_is_open() || player_is_open()) key(27, false);
  return true;
}
static void wheel(AzWheel how, float dx, float dy, float x, float y) {
  if (!core) return;
  const AzHot *at = on.wide ? az_hot_at(x, y) : NULL;
  if (at && !choices_open() && !az_menu_is_open() && (at->what == H_VOLUME || at->what == H_MUTE)) return how == AZ_MOMENTUM ? (void)0 : volume_nudge(-dy * (how == AZ_NOTCH ? 1 / 32.f : 1 / 256.f));
  if (on.wide && !choices_open() && !az_menu_is_open() && !(search_on_chips(y) && !page_is_open()) && goes_back(how, dx, dy)) return;
  if (choices_open()) choices_wheel(how, dy);
  else if (az_menu_is_open()) az_menu_scroll(how == AZ_NOTCH ? dy * 24 : dy, x);
  else if (seeing_cover()) return;
  else if (player_is_open() || (beside_width() > 0 && x > on.page)) player_wheel(how, dy);
  else if (search_on_chips(y) && !pages_open() && fabsf(dx) > fabsf(dy)) search_chips_pull(-dx);
  else if (page_is_open()) page_wheel(how, dy);
  else if (search_on()) search_wheel(how, dy);
  else wall_wheel(how, dy);
}
static void pointer(float x, float y) {
  on.px = x;
  on.py = y;
  if (x >= 0) wall_pointed(), choices_under(-1);
  if (x >= 0 && on.w > 0) on.sway = (Vec2){(x / on.w - .5f) * .5f, (.5f - y / on.h) * .3f};   // the light leans after the pointer
}
static void sway(float x, float y) {
  if (az_still) return;
  Vec2 to = {clampf(x * 1.6f, -.5f, .5f), clampf(y * 1.2f, -.4f, .4f)};
  if (hypotf(to.x - on.sway.x, to.y - on.sway.y) < .02f || az_menu_is_open()) return;   // a hand is never quite still
  on.sway = (Vec2){mix(on.sway.x, to.x, .35f), mix(on.sway.y, to.y, .35f)};
  if (!player_is_open() || player_in() < .98f) az_wake();
}
static void secondary(float x, float y) {
  if (!core) return;
  const AzHot *h = az_hot_at(x, y);
  on.px = x;
  on.py = y;
  if (choices_open()) {                                       // for another thing: the list goes there
    int n;
    const AzHot *all = az_hots(&n);
    if (h && (h->what == H_CHOICE || h->what == H_NONE)) return;
    while (n && all[n - 1].what != H_AWAY) n--;
    for (h = NULL, n--; n-- > 0 && !h;) {
      Rect r = all[n].r;
      if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) h = all + n;
    }
    choices_close();
  }
  if (h) hold(*h);
}

static bool key(int k, bool command) {
  if (!core) return false;
  if (command && k == 'z') return stream_undo(core, undone, NULL), true;
  if (!command && choices_open() && choices_key(k)) return true;
  if (!command && az_menu_is_open() && !choices_open() && k != 27 && az_menu_key(k)) return true;
  if (command) return az_menu_is_open() || choices_open() || player_is_open() ? false : edit_key(page_keyed(), k);
  if (k == 127 && player_is_open() && on.wide) return player_key(k);
  if (k == 127 && !az_typing()) return page_is_open() && !player_is_open() && edit_key(page_keyed(), k);
  if (k == 27) {
    if (choices_open()) choices_close();
    else if (az_menu_is_open()) az_menu_close();
    else if (seeing_cover()) see_cover_end();
    else if (player_is_open()) player_close();
    else if (page_is_open() && az_typing_is("find")) {
      feed_find(page_keyed(), "");
      az_type_end();
    } else if (page_is_open() && page_keyed()->picked_n) picked_clear(page_keyed());
    else if (page_is_open()) page_back();
    else if (search_on()) search_end();
    else if (beside_open()) beside_close();
    else return false;
    return true;
  }
  if (az_menu_is_open() || choices_open()) return false;
  if (k == '?') {                                             // a letter typed with no field open
    if (player_is_open()) player_close();
    see_cover_end();
    pages_back();                                             // the search is under them
    search_begin(search_on() ? NULL : "");
    return true;
  }
  if (player_is_open()) {                                     // five seconds on or back
    if (on.wide && player_key(k)) return true;
    if (!on.wide || (k != 'l' && k != 'r')) return false;
    float to = song_at() + (k == 'r' ? 5 : -5);
    stream_seek(core, (uint32_t)(fmaxf(to, 0) * 1000));
    return true;
  }
  if (search_on() && !page_is_open()) return search_key(k);
  if (az_typing() || !on.wide) return false;
  return page_is_open() ? page_key(k) : wall_key(k);
}

static void typed(const char *id, const char *text, bool done) {
  if (!core) return;
  if (!strcmp(id, "search")) search_typed(text);
  else if (!strcmp(id, "find")) {
    if (page_feed()) feed_find(page_feed(), text);
  }
  else settings_typed(id, text, done);
}

// ---- for a screen reader

static void press(int what, int n) {
  if (!core) return;
  int count;
  const AzHot *all = az_hots(&count);
  while (count-- && !(all[count].what == what && all[count].n == n)) {}
  if (count < 0) return;
  AzHot h = all[count];
  if (what >= AZ_MENU && !choices_open()) {
    az_menu_touch(0, h.r.x + h.r.w / 2, h.r.y + h.r.h / 2, on.now);
    az_menu_touch(2, h.r.x + h.r.w / 2, h.r.y + h.r.h / 2, on.now);
  } else if (what != H_SCRUB && what != H_VOLUME) act(h, h.r.y + h.r.h / 2);
}
static AzValue value(int what, int n) {
  AzValue v = {};
  if (!core) return v;
  const StreamPlayer *p = stream_player(core);
  Feed *f = page_feed();
  bool shuffle = p && p->shuffle, repeat = p && p->repeat;
  float total = p && p->track ? p->track->duration_ms / 1000.f : 0;
  stream_release(p);
  switch (what) {
  case H_SCRUB: {
    char at[16], all[16];
    clock_text(at, song_at());
    clock_text(all, total);
    v.kind = AZ_SLIDER;
    snprintf(v.text, sizeof v.text, "%s of %s", at, all);
    break;
  }
  case H_VOLUME:
    v.kind = AZ_SLIDER;
    snprintf(v.text, sizeof v.text, "%d%%", (int)lroundf(volume_now() * 100));
    break;
  case H_SHUFFLE: v = (AzValue){.kind = AZ_SWITCH, .on = shuffle}; break;
  case H_REPEAT: v = (AzValue){.kind = AZ_SWITCH, .on = repeat}; break;
  case H_LYRICS: v = (AzValue){.kind = AZ_SWITCH, .on = beside_open() && beside_mode() == PLAYER_LYRICS}; break;
  case H_QUEUE: v = (AzValue){.kind = AZ_SWITCH, .on = beside_open() && beside_mode() == PLAYER_QUEUE}; break;
  case H_SAVE: v = (AzValue){.kind = AZ_SWITCH, .on = f && f->page && f->page->saved}; break;
  default:
    if (what == AZ_MENU) v = az_menu_value(n);
  }
  return v;
}
static void nudge(int what, int n, int by) {
  (void)n;
  if (!core) return;
  if (what == H_VOLUME) volume_nudge(by / 16.f);
  if (what == H_SCRUB) stream_seek(core, (uint32_t)(fmaxf(song_at() + by * 15, 0) * 1000));
}

// ---- from outside

AzApp ui_open(StreamCore *c, UiHost h, bool wide) {
  core = c;
  host = h;
  on.wide = wide;
  az_on_text = typed;
  return (AzApp){.press = press, .value = value, .nudge = nudge, .forgot = covers_forget, .step = step, .draw = draw, .touch = touch, .pinch = pinch, .wheel = wheel, .pointer = pointer, .secondary = secondary, .key = key, .sway = sway};
}
// The library is closed: nothing of it is held or shown any more, and nothing is drawn until there is another.
void ui_close(void) {
  if (!core) return;
  az_menu_close();
  while (az_menu_step(1)) {}
  choices_reset();
  pages_close();
  search_close();
  library_close();
  wall_close();
  feeds_close();
  player_reset();
  dock_reset();
  scroll_let_go(false);
  finger = (typeof(finger)){};
  swipe = (struct Swipe){.n = -1};
  *said = 0;
  core = NULL;
}
void ui_say(const char *text) { say(text); }
void ui_show(const StreamItem *item) {
  if (!core) return;
 open_thing(item); }
void ui_search(const char *q) {
  if (!core) return;
  player_close();
  choices_close();
  az_menu_close();
  see_cover_end();
  pages_back();
  search_begin(q);
}
void ui_settings(const char *page) {
  if (!core) return;
 settings_open(page); }
void ui_player(int mode) {
  if (!core) return;
  if (mode < 0) player_close();
  else player_open((PlayerMode)mode);
}
bool ui_back(void) {
  if (!core) return false;
  return key(27, false);
}
int ui_is_beside(void) { return beside_open() ? beside_mode() == PLAYER_LYRICS ? 1 : 2 : 0; }
void ui_beside(int mode) {
  if (core) beside_choose((PlayerMode)mode);
}
void ui_refresh(void) {
  if (core) wall_refresh();
}
void ui_new_playlist(bool import) {
  if (!core) return;
 name_playlist(0, NULL, import); }
bool ui_cover_at(int i, char art[512]) {
  int n = 0;
  const StreamItem *all = core ? shelf(&n) : NULL;
  if (i >= n) return false;
  snprintf(art, 512, "%s", all[i].kind == STREAM_ARTIST ? all[i].art : art_of(all + i));
  return true;
}
void ui_forget_pictures(void) { covers_forget(); }
