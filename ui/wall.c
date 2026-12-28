// The library: a wall of covers. Two fingers bring it nearer or push it back. On a phone it rolls away at its top and foot; in a window
// the cover under the mouse comes forward, leans after it, and can be played from there.
#include "app.h"

static Spring columns, lean, press;
static Scroll scroll;
static float want;                                            // in a window: how wide a cover is to be, whatever the window's size
static float drawn_speed;
static int held = -1, pressed_at = -1, chosen = -1;           // chosen: by the arrow keys
static float began, pinch_y;
static bool pinching, set;
static float raised[1024];                                    // how far each has come forward, 0 to 1

static float margin(void) { return on.wide ? 32 : 16; }
static float fewest(void) { return on.wide ? 2 : 1; }
static float most(void) { return on.wide ? 14 : 6; }

static Spot in_columns(int i, int n) {
  float gap = on.wide ? clampf(34 - n, 18, 28) : n == 1 ? 0 : 13 - n, room_ = on.page - margin() * 2;
  float size = n == 1 ? on.page * .78f : (room_ - gap * (n - 1)) / n, step_y = on.wide ? size + gap + 18 : n == 1 ? size + 88 : size + gap + 5;
  float x = n == 1 ? on.page / 2 : margin() + size / 2 + (i % n) * (size + gap);
  return (Spot){.x = x, .y = head_height() + (on.wide ? 16 : 10) + size / 2 + (i / n) * step_y, .size = size};
}

// Where one stands on the wall before it is scrolled. Between two sizes it is on its way from one to the other.
static Spot place(int i) {
  float c = clampf(columns.at, fewest(), most() + 1);
  int n = (int)floorf(c);
  float t = c - n;
  Spot a = in_columns(i, n);
  if (t < 1e-3f) return a;
  Spot b = in_columns(i, n + 1);
  t = ease(t, 0, 1);
  return (Spot){.x = mix(a.x, b.x, t), .y = mix(a.y, b.y, t), .size = mix(a.size, b.size, t)};
}

static float end(void) {
  int n;
  shelf(&n);
  if (!n) return 0;
  Spot last = place(n - 1);
  return fmaxf(0, last.y + last.size / 2 + (on.wide ? 44 : columns.at < 1.5f ? 84 : 24) + dock_height() + (dock_height() ? 0 : on.foot) - on.h);
}

static float away_at(float y) {                               // 0 in the middle of the screen, 1 past its ends
  float u = fabsf(y - on.h * .5f) / (on.h * .5f);
  return on.wide ? ease(u, .80f, 1.5f) : ease(u, .52f, 1.25f);
}

Spot wall_spot(int i) {
  Spot s = place(i);
  s.y -= scroll.at;
  s.pitch = (s.y > on.h * .5f ? 1 : -1) * (on.wide ? .34f : .62f) * away_at(s.y) + lean.at;
  s.yaw = (s.x - on.page / 2) / on.page * (on.wide ? .44f : .36f);   // the wall is a little round, so that each shows a side
  if (on.wide) s.pitch -= (s.y - on.h * .5f) / on.h * .24f;
  return s;
}

static Pose stands(int i, Spot s, float back, float t) {
  float up = i < 1024 ? raised[i] : 0, away = away_at(s.y);
  float jump = sinf(t * PI) * s.size * .22f * (float)((i * 7) % 3);   // on their way to another size some pass before others
  float in = i == pressed_at ? press.at : 0;
  Pose p = {.at = {s.x - on.w / 2, on.h / 2 - s.y, back + jump - away * (on.wide ? 40 : 90) - in * s.size * .10f + up * s.size * .16f}, .pitch = s.pitch, .yaw = s.yaw};
  if (up > .001f && on.px >= 0) {
    p.yaw += clampf((on.px - s.x) / s.size, -.6f, .6f) * .50f * up;
    p.pitch += clampf((on.py - s.y) / s.size, -.6f, .6f) * .50f * up;
  }
  return p;
}

static void beat(float x, float y, float r, StreamId id) {    // a small round button on a cover: plays it, or stops it
  bool now;
  plays_from(id, &now);
  Rect round = {x - r, y - r, r * 2, r * 2};
  float k = over(round) ? 1.08f : 1;
  az_shadow((Rect){x - r, y - r + 3, r * 2, r * 2}, r, 10, fade(BLACK, .45f));
  az_fill((Rect){x - r * k, y - r * k, r * 2 * k, r * 2 * k}, r * k, WHITE);
  az_icon(now ? AZ_PAUSE : AZ_PLAY, x + (now ? 0 : r * .06f), y, r * .92f, BLACK);
}

