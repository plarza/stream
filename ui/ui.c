// The whole of it: which screen is on top, and what a finger, a wheel or a key does there.
#include "app.h"

Screen on = {.px = -1, .py = -1};
StreamCore *core;
UiHost host;

static struct {
  bool down, moved, held, scrub, across;
  float x0, y0, x, y, speed_x, speed_y;
  double began, last;
  AzHot on;
} finger;
static char said[256];
static double said_at = -100;
static const float PRESS = .42f;                              // seconds until a still finger holds
static const float SLACK = 8;                                 // a finger that moves less than this touches

bool pressed(int what, int n) { return finger.down && !finger.moved && !finger.held && finger.on.what == what && finger.on.n == n; }

void say(const char *text) {
  if (!text || !*text) return;
  snprintf(said, sizeof said, "%s", text);
  said_at = on.now;
}
void answered(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->error != STREAM_OK) say(a->message);
}

void open_thing(const StreamItem *it) {
  if (!it) return;
  az_menu_close();
  choices_close();
  player_close();
  int place = shelf_place(it->id);
  if (place >= 0 && on.wide) {
    while (pages_open() && page_in(pages_open() - 1) > 0) {
      int n = pages_open();
      page_back();
      if (n == pages_open()) break;
    }
    search_end();
    flow_to(place, false);
    return;
  }
  Spot from = place >= 0 && !pages_open() && !search_on() ? wall_spot(place) : (Spot){.x = on.w / 2, .y = on.h + 140, .size = 140};
  page_open(it, from);
}

// ---- a frame

static void draw_said(void) {
  if (!*said) return;
  float t = (float)(on.now - said_at);
  if (t > 2.4f) return;
  float a = ease(t, 0, .16f) * (1 - ease(t, 2.1f, 2.4f)), w = fminf(az_text_width(said, type(14.5f, 580, 1)), on.w - 90);
  float y = on.h - dock_height() - (dock_height() ? 0 : on.foot) - 58 + 10 * (1 - ease(t, 0, .2f));
  Rect r = {on.w / 2 - w / 2 - 18, y, w + 36, 40};
  az_fill(r, 20, (Color){.92f, .92f, .94f, a});
  az_text(on.w / 2, y + 25, said, within(in_middle((TextStyle){.size = 14.5f, .weight = 600, .color = fade(BLACK, a)}), w + 2));
  on.moving = true;
}

// Nothing yet: where music can come from.
static void way_in(const char *name, float y, float a, int what) {
  float w = az_text_width(name, type(16.5f, 620, 1)) + 56;
  Rect r = {on.w / 2 - w / 2, y, w, 48};
  bool first = what == H_CONNECT;
  az_fill(r, 24, fade(WHITE, (first ? pressed(what, 0) ? .75f : 1 : pressed(what, 0) || over(r) ? .20f : .12f) * a));
  az_text(on.w / 2, y + 30, name, in_middle((TextStyle){.size = 16.5f, .weight = 620, .color = fade(first ? BLACK : WHITE, a)}));
  if (a > .9f) az_hot(r, what, 0, name);
}
static void draw_empty(float a) {
  way_in("Connect Spotify", on.h / 2 - 54, a, H_CONNECT);
  if (on.wide) way_in("Add a music folder", on.h / 2 + 8, a, H_FOLDERS);
}

static void draw(float w, float h, float scale, double now, Rect safe) {
  if (!core) return;
  (void)scale;
  on.w = w;
  on.h = h;
  on.top = on.wide ? 0 : safe.y;
  on.foot = on.wide ? 0 : h - safe.y - safe.h;
  on.now = now;
  covers_frame();
  kept_frame();
  feeds_frame();
  az_hot_begin();

  float player = clampf(player_in(), 0, 1), opened = pages_open() ? clampf(page_in(0), 0, 1) : 0;
  bool player_covers = player >= .985f;
  int from = 0;                                               // the first page that isn't wholly under another
  for (int i = 0; i < pages_open(); i++)
    if (page_in(i) >= .985f) from = i;
  bool covered = player_covers || (pages_open() && page_in(from) >= .985f);
  float away = fmaxf(opened, player * .9f);
  library_frame(covered || search_on());
  int things;
  shelf(&things);

  if (!covered) {
    // One of the two is under the other: only what can be seen is drawn.
    if (search_in() < .985f) {
      if (on.wide) flow_draw(fmaxf(away, search_in()));
      else wall_draw(fmaxf(away, search_in()), pages_open() && !search_on() && page_in(0) > .002f ? page_id(0) : 0);
    } else az_scene_skip();
    if (search_in() > .003f) search_draw(away);
    else az_scene_skip();
    float a = 1 - ease(away, 0, .35f);
    if (!things && library_known() && !search_on()) draw_empty(a);
    if (a > 0) {
      Rect strip = {0, 0, w, head_height() + (search_on() ? 38 : 0) + (on.wide ? 0 : 16)};
      if (!on.wide || search_on()) {
        az_behind(strip);
        az_edge(strip, 14, fade(BLACK, .95f * a), 0, -1);
        az_gradient((Rect){0, 0, w, head_height()}, 0, fade(BLACK, .8f * a), fade(BLACK, 0), 0, 1);
      }
      if (search_in() > .3f) search_chips_draw(away);
      az_behind((Rect){0, 0, w, head_height()});
      head_draw(a);
    }
  } else {
    az_scene_skip();
    az_scene_skip();
  }

  int drawn = 0;
  if (!player_covers)
    for (int i = from; i < pages_open() && drawn < 2; i++, drawn++) page_draw(i);
  for (; drawn < 2; drawn++) {
    az_scene_skip();
    az_scene_skip();
  }
  if (!player_covers) dock_draw(ease(player, 0, .3f));
  if (player > .002f) player_draw();
  if (az_menu_is_open()) az_menu_draw(w, h, on.wide);
  choices_draw();
  draw_said();
}

