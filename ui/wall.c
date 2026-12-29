// The library: a wall of covers. Two fingers bring it nearer or push it back. On a phone it rolls away at its top and foot; in a window
// the cover under the mouse comes forward, leans after it, and can be played from there.
#include "app.h"

static Spring columns, lean;
static AzScroll scroll;
static float want;                                            // in a window: how wide a cover is to be, whatever the window's size
static float drawn_speed;
static int held = -1, chosen = -1;                            // chosen: by the arrow keys
static float began, pinch_y;
static bool pinching, set, by_key;

static float margin(void) { return on.wide ? 32 : 16; }
static float fewest(void) { return on.wide ? 2 : 1; }
static float most(void) { return on.wide ? 14 : 6; }

static Grid wall(void) {
  return (Grid){.x = margin(), .y = head_height() + (on.wide ? 14 : 6) - scroll.at, .w = on.page - margin() * 2, .columns = clampf(columns.at, fewest(), most() + 1), .lean = lean.at, .what = H_ITEM, .plays = H_ITEM_PLAY};
}
// As many to a row as makes them as large as they are on the wall: on a phone as many as there, but never one alone.
Grid grid_in(float x, float y, float w, int what, int plays) {
  float n = on.wide ? roundf((w + 24) / (want + 24)) : columns.to;
  return (Grid){.x = x, .y = y, .w = w, .columns = clampf(n, on.wide ? 1 : 2, most()), .what = what, .plays = plays};
}
static Spot place(int i) {                                    // before it is scrolled
  Grid g = wall();
  Spot s = grid_place(&g, i);
  s.y += scroll.at;
  return s;
}
Spot wall_spot(int i) {
  Grid g = wall();
  return grid_spot(&g, i);
}
static float end(void) {
  int n;
  shelf(&n);
  Grid g = wall();
  return n ? fmaxf(0, g.y + scroll.at + grid_height(&g, n) + dock_height() + (dock_height() ? 0 : on.foot) - on.h) : 0;
}

static const StreamItem *shelved(int i) {
  int n;
  const StreamItem *all = shelf(&n);
  return i < n ? all + i : NULL;
}
void wall_draw(float leaving) {
  int n;
  shelf(&n);
  Grid g = wall();
  grid_draw(&g, n, shelved, shelf_is_new, by_key || on.px < 0 ? chosen : -1, leaving, 1);
  az_scroll_area(&scroll, (Rect){0, head_height(), on.page, on.h - dock_height() - head_height()}, end());
}

static int nearest(float x, float y) {
  int n, best = -1;
  shelf(&n);
  float least = 1e9f;
  for (int i = 0; i < n; i++) {
    Spot s = place(i);
    float d = hypotf(s.x - x, s.y - scroll.at - y);
    if (d < least) {
      least = d;
      best = i;
    }
  }
  return best;
}

// Zooms round the cover between the fingers, which stays there.
static void zoom_to(float c) {
  int n;
  shelf(&n);
  if (held < 0 || held >= n) {
    columns.at = c;
    return;
  }
  if (!pinching && scroll.at < 1) {                           // at the top it stays there
    columns.at = c;
    return;
  }
  float y = place(held).y - scroll.at;
  columns.at = c;
  scroll.at = place(held).y - y;
}

static void keep_size(void) {
  Grid g = wall();
  g.columns = columns.to;
  want = grid_place(&g, 0).size;
  char json[16];
  snprintf(json, sizeof json, "%d", on.wide ? (int)lroundf(want) : (int)columns.to);
  stream_set_app_preference(core, on.wide ? "coversMac" : "coversPhone", json);
}

void wall_pinch(AzPhase phase, float scale, float x, float y) {
  if (phase == AZ_TOUCH) {
    began = columns.at;
    held = nearest(x, y);
    pinching = true;
    pinch_y = y;
    if (az_scroll_moves(&scroll)) az_scroll_to(&scroll, scroll.at);
  }
  if (!pinching) return;
  float c = began / fmaxf(scale, .05f);
  if (c < fewest()) c = fewest() - (fewest() - c) * .25f;
  if (c > most()) c = most() + (c - most()) * .25f;
  zoom_to(clampf(c, fewest() - .15f, most() + .9f));
  scroll.at -= y - pinch_y;
  pinch_y = y;
  columns.speed = 0;
  if (phase < AZ_UP) return;
  pinching = false;
  columns.to = clampf(roundf(columns.at), fewest(), most());
  keep_size();
}