void wall_draw(float leaving, StreamId hole) {
  int n;
  const StreamItem *all = shelf(&n);
  float back = -340 * leaving, t = columns.at - floorf(columns.at), size = place(0).size, thick = fmaxf(3, size * .05f);
  bool still = leaving < .01f;
  int scene = az_scene_begin(on.w, on.h, room(on.wide ? fmaxf(on.w, on.h) * 1.05f : 1100));
  for (int i = 0; i < n; i++) {
    Spot s = wall_spot(i);
    if (s.y > on.h + s.size * 1.6f) break;
    if (all[i].id == hole || s.y < -s.size * 1.6f) continue;
    if (s.y > on.h + s.size * .6f || s.y < -s.size * .6f) {   // just out of sight: its cover is fetched before it is seen
      cover_soon(all[i].art && *all[i].art ? all[i].art : newest_in(all[i].id)[0], s.size);
      continue;
    }
    float up = i < 1024 ? raised[i] : 0;
    bool here = plays_from(all[i].id, NULL);
    Pose p = stands(i, s, back, t);
    Stood stood = stand(all + i, p, s.size, thick, 1 - (on.wide ? .30f : .62f) * away_at(s.y));
    // What plays has its record a little out, and further under the mouse, as any has.
    float out = on.wide && all[i].kind != STREAM_ARTIST ? fmaxf(here ? .10f : 0, .30f * ease(up, .2f, 1)) : 0;
    if (out > .01f) {
      Body b = *az_body_at(stood.front);
      float slide = stood.size * out, under = thick * .5f + 1.5f;
      Vec3 at = {b.x.w + b.x.x * slide - b.z.x * under, b.y.w + b.x.y * slide - b.z.y * under, b.z.w + b.x.z * slide - b.z.z * under};
      int r = record(all[i].art && *all[i].art ? all[i].art : newest_in(all[i].id)[0], (Pose){.at = at, .yaw = p.yaw, .pitch = p.pitch}, stood.size * .96f, here ? record_turn() : -1.1f, 11);
      az_behind_body(r, stood.front);
    }
    if (still) az_hot((Rect){s.x - s.size / 2 - 4, s.y - s.size / 2 - 4, s.size + 8, s.size + 8}, H_ITEM, i, kept(all[i].title));
  }
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1 - ease(leaving, .05f, .9f));

  for (int i = 0; i < n && leaving < .4f; i++) {             // an album without a picture says what it is, as a plain sleeve does
    if (all[i].kind == STREAM_PLAYLIST || (all[i].art && *all[i].art) || all[i].id == hole) continue;
    Spot s = wall_spot(i);
    if (s.y < -s.size || s.y > on.h + s.size || s.size < 60) continue;
    float type_ = clampf(s.size * .10f, 10, 26), a = (1 - ease(leaving, 0, .4f)) * (1 - away_at(s.y));
    paragraph(s.x - s.size * .40f, s.y - s.size * .40f + type_, s.size * .8f, all[i].title, display(type_, .92f * a), type_ * 1.15f, true);
  }

  if (on.wide && still)                                       // its name under it, and what plays it on it
    for (int i = 0; i < n && i < 1024; i++) {
      float up = raised[i];
      if (up < .02f) continue;
      Spot s = wall_spot(i);
      float y = s.y + s.size / 2 + 25;
      char line[256];
      snprintf(line, sizeof line, *all[i].subtitle ? "%s  ·  %s" : "%s", all[i].title, all[i].subtitle);
      az_text(s.x, y + 2 * (1 - up), line, within(in_middle(type(13.5f, 540, .92f * up)), s.size + 12));
      if (up < .5f || s.size < 110) continue;
      float r = clampf(s.size * .10f, 17, 24);
      Vec2 at = {s.x + s.size / 2 - r - 10, s.y + s.size / 2 - r - 10};
      beat(at.x, at.y, r, all[i].id);
      az_hot((Rect){at.x - r - 4, at.y - r - 4, r * 2 + 8, r * 2 + 8}, H_ITEM_PLAY, i, "Play");
    }

  float names = on.wide ? 0 : (1 - ease(columns.at, 1.02f, 1.4f)) * (1 - ease(leaving, 0, .4f));
  for (int i = 0; i < n && names > 0; i++) {
    Spot s = wall_spot(i);
    float y = s.y + size / 2 + 34;
    if (y < 0 || y > on.h + 40) continue;
    float a = names * (1 - ease(fabsf(s.y - on.h * .45f), on.h * .26f, on.h * .46f));
    az_text(on.w / 2, y, all[i].title, within(in_middle(display(20, a)), on.w - 60));
    az_text(on.w / 2, y + 21, all[i].subtitle, within(in_middle(type(14, 450, .55f * a)), on.w - 60));
  }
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
  want = in_columns(0, (int)columns.to).size;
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
    scroll.speed = 0;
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