static bool step(float dt, double now) {
  if (!core) return false;
  on.now = now;
  bool was = on.moving;
  on.moving = false;
  library_frame(false);
  settings_frame();
  bool pull = finger.down && finger.moved, moving = was;
  moving |= on.wide ? flow_step(dt) : wall_step(dt);
  moving |= search_step(dt);
  moving |= page_step(dt, pull && page_is_pulled());
  moving |= dock_step(dt);
  moving |= player_step(dt, pull);
  moving |= choices_step(dt);
  moving |= az_menu_step(dt);
  if (finger.down && !finger.moved && !finger.held) {
    moving = true;
    if (now - finger.began > PRESS) {
      finger.held = true;
      hold(finger.on);
    }
  }
  // A line's crawl needs a frame now and then; that alone doesn't keep the screen awake.
  const StreamPlayer *p = stream_player(core);
  if (p && p->status == STREAM_PLAYING) moving |= on.moving;
  stream_release(p);
  return moving || on.moving || finger.scrub;
}

// ---- a finger

static Feed *open_feed(void) { return page_feed() ? page_feed() : on.wide ? flow_feed() : NULL; }

void hold(AzHot h) {
  int n;
  const StreamItem *all = shelf(&n);
  const StreamItem *it = NULL;
  Feed *f = open_feed();
  if (az_menu_is_open() || choices_open()) return;
  const StreamPlayer *p = stream_player(core);
  switch (h.what) {
  case H_ROW:
  case H_ROW_MORE:
    if (f && feed_track(f, h.n)) choices_for_track(feed_track(f, h.n), f, f->rows && h.n < (int)f->rows->count ? f->rows->rows[h.n].key : 0);
    break;
  case H_ITEM: it = h.n < n ? all + h.n : NULL; break;
  case H_FLOW: it = n ? all + ((h.n % n) + n) % n : NULL; break;
  case H_FOUND: it = search_item(h.n); break;
  case H_RELEASE: it = f && f->page && h.n < (int)f->page->release_count ? &f->page->releases[h.n].item : NULL; break;
  case H_BAR:
  case H_COVER:
    if (p && p->track) choices_for_track(p->track, NULL, 0);
    break;
  default: stream_release(p); return;
  }
  if (it) choices_for_item(it);
  host.wish(UI_FELT, NULL);
  stream_release(p);
}

static void toggle_download(Feed *f) {
  if (!f || !f->page) return;
  if (f->page->downloaded >= f->page->can_download) stream_remove_download(core, feed_list(f));
  else if (f->page->coming) stream_stop_downloads(core);
  else stream_download(core, feed_list(f), answered, NULL);
}

static void play_feed(Feed *f, bool shuffled) {
  if (!f) return;
  bool now;
  if (!shuffled && plays_from(f->id, &now)) stream_toggle(core);
  else if (f->page) stream_play_item(core, f->id, shuffled, answered, NULL);
  else stream_play(core, feed_list(f), feed_order(f), 0, NULL, shuffled, answered, NULL);
}

static void opened_artist(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->item) open_thing(a->item);
}

