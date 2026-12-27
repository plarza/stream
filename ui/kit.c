// What every screen is made of: type, covers, the real things, lists that scroll, and what the mouse is on.
#include "app.h"

// ---- type

TextStyle type(float size, float weight, float alpha) { return (TextStyle){.size = size, .weight = weight, .color = fade(WHITE, alpha)}; }
TextStyle display(float size, float alpha) { return (TextStyle){.size = size, .weight = 780, .color = fade(WHITE, alpha), .wide = 118, .track = -size * .012f}; }
TextStyle in_middle(TextStyle t) {
  t.flags |= TEXT_CENTER;
  return t;
}
TextStyle at_right(TextStyle t) {
  t.flags |= TEXT_RIGHT;
  return t;
}
TextStyle numbers(TextStyle t) {
  t.flags |= TEXT_DIGITS;
  return t;
}
TextStyle within(TextStyle t, float max) {
  t.max = fmaxf(max, 1);
  return t;
}

void clock_text(char out[16], float seconds) {
  int s = (int)fmaxf(0, seconds);
  if (s >= 3600) snprintf(out, 16, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
  else snprintf(out, 16, "%d:%02d", s / 60, s % 60);
}

// Broken at spaces; a word longer than the line is cut short.
float paragraph(float x, float y, float w, const char *s, TextStyle t, float step, bool draw) {
  char line[512];
  float at = 0;
  t.max = 0;
  while (*s) {
    while (*s == ' ') s++;
    int fits = 0, n = 0;
    while (true) {
      while (s[n] && s[n] != ' ' && s[n] != '\n') n++;
      if (n >= (int)sizeof line) break;
      memcpy(line, s, n);
      line[n] = 0;
      if (fits && az_text_width(line, t) > w) break;
      fits = n;
      if (!s[n] || s[n] == '\n') break;
      n++;
    }
    if (!fits) fits = n < (int)sizeof line ? n : (int)sizeof line - 1;
    memcpy(line, s, fits);
    line[fits] = 0;
    if (draw) az_text(x, y + at, line, within(t, w));
    at += step;
    s += fits;
    if (*s == '\n') s++;
  }
  return fmaxf(at, step);
}

Color ink_of(Color c) {
  float most = fmaxf(c.r, fmaxf(c.g, c.b)), least = fminf(c.r, fminf(c.g, c.b));
  if (most < .08f || most - least < .10f) return WHITE;       // a grey cover has nothing to say
  float k = 1 / most;                                         // as bright as it goes
  c = (Color){c.r * k, c.g * k, c.b * k, 1};
  float light = .2126f * c.r + .7152f * c.g + .0722f * c.b, white = clampf((.62f - light) / (1 - light + .001f), 0, 1);
  return (Color){mix(c.r, 1, white), mix(c.g, 1, white), mix(c.b, 1, white), 1};
}

// ---- covers

enum { BIG = 16, SMALL = 128 };
typedef enum { EMPTY, ASKED, HERE, NONE } SlotState;
typedef struct {
  uint64_t key;
  SlotState state;
  uint32_t seen;
  double born;
  Color color;
} Slot;
static Slot big[BIG], small[SMALL];
static uint32_t frame_no;

static Slot *slot_at(int layer) { return layer >= AZ_SMALL ? &small[layer - AZ_SMALL] : &big[layer]; }

static Slot *slot_for(const char *art, bool large, int *layer) {
  uint64_t key = stream_id(art);
  Slot *all = large ? big : small, *oldest = NULL;
  int n = large ? BIG : SMALL;
  for (int i = 0; i < n; i++) {
    if (all[i].key == key) {
      all[i].seen = frame_no;
      *layer = i + (large ? 0 : AZ_SMALL);
      return all + i;
    }
    // One on its way keeps its place, and so does what was on the last frame.
    bool free_ = all[i].state != ASKED && all[i].seen + 1 < frame_no;
    if (free_ && (!oldest || all[i].seen < oldest->seen)) oldest = all + i;
  }
  if (!oldest) return NULL;
  *oldest = (Slot){.key = key, .state = ASKED, .seen = frame_no};
  *layer = (int)(oldest - all) + (large ? 0 : AZ_SMALL);
  host.picture(art, *layer);
  return oldest;
}

Cover cover(const char *art, float points) {
  Cover c = {-1, 1, RGB(0x1a1a1c)};
  if (!art || !*art) return c;
  int small_layer = -1, big_layer = -1;
  Slot *s = slot_for(art, false, &small_layer), *b = points > 280 ? slot_for(art, true, &big_layer) : NULL;
  bool sharp = b && b->state == HERE && on.now - b->born > .02;
  if (s && s->state == HERE) {
    c = (Cover){small_layer, clampf((float)(on.now - s->born) / .18f, 0, 1), s->color};
    if (c.in < 1) on.moving = true;
  }
  if (sharp) c = (Cover){big_layer, 1, b->color};
  return c;
}

void ui_pictured(int layer, const char *art, const Color *color) {
  Slot *s = slot_at(layer);
  if (s->key != stream_id(art)) return;
  s->state = color ? HERE : NONE;
  // What came before the first frame that wants it is simply there.
  s->born = frame_no < 4 ? 0 : on.now;
  if (color) s->color = *color;
}

void covers_forget(void) {
  memset(big, 0, sizeof big);
  memset(small, 0, sizeof small);
}
void cover_again(const char *art) {
  uint64_t key = stream_id(art);
  for (int i = 0; i < SMALL; i++)
    if (small[i].key == key) small[i] = (Slot){};
  for (int i = 0; i < BIG; i++)
    if (big[i].key == key) big[i] = (Slot){};
}
void covers_frame(void) { frame_no++; }

void cover_flat(Rect r, float radius, const char *art, float alpha, AzIcon none) {
  Cover c = cover(art, fmaxf(r.w, r.h));
  if (c.layer < 0 || c.in < 1) {
    az_fill(r, radius, (Color){.13f, .13f, .14f, alpha});
    if (c.layer < 0) az_icon(none, r.x + r.w / 2, r.y + r.h / 2, r.w * .36f, fade(WHITE, .22f * alpha));
  }
  if (c.layer >= 0) az_image(r, radius, c.layer, alpha * c.in);
  az_stroke(r, radius, .5f, fade(WHITE, .10f * alpha));       // a black cover still has an edge
}

// ---- the real things

Room room(float distance) { return (Room){.distance = distance, .light = 1, .sway = on.sway}; }

// A playlist with nothing in it is a sleeve of plain coloured card: not a cover that hasn't come.
static Color card(StreamId id) {
  static const uint32_t cards[] = {0x8c3b32, 0xb8763a, 0xa8985a, 0x4f6b4a, 0x3d6670, 0x3f4f7d, 0x6d4a72, 0x8a5460};
  uint32_t c = cards[(id ^ id >> 3) & 7];
  return RGB(c);
}

static int bodies;
int next_body(void) { return bodies; }

int sleeve(const char *art, Pose p, float size, float thick, float light) {
  Cover c = cover(art, size);
  Color side = {c.color.r * .8f, c.color.g * .8f, c.color.b * .8f, c.in};
  int b = az_body(SLEEVE, p, (Vec3){size / 2, size / 2, thick / 2}, fminf(thick * .45f, size * .006f), side, c.layer);
  az_body_at(b)->shade.x = light;
  bodies = b + 1;
  return b;
}

static Vec3 beside(const Body *b, float x, float y, float z) {   // a place told from a thing's own axes
  return (Vec3){b->x.w + b->x.x * x + b->y.x * y + b->z.x * z, b->y.w + b->x.y * x + b->y.y * y + b->z.y * z, b->z.w + b->x.z * x + b->y.z * y + b->z.z * z};
}

Stood stand(const StreamItem *it, Pose p, float size, float thick, float light) {
  if (it->kind != STREAM_PLAYLIST) return (Stood){sleeve(it->art, p, size, thick, light), size, p.at};
  // The whole pile is as big as an album is.
  const char *const *behind = newest_in(it->id);
  float s = size * .86f, step = size * .047f;
  p.at.y -= (size - s) / 2;
  const char *front_art = it->art && *it->art ? it->art : behind[0];
  int front = sleeve(front_art, p, s, thick, light), last = front;
  if (!front_art || !*front_art) {
    Color c = card(it->id);
    az_body_at(front)->side = (Color){powf(c.r, 2.2f), powf(c.g, 2.2f), powf(c.b, 2.2f), 1};
  }
  Body body = *az_body_at(front);
  int back = 0;
  for (int i = 0; behind[i] && back < 3; i++) {
    if (front_art && !strcmp(behind[i], front_art)) continue;
    back++;
    float k = 1 - .05f * back, lean = (stream_id(behind[i]) & 1 ? 1 : -1) * .010f * back;
    Pose q = {beside(&body, (stream_id(behind[i]) & 2 ? 1 : -1) * s * .006f, step * back + s * (1 - k) / 2, -(thick + 5) * back), p.yaw, p.pitch, p.roll + lean};
    int b = sleeve(behind[i], q, s * k, thick, light * (1 - .10f * back));
    az_behind_body(b, last);
    last = b;
  }
  return (Stood){front, s, p.at};
}

int record(const char *art, Pose p, float size, float turn, int songs) {
  Cover c = cover(art, 0);
  int b = az_body(RECORD, p, (Vec3){size / 2, size / 2, 1.1f}, .8f, (Color){c.color.r, c.color.g, c.color.b, c.in}, c.layer);
  Body *r = az_body_at(b);
  r->turn = (Vec4){cosf(turn), sinf(turn), 0, 0};
  int n = songs / 2 > 9 ? 9 : songs / 2;                      // a side's worth
  for (int i = 0; i < n - 1; i++) r->gaps[i] = (i + 1.f) / n + .018f * sinf(i * 5.f + songs);
  bodies = b + 1;
  return b;
}

void mirror_from(int first, float floor, float reach, float strength) {
  int end = bodies;
  for (int b = first; b < end; b++) az_mirror(b, floor, reach, strength);
  bodies = end + (end - first);
}

// ---- lists that scroll, as a phone's do

static const float SLOWS = 2.0f;     // a flick loses this much of its speed, by e, a second

bool scroll_step(Scroll *s, float end, float dt) {
  if (s->held) return false;
  float to = clampf(s->at, 0, end), past = s->at - to;
  if (fabsf(past) > .2f) {                                    // beyond the end: a spring, that takes on what speed there is
    Spring back = {past, 0, clampf(s->speed, -3000, 3000)};
    az_spring(&back, dt, .42f, 0);
    s->at = to + back.at;
    s->speed = back.speed;
    return true;
  }
  if (fabsf(s->speed) < 6) {
    s->speed = 0;
    s->at = to;
    return false;
  }
  float left = expf(-SLOWS * dt);
  s->at += s->speed * (1 - left) / SLOWS;
  s->speed *= left;
  return true;
}

// Past the end it gives way less and less.
void scroll_drag(Scroll *s, float dy, float speed, float end, float view) {
  float out = s->at < 0 ? -s->at : s->at > end ? s->at - end : 0;
  bool further = (s->at < 0 && dy > 0) || (s->at > end && dy < 0);
  s->at -= further ? dy * .55f * powf(fmaxf(1 - out / view, 0), 2) : dy;
  s->speed = -speed;
}

void scroll_wheel(Scroll *s, AzWheel how, float dy, float end) {
  if (how == AZ_NOTCH) {                                      // a wheel that clicks: each click a push
    s->speed = clampf(s->speed + dy * 90, -6000, 6000);
    return;
  }
  s->speed = 0;
  s->at = clampf(s->at + dy, 0, fmaxf(end, 0));
}

// ---- what can be touched

bool over(Rect r) { return on.px >= r.x && on.px < r.x + r.w && on.py >= r.y && on.py < r.y + r.h; }

void button(AzIcon icon, float x, float y, float size, Color c, int what, const char *name) {
  Rect r = {x - 22, y - 22, 44, 44};
  float k = pressed(what, 0) ? .86f : over(r) ? 1.08f : 1;
  if (on.wide && !over(r)) c.a *= .86f;
  if (pressed(what, 0)) c.a *= .7f;
  az_icon(icon, x, y, size * k, c);
  if (c.a > .3f) az_hot(r, what, 0, name);
}

static char labels[2][1 << 16];
static size_t label_at;
int hot_text;
const char *kept(const char *s) {
  size_t n = strlen(s) + 1;
  if (label_at + n > sizeof *labels) return "";
  char *at = labels[hot_text] + label_at;
  label_at += n;
  return memcpy(at, s, n);
}
void kept_frame(void) {
  hot_text ^= 1;
  label_at = 0;
}