static bool refreshing;
static void refreshed(void *context, const StreamAnswer *a) {
  (void)context;
  refreshing = false;
  if (a->error == STREAM_FAILED) say(a->message);
}
void wall_refresh(void) {
  if (refreshing) return;
  refreshing = true;
  host.wish(UI_FELT, NULL);
  stream_refresh_library(core, true, refreshed, NULL);
}

void wall_drag(float dy, float speed) {
  scroll.held = true;
  scroll_drag(&scroll, dy, speed, end(), on.h);
}
void wall_drop(void) {
  if (!pages_open() && scroll.at < -84) wall_refresh();       // pulled down far enough: what is new on Spotify
}
void wall_wheel(AzWheel how, float dy) {
  chosen = -1;
  scroll_wheel(&scroll, how, dy, end());
}
void wall_top(void) {
  scroll.speed = 0;
  scroll.at = fminf(scroll.at, on.h);
  scroll.speed = -scroll.at * 4;
}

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
  if (chosen < 0) chosen = nearest(on.page / 2, head_height() + 80);
  else if (chosen + by >= 0 && chosen + by < n) chosen += by;
  Spot s = place(chosen);
  float top = s.y - s.size / 2 - head_height() - 24, low = s.y + s.size / 2 + 48 + dock_height() - on.h;
  float to = clampf(clampf(scroll.at, low, fmaxf(low, top)), 0, end());
  scroll.speed = (to - scroll.at) * 2;                        // a flick that comes to rest there
  on.px = on.py = -1;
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
    moving |= az_spring(&c, dt, .38f, .10f);
    if (c.at != columns.at) zoom_to(c.at);
    columns.speed = c.speed;
  }
  moving |= scroll_step(&scroll, end(), dt);
  scroll.held = false;
  // The covers lag behind the wall a little, and catch up.
  static float seen;
  float speed = dt > 0 ? (scroll.at - seen) / dt : 0;
  seen = scroll.at;
  drawn_speed = toward(drawn_speed, clampf(speed, -4000, 4000), dt, 18);
  lean.to = on.wide ? 0 : -drawn_speed / 4000 * .30f;
  moving |= az_spring(&lean, dt, .30f, .25f);
  int n, down = -1, up = chosen;
  shelf(&n);
  for (int i = 0; i < n && down < 0; i++)
    if (pressed(H_ITEM, i)) down = i;
  if (down >= 0) pressed_at = down;
  press.to = down >= 0;
  moving |= az_spring(&press, dt, .22f, .15f);
  if (on.wide) {
    if (on.px >= 0 && !pages_open() && !player_is_open() && !search_on() && !az_menu_is_open() && !choices_open()) {
      const AzHot *h = az_hot_at(on.px, on.py);
      if (h && (h->what == H_ITEM || h->what == H_ITEM_PLAY) && over(h->r) && fabsf(drawn_speed) < 900) up = chosen = h->n;
      else if (h && h->what != H_ITEM) up = -1;
      else up = -1;
    } else if (on.px >= 0) up = -1;
    for (int i = 0; i < n && i < 1024; i++) {
      float to = i == up;
      if (fabsf(raised[i] - to) < .003f) {
        raised[i] = to;
        continue;
      }
      raised[i] = toward(raised[i], to, dt, to > raised[i] ? 16 : 10);
      moving = true;
    }
  }
  return moving;
}

void wall_close(void) {
  set = false;
  chosen = held = pressed_at = -1;
  scroll = (Scroll){};
  columns = (Spring){};
  memset(raised, 0, sizeof raised);
}
