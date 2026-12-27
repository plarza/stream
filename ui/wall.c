// The iPhone's library: a wall of covers that rolls away at its top and foot. Two fingers bring it nearer or push it back.
#include "app.h"

static Spring columns = {3, 3, 0}, lean, press;
static Scroll scroll;
static float drawn_speed;
static int held = -1, pressed_at = -1;
static float began, pinch_y;
static bool pinching;

static const float MARGIN = 16;

static Spot in_columns(int i, int n) {
  float gap = n == 1 ? 0 : 13 - n, room_ = on.w - MARGIN * 2, size = n == 1 ? on.w * .78f : (room_ - gap * (n - 1)) / n;
  float step_y = n == 1 ? size + 88 : size + gap + 5;
  float x = n == 1 ? on.w / 2 : MARGIN + size / 2 + (i % n) * (size + gap);
  return (Spot){.x = x, .y = head_height() + 10 + size / 2 + (i / n) * step_y, .size = size};
}

// Where one stands on the wall before it is scrolled. Between two sizes it is on its way from one to the other.
static Spot place(int i) {
  float c = clampf(columns.at, 1, 7);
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
  return fmaxf(0, last.y + last.size / 2 + (columns.at < 1.5f ? 84 : 24) + dock_height() + (dock_height() ? 0 : on.foot) - on.h);
}

Spot wall_spot(int i) {
  Spot s = place(i);
  s.y -= scroll.at;
  float u = (s.y - on.h * .5f) / (on.h * .5f), away = ease(fabsf(u), .52f, 1.25f);
  s.pitch = (u > 0 ? .62f : -.62f) * away + lean.at;
  return s;
}

void wall_draw(float leaving, StreamId hole) {
  int n;
  const StreamItem *all = shelf(&n);
  float back = -340 * leaving, t = columns.at - floorf(columns.at), size = place(0).size;
  int scene = az_scene_begin(on.w, on.h, room(1100));
  for (int i = 0; i < n; i++) {
    Spot s = wall_spot(i);
    if (s.y > on.h + s.size) break;
    if (all[i].id == hole || s.y < -s.size) continue;
    float u = fabsf(s.y - on.h * .5f) / (on.h * .5f), away = ease(u, .52f, 1.25f);
    float jump = sinf(t * PI) * s.size * .22f * (float)((i * 7) % 3);   // on their way to another size some pass before others
    float in = i == pressed_at ? press.at : 0;
    Pose p = {.at = {s.x - on.w / 2, on.h / 2 - s.y, back + jump - away * 90 - in * 26}, .pitch = s.pitch, .yaw = (on.w / 2 - s.x) / on.w * .10f};
    stand(all + i, p, s.size, fmaxf(3, s.size * .03f), 1 - .62f * away);
    if (leaving < .01f) az_hot((Rect){s.x - s.size / 2 - 4, s.y - s.size / 2 - 4, s.size + 8, s.size + 8}, H_ITEM, i, kept(all[i].title));
  }
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1 - ease(leaving, .05f, .9f));

  float names = (1 - ease(columns.at, 1.02f, 1.4f)) * (1 - ease(leaving, 0, .4f));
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
  float y = place(held).y - scroll.at;
  columns.at = c;
  scroll.at = place(held).y - y;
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
  if (c < 1) c = 1 - (1 - c) * .25f;
  if (c > 6) c = 6 + (c - 6) * .25f;
  zoom_to(clampf(c, .85f, 6.9f));
  scroll.at -= y - pinch_y;
  pinch_y = y;
  columns.speed = 0;
  if (phase < AZ_UP) return;
  pinching = false;
  columns.to = clampf(roundf(columns.at), 1, 6);
}

void wall_drag(float dy, float speed) {
  scroll.held = true;
  scroll_drag(&scroll, dy, speed, end(), on.h);
}
void wall_wheel(AzWheel how, float dy) { scroll_wheel(&scroll, how, dy, end()); }
void wall_top(void) {
  scroll.speed = 0;
  scroll.at = fminf(scroll.at, on.h);
  scroll.speed = -scroll.at * 4;
}

bool wall_step(float dt) {
  bool moving = pinching;
  if (!pinching) {
    Spring c = columns;
    moving |= az_spring(&c, dt, .38f, .10f);
    if (c.at != columns.at) zoom_to(c.at);
    columns.speed = c.speed;
  }
  float was = scroll.at;
  moving |= scroll_step(&scroll, end(), dt);
  scroll.held = false;
  // The covers lag behind the wall a little, and catch up.
  static float seen;
  float speed = dt > 0 ? (scroll.at - seen) / dt : 0;
  seen = scroll.at;
  (void)was;
  drawn_speed = toward(drawn_speed, clampf(speed, -4000, 4000), dt, 18);
  lean.to = -drawn_speed / 4000 * .30f;
  moving |= az_spring(&lean, dt, .30f, .25f);
  int n, down = -1;
  shelf(&n);
  for (int i = 0; i < n && down < 0; i++)
    if (pressed(H_ITEM, i)) down = i;
  if (down >= 0) pressed_at = down;
  press.to = down >= 0;
  moving |= az_spring(&press, dt, .22f, .15f);
  return moving;
}