static const float PULLED = 84;                               // so far down, and let go of: what is new on Spotify
static bool refreshing;
static void refreshed(void *context, const StreamAnswer *a) {
  (void)context;
  refreshing = false;
  if (a->error == STREAM_FAILED) say(a->message);
}
void wall_refresh(void) {
  if (refreshing) return;
  refreshing = true;
  az_felt(AZ_TICK);
  stream_refresh_library(core, true, refreshed, NULL);
}

static void pull_step(void) {
  static bool far, had;
  bool has = az_scroll_held(&scroll) && !scroll.pad;
  if (has && (scroll.at < -PULLED) != far) far = !far, az_felt(AZ_TICK);   // from here on letting go asks what is new
  if (had && !has && far && !scroll.taken) wall_refresh();
  if (!has) far = false;
  had = has;
}
void wall_pointed(void) { by_key = false; }
AzScroll *wall_scroll(void) { return &scroll; }

bool wall_key(int k) {
  int n, c = (int)lroundf(columns.to);
  const StreamItem *all = shelf(&n);
  if (!n) return false;
  if (k == '\n') {
    if (chosen < 0 || chosen >= n) return false;
    if (all[chosen].kind == STREAM_TRACK) stream_play_item(core, all[chosen].id, false, answered, NULL);
    else page_open(all + chosen, wall_spot(chosen));
    return true;
  }
  int by = k == 'l' ? -1 : k == 'r' ? 1 : k == 'u' ? -c : k == 'd' ? c : 0;
  if (!by) return false;
  by_key = true;
  if (chosen < 0) chosen = nearest(on.page / 2, head_height() + 80);
  else if (chosen + by >= 0 && chosen + by < n) chosen += by;
  Spot s = place(chosen);
  az_scroll_show(&scroll, s.y - s.size / 2 - head_height() - 24, s.y + s.size / 2 + 48 - head_height());
  az_mouse_away();
  return true;
}

bool wall_step(float dt) {
  bool moving = pinching;
  if (!set) {                                                 // as it was left
    const StreamPreferences *p = stream_preferences(core);
    want = 224;
    float c = 3;
    if (p) {
      for (uint32_t i = 0; i < p->app_count; i++) {
        if (!strcmp(p->app[i].key, "coversMac")) want = clampf((float)atof(p->app[i].json), 60, 900);
        if (!strcmp(p->app[i].key, "coversPhone")) c = clampf((float)atoi(p->app[i].json), 1, 6);
      }
      set = true;
    }
    stream_release(p);
    if (!on.wide) columns = (Spring){c, c, 0};
  }
  if (on.wide && !pinching && on.page > 0) {
    float to = clampf(roundf((on.page - margin() * 2 + 24) / (want + 24)), fewest(), most());
    if (columns.at < 1) columns.at = to;
    if (columns.to != to) held = nearest(on.page / 2, on.h / 2);
    columns.to = to;
  }
  if (!pinching) {
    Spring c = columns;
    moving |= az_moves(&c, dt, AZ_FEEL_SHEET);
    if (c.at != columns.at) zoom_to(c.at);
    columns.speed = c.speed;
  }
  pull_step();
  // The covers lag behind the wall a little, and catch up.
  static float seen;
  float speed = dt > 0 ? (scroll.at - seen) / dt : 0;
  seen = scroll.at;
  drawn_speed = toward(drawn_speed, clampf(speed, -4000, 4000), dt, 18);
  lean.to = on.wide || az_still ? 0 : -drawn_speed / 4000 * .30f;
  moving |= az_moves(&lean, dt, AZ_FEEL_LETS_GO);
  const AzHot *h = on.wide ? az_under() : NULL;
  if (h && (h->what == H_ITEM || h->what == H_ITEM_PLAY) && fabsf(drawn_speed) < 900) chosen = h->n, by_key = false;
  else if (on.wide && !by_key) chosen = -1;                   // what the mouse has left isn't chosen any more
  return moving;
}

void wall_close(void) {
  set = pinching = refreshing = by_key = false;
  chosen = held = -1;
  az_scroll_reset(&scroll);
  columns = (Spring){};
}