static void act(AzHot h, float y) {
  Feed *f = open_feed();
  const StreamPlayer *p = stream_player(core);
  const StreamTrack *t = p ? p->track : NULL;
  int n;
  const StreamItem *all = shelf(&n);
  (void)y;
  switch (h.what) {
  case H_SEARCH: search_begin(NULL); break;
  case H_CLEAR: search_end(); break;
  case H_ME:
    az_type_end();
    settings_open("");
    break;
  case H_SHORTCUT: search_shortcut(h.n); break;
  case H_ITEM:
    if (h.n < n) page_open(all + h.n, wall_spot(h.n));
    break;
  case H_FLOW: flow_press(h.n); break;
  case H_FOUND: search_open(h.n); break;
  case H_RELEASE: page_release(h.n); break;
  case H_ROW:
    if (f) play_row(f, h.n);
    break;
  case H_ROW_MORE: hold(h); break;
  case H_BAR: player_open(PLAYER_COVER); break;
  case H_TOGGLE: stream_toggle(core); break;
  case H_NEXT: stream_next(core); break;
  case H_PREVIOUS: stream_previous(core); break;
  case H_SHUFFLE: stream_set_shuffle(core, !(p && p->shuffle)); break;
  case H_REPEAT: stream_set_repeat(core, !(p && p->repeat)); break;
  case H_LYRICS: player_choose(PLAYER_LYRICS); break;
  case H_QUEUE: player_choose(PLAYER_QUEUE); break;
  case H_ADD:
    if (t) choose_playlist(stream_these(&t->id, 1));
    break;
  case H_COVER:
    if (on.wide || !t) break;
    choices_for_track(t, NULL, 0);
    break;
  case H_WHO: {
    StreamId who = player_is_open() ? t ? t->artist_id : 0 : f && f->page ? f->page->by.id : 0;
    if (who) stream_look_up(core, who, opened_artist, NULL);
    break;
  }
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
    if (f && f->rows && h.n < (int)f->rows->count) stream_remove_songs(core, f->id, &f->rows->rows[h.n].key, 1);
    break;
  case H_DONE:
    if (f) f->editing = false;
    break;
  case H_BACK: page_back(); break;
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

// A drag goes to whatever is on top.
static void drag(float dx, float dy) {
  if (choices_open()) {
    if (!on.wide) choices_drag(dy, finger.speed_y);
  } else if (player_is_open()) player_drag(finger.x0, finger.y0, dy, finger.speed_y);
  else if (finger.across) {
    if (on.wide) flow_drag(AZ_MOVE, dx, finger.y0);
  } else if (on.wide) return;                                 // a mouse scrolls with its wheel
  else if (pages_open()) page_drag(dy, finger.speed_y);
  else if (search_on()) {
    az_type_end();
    search_drag(dy, finger.speed_y);
  } else wall_drag(dy, finger.speed_y);
}
static void drop(void) {
  float v = finger.speed_y;
  if (on.now - finger.last > .08) v = 0;                      // it had come to rest
  choices_drop(v);
  player_drop(v);
  page_drop(v);
  search_drop(v);
  // Sideways on the bar goes to the next song or the one before.
  bool bar = finger.on.what == H_BAR || finger.on.what == H_SCRUB;
  if (finger.across && !on.wide && bar && fabsf(finger.x - finger.x0) > 40) {
    if (finger.x < finger.x0) stream_next(core);
    else stream_previous(core);
    host.wish(UI_FELT, NULL);
  }
  if (finger.across && on.wide) flow_drag(AZ_UP, 0, finger.y0);
}

static void touch(AzPhase phase, float x, float y, double t) {
  if (!core) return;
  if (az_menu_is_open() && !choices_open()) {
    az_menu_touch(phase == AZ_GONE ? 2 : (int)phase, x, y, t);
    return;
  }
  if (phase == AZ_TOUCH) {
    const AzHot *h = az_hot_at(x, y);
    finger = (typeof(finger)){.down = true, .x0 = x, .y0 = y, .x = x, .y = y, .began = t, .last = t, .on = h ? *h : (AzHot){}};
    if (finger.on.what == H_SCRUB && (player_is_open() || on.wide)) finger.scrub = true;
    if (finger.scrub) scrub(phase, x, finger.on);
    if (finger.on.what == H_GRIP) queue_grip(phase, finger.on.n, y);
    if (finger.on.what == H_SONG_GRIP) song_grip(open_feed(), phase, finger.on.n, y);
    return;
  }
  if (!finger.down) return;
  float dx = x - finger.x, dy = y - finger.y, dt = fmaxf((float)(t - finger.last), 1 / 1000.f);
  if (finger.scrub || finger.on.what == H_GRIP || finger.on.what == H_SONG_GRIP) {
    if (finger.scrub) scrub(phase, x, finger.on);
    else if (finger.on.what == H_SONG_GRIP) song_grip(open_feed(), phase, finger.on.n, y);
    else queue_grip(phase, finger.on.n, y);
    finger.x = x;
    if (phase >= AZ_UP) finger.down = finger.scrub = false;
    return;
  }
  if (!finger.moved && !finger.held && hypotf(x - finger.x0, y - finger.y0) > SLACK) {
    finger.moved = true;
    bool home = !pages_open() && !player_is_open() && !search_on() && !choices_open(), bar = finger.on.what == H_BAR || finger.on.what == H_SCRUB;
    finger.across = fabsf(x - finger.x0) > fabsf(y - finger.y0) && ((on.wide && home) || (!on.wide && bar && !player_is_open()));
    dx = dy = 0;                                              // it starts from here, without a jump
  }
  if (phase == AZ_MOVE) {
    float k = 1 - expf(-dt * 60);
    finger.speed_x = mix(finger.speed_x, dx / dt, k);
    finger.speed_y = mix(finger.speed_y, dy / dt, k);
    if (finger.moved && !finger.held) {
      bool bar = !on.wide && !finger.across && (finger.on.what == H_BAR || finger.on.what == H_SCRUB) && !player_is_open();
      if (bar) {                                              // the bar is pulled up into the player
        if (y < finger.y0 - 24) {
          player_open(PLAYER_COVER);
          finger.down = false;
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
    drop();
    return;
  }
  if (finger.held || phase == AZ_GONE) return;
  const AzHot *h = az_hot_at(x, y);
  if (h && h->what == finger.on.what && h->n == finger.on.n) act(*h, y);
}

static void pinch(AzPhase phase, float scale, float x, float y) {
  if (!core) return;
  finger.down = false;
  if (!on.wide && !pages_open() && !player_is_open() && !search_on() && !az_menu_is_open()) wall_pinch(phase, scale, x, y);
}

static void wheel(AzWheel how, float dx, float dy, float x, float y) {
  if (!core) return;
  if (choices_open()) choices_wheel(how, dy);
  else if (az_menu_is_open()) az_menu_scroll(how == AZ_NOTCH ? dy * 24 : dy);
  else if (player_is_open()) player_wheel(how, dy);
  else if (pages_open()) page_wheel(how, dy);
  else if (search_on()) search_wheel(how, dy);
  else if (on.wide) flow_wheel(how, dx, dy, x, y);
  else wall_wheel(how, dy);
}
static void pointer(float x, float y) {
  on.px = x;
  on.py = y;
  if (x >= 0 && on.w > 0) on.sway = (Vec2){(x / on.w - .5f) * .5f, (.5f - y / on.h) * .3f};   // the light leans after the pointer
}
static void sway(float x, float y) {
  Vec2 to = {clampf(x * 1.6f, -.5f, .5f), clampf(y * 1.2f, -.4f, .4f)};
  if (hypotf(to.x - on.sway.x, to.y - on.sway.y) < .006f) return;
  on.sway = (Vec2){mix(on.sway.x, to.x, .35f), mix(on.sway.y, to.y, .35f)};
  if (!player_is_open() || player_in() < .98f) az_wake();
}
static void secondary(float x, float y) {
  if (!core) return;
  const AzHot *h = az_hot_at(x, y);
  on.px = x;
  on.py = y;
  if (h) hold(*h);
}

static bool key(int k, bool command) {
  if (!core) return false;
  if (command) return false;
  if (k == 27) {
    if (choices_open()) choices_close();
    else if (az_menu_is_open()) az_menu_close();
    else if (player_is_open()) player_close();
    else if (pages_open()) page_back();
    else if (search_on()) search_end();
    else return false;
    return true;
  }
  if (az_menu_is_open() || choices_open()) return false;
  if (k == '?') {                                             // a letter typed with no field open
    if (player_is_open()) return false;
    while (pages_open() && page_in(pages_open() - 1) > .5f && page_feed()) {
      page_back();
      break;
    }
    search_begin(search_on() ? NULL : "");
    return true;
  }
  if (search_on() && !pages_open()) return search_key(k);
  if (az_typing() || pages_open() || player_is_open() || !on.wide) return false;
  if (k == 'l' || k == 'r') {
    flow_go(k == 'r' ? 1 : -1);
    return true;
  }
  if (k == '\n') {
    flow_press((int)lroundf(flow_place()));
    return true;
  }
  return false;
}

static void typed(const char *id, const char *text, bool done) {
  if (!core) return;
  if (!strcmp(id, "search")) search_typed(text);
  else settings_typed(id, text, done);
}

// ---- from outside

AzApp ui_open(StreamCore *c, UiHost h, bool wide) {
  core = c;
  host = h;
  on.wide = wide;
  az_on_text = typed;
  return (AzApp){.forgot = covers_forget, .step = step, .draw = draw, .touch = touch, .pinch = pinch, .wheel = wheel, .pointer = pointer, .secondary = secondary, .key = key, .sway = sway};
}
// The library is closed: nothing of it is held or shown any more, and nothing is drawn until there is another.
void ui_close(void) {
  if (!core) return;
  az_menu_close();
  while (az_menu_step(1)) {}
  choices_close();
  pages_close();
  search_close();
  library_close();
  feeds_close();
  player_reset();
  finger = (typeof(finger)){};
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
void ui_new_playlist(bool import) {
  if (!core) return;
 name_playlist(0, NULL, import); }
void ui_forget_pictures(void) { covers_forget(); }
