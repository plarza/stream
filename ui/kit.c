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

void copy_text(char *to, size_t room, const char *s) {        // as much of it as there is room for, in whole letters
  size_t n = strnlen(s, room);
  if (n == room)
    for (n--; n && (s[n] & 0xc0) == 0x80;) n--;
  memmove(to, s, n);
  to[n] = 0;
}

void clock_text(char out[16], float seconds) {
  int s = (int)fmaxf(0, seconds);
  if (s >= 3600) snprintf(out, 16, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
  else snprintf(out, 16, "%d:%02d", s / 60, s % 60);
}

// The next line of `*at`. A word longer than the line is cut short. Gives back how many bytes of it that is.
static int next_line(const char **at, char line[512], float w, TextStyle t) {
  const char *s = *at;
  while (*s == ' ') s++;
  int n = az_text_line(s, w, t);
  memcpy(line, s, n);
  line[n] = 0;
  s += n;
  if (*s == '\n') s++;
  *at = s;
  return n;
}
float paragraph(float x, float y, float w, const char *s, TextStyle t, float step, bool draw) {
  char line[512];
  float at = 0;
  t.max = 0;
  while (*s) {
    next_line(&s, line, w, t);
    if (draw) az_text(x, y + at, line, within(t, w));
    at += step;
  }
  return fmaxf(at, step);
}
// The same, `lit` of it (0 to 1, by its letters) at full strength over what is still to be sung. The light has a soft front.
void paragraph_lit(float x, float y, float w, const char *s, TextStyle t, float step, float lit) {
  char line[512];
  const char *from = s;
  float at = 0, bytes = lit * strlen(s);
  Color full = t.color;
  while (*s) {
    int n = next_line(&s, line, w, t), upto = (int)(s - from), begins = upto - n;
    t.color = fade(full, .42f);
    az_text(x, y + at, line, t);
    float in = bytes - begins;
    if (in > 0) {
      // What is sung already, and of the letter that is being sung as much as is due, each from the side it is read from.
      float wide = az_text_width(line, t);
      AzSpan lit_[33] = {{0, wide, false}};
      int k = (int)in, spans = 1;
      if (in < n) {
        while (k && (line[k] & 0xc0) == 0x80) k--;
        int z = k + 1;
        while ((line[z] & 0xc0) == 0x80) z++;
        spans = k ? az_text_spans(line, 0, k, t, lit_, 32) : 0;
        AzSpan now;
        if (az_text_spans(line, k, z, t, &now, 1)) {
          float part = (now.to - now.from) * (in - k) / (z - k);
          if (now.right) now.from = now.to - part;
          else now.to = now.from + part;
          bool joins = false;                                 // most often it goes on from what stands beside it
          for (int i = 0; i < spans && !joins; i++) {
            if (now.right != lit_[i].right || fabsf(now.right ? lit_[i].from - now.to : now.from - lit_[i].to) > 1) continue;
            if (now.right) lit_[i].from = now.from;
            else lit_[i].to = now.to;
            AzSpan last_ = lit_[i];
            lit_[i] = lit_[spans - 1];
            lit_[spans - 1] = last_;
            joins = true;
          }
          if (!joins) lit_[spans++] = now;
        }
      }
      t.color = fade(full, .30f);
      for (int j = 0; j < spans; j++)
        for (int i = 0; i < 4; i++) {                         // four thin steps make the front soft
          AzSpan a = lit_[j];
          float soft = in < n && j == spans - 1 ? (1.5f - i) * t.size * .12f : 0;
          if (a.right) a.from -= soft;
          else a.to += soft;
          if (a.from < 1) a.from -= 4;                        // a letter may lean out of the line
          if (a.to > wide - 1) a.to += 4;
          if (a.to <= a.from) continue;
          az_clip((Rect){x + a.from, y + at - t.size * 1.2f, a.to - a.from, t.size * 1.7f});
          az_text(x, y + at, line, t);
          az_unclip();
        }
    }
    at += step;
  }
}

// A line too long for its place rests, goes by once, and rests again.
float crawl(float x, float y, float w, const char *s, TextStyle t) {
  t.max = 0;
  float wide = az_text_width(s, t);
  if (wide <= w + 1) return az_text(x, y, s, t);
  static struct { StreamId of; double from; uint32_t seen; } all[8];
  StreamId id = stream_id(s);
  int at = 0;
  for (int i = 0; i < 8; i++) {
    if (all[i].of == id) {
      at = i;
      break;
    }
    if (all[i].seen < all[at].seen) at = i;
  }
  if (all[at].of != id || on.now - all[at].from > 3600) all[at].of = id, all[at].from = on.now;
  all[at].seen = (uint32_t)on.now;
  // Once after it came, and then only under the mouse: a line that never rests would keep the whole screen awake.
  bool middle = t.flags & TEXT_CENTER;
  float gap = 40, rest = 4, go = (wide + gap) / 32, long_ = (float)(on.now - all[at].from), now = fmodf(long_, rest + go);
  if (over((Rect){middle ? x - w / 2 : x, y - t.size * 1.2f, w, t.size * 1.7f})) {
    if (long_ >= rest + go) all[at].from = on.now - rest + .3;
  } else if (long_ >= rest + go) return az_text(x, y, s, within(t, w));
  float by = now < rest ? 0 : (now - rest) * 32;
  if (by > 0) on.slow = true;
  else az_wake_in(rest - now);
  t.flags &= ~(TEXT_CENTER | TEXT_RIGHT);
  if (middle) x -= w / 2;
  az_clip((Rect){x, y - t.size * 1.2f, w, t.size * 1.7f});
  // Its ends are soft, in thin steps.
  enum { STEPS = 8 };
  float soft = 14;
  Color full = t.color;
  az_unclip();
  for (int k = -STEPS; k <= STEPS; k++) {
    float from = k < 0 ? x + (k + STEPS) * soft / STEPS : k ? x + w - soft + (k - 1) * soft / STEPS : x + soft, wide_ = k ? soft / STEPS : w - 2 * soft, part = k < 0 ? (k + STEPS + .5f) / STEPS : k ? 1 - (k - .5f) / STEPS : 1;
    if (k < 0 && by <= 0) part = 1;
    t.color = fade(full, part);
    az_clip((Rect){from, y - t.size * 1.2f, wide_, t.size * 1.7f});
    az_text(x - by, y, s, t);
    az_text(x - by + wide + gap, y, s, t);
    az_unclip();
  }
  return w;
}

// ---- covers

// Three sizes of each, by how many pixels it is seen at. The next smaller one stands in for a large one that is on its way.
enum { MOST = 256, SIZES = 3 };
typedef enum { GREAT, LARGE, SMALL } Size;
typedef enum { EMPTY, ASKED, HERE, NONE } SlotState;
typedef struct {
  uint64_t key;
  SlotState state;
  uint32_t seen;
  double asked, born;
  int tries;               // how often it was not there
  bool stale;              // the one on its way isn't it any more
  bool soon;                                                  // it was here before, and comes within a frame
  Color color;
} Slot;
static Slot slots[SIZES][MOST];
static uint32_t frame_no;

static int first_layer(Size s) { return s == GREAT ? AZ_FULL : s == SMALL ? AZ_SMALL : 0; }
static int room_for(Size s) { return s == GREAT ? az_covers.great : s == LARGE ? az_covers.large : az_covers.small; }
static Slot *slot_at(int layer) { return layer >= AZ_FULL ? &slots[GREAT][layer - AZ_FULL] : layer >= AZ_SMALL ? &slots[SMALL][layer - AZ_SMALL] : &slots[LARGE][layer]; }

// `ask` false: only if it is there, or on its way.
static Slot *slot_for(const char *art, uint64_t key, Size size, bool ask, int *layer) {
  Slot *all = slots[size], *oldest = NULL;
  int n = room_for(size);
  for (int i = 0; i < n; i++) {
    if (all[i].key == key) {
      all[i].seen = frame_no;
      *layer = i + first_layer(size);
      if (all[i].state == NONE) {                             // the network may be back: again after 4 s, 8, and so on up to a minute
        double left = all[i].asked + (4 << (all[i].tries < 4 ? all[i].tries : 4)) - on.now;
        if (left > 0) az_wake_in((float)left);
        else {
          all[i].state = ASKED, all[i].asked = on.now, all[i].tries++;
          host.picture(art, *layer);
        }
      }
      return all + i;
    }
    // One on its way keeps its place, and so does what was on the last frame.
    bool free_ = all[i].state != ASKED && all[i].seen + 1 < frame_no;
    if (free_ && (!oldest || all[i].seen < oldest->seen)) oldest = all + i;
  }
  if (!oldest || !ask) return NULL;
  *oldest = (Slot){.key = key, .state = ASKED, .seen = frame_no, .asked = on.now};
  *layer = (int)(oldest - all) + first_layer(size);
  oldest->soon = host.picture(art, *layer);
  return oldest;
}

static Size size_for(float points) {
  float pixels = points * on.scale;
  return pixels > 840 ? GREAT : pixels > 300 ? LARGE : SMALL;
}

Cover cover(const char *art, float points) {
  Cover c = {-1, 1, RGB(0x1a1a1c)};
  if (!art || !*art) return c;
  uint64_t key = stream_id(art);
  Size want = size_for(points);
  bool soon = false;
  for (int s = want; s < SIZES; s++) {
    int layer = -1;
    Slot *slot = slot_for(art, key, s, s == (int)want || (s == SMALL && !soon), &layer);
    soon |= slot && slot->soon;
    if (!slot || slot->state != HERE) continue;
    float in = clampf((float)(on.now - slot->born) / .18f, 0, 1);
    if (s != SMALL && in < 1 && c.layer < 0) {                // a sharper one takes over where nothing was, or once it is whole
      int under = -1;
      for (int k = s + 1; k < SIZES; k++) {
        Slot *w = slot_for(art, key, k, false, &under);
        if (w && w->state == HERE) in = 1;
      }
    }
    if (in < 1) on.moving = true;
    return (Cover){layer, in, slot->color};
  }
  return c;
}
void cover_soon(const char *art, float points) {
  int layer;
  if (art && *art) slot_for(art, stream_id(art), size_for(points), true, &layer);
}

void ui_pictured(int layer, const char *art, const Color *color) {
  Slot *s = slot_at(layer);
  if (s->key != stream_id(art)) return;
  if (s->stale) return (void)(*s = (Slot){});
  s->state = color ? HERE : NONE;
  // What comes as soon as it is wanted is simply there.
  s->born = frame_no < 4 || on.now - s->asked < 1 / 24.0 ? 0 : on.now;
  if (color) s->color = *color;
}

// Those on their way keep their places: what comes late must not come over another.
void covers_forget(void) {
  for (int s = 0; s < SIZES; s++)
    for (int i = 0; i < MOST; i++)
      if (slots[s][i].state != ASKED) slots[s][i] = (Slot){};
}
void cover_again(const char *art) {
  uint64_t key = stream_id(art);
  for (int s = 0; s < SIZES; s++)
    for (int i = 0; i < MOST; i++)
      if (slots[s][i].key == key && slots[s][i].state == ASKED) slots[s][i].stale = true;   // it comes first, and is asked for again then
      else if (slots[s][i].key == key) slots[s][i] = (Slot){};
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

void cover_round(const char *art, float x, float y, float size, float alpha) { cover_flat((Rect){x - size / 2, y - size / 2, size, size}, size / 2, art, alpha, AZ_PERSON); }

// ---- the real things

Room room(float distance) { return (Room){.distance = distance, .light = 1, .sway = on.sway}; }

// What has no picture is a sleeve of plain coloured card: not a cover that hasn't come.
static Color card(StreamId id) {
  static const uint32_t cards[] = {0x7a3a33, 0x96653a, 0x877c50, 0x4a5f47, 0x3a565e, 0x3c4766, 0x5a4260, 0x74505a};
  uint32_t h = 2166136261u;                                   // by its text: an id is another number each time
  for (const char *t = stream_text(id); *t; t++) h = (h ^ (uint8_t)*t) * 16777619u;
  uint32_t c = cards[h >> 16 & 7];
  return RGB(c);
}

static int bodies;
int next_body(void) { return bodies; }

// Two sheets of card, folded: about a hundredth as thick as it is wide.
static float card_thick(float size) { return fmaxf(1.8f, size * .014f); }

int sleeve(const char *art, Pose p, float size, float light) {
  Cover c = cover(art, size);
  float thick = card_thick(size);
  Color side = {c.color.r * .86f, c.color.g * .86f, c.color.b * .86f, c.in};
  int b = az_body(SLEEVE, p, (Vec3){size / 2, size / 2, thick / 2}, fminf(thick * .32f, size * .005f), side, c.layer);
  az_body_at(b)->shade.x = light;
  bodies = b + 1;
  return b;
}

static Vec3 beside(const Body *b, float x, float y, float z) {   // a place told from a thing's own axes
  return (Vec3){b->x.w + b->x.x * x + b->y.x * y + b->z.x * z, b->y.w + b->x.y * x + b->y.y * y + b->z.y * z, b->z.w + b->x.z * x + b->y.z * y + b->z.z * z};
}

// Where such a place is on the screen, seen from `distance`.
Vec2 seen_at(int body, float x, float y, float distance) {
  const Body *b = az_body_at(body);
  Vec3 at = beside(b, x, y, b->half.z);
  float k = distance / (distance - at.z);
  return (Vec2){on.w / 2 + at.x * k, on.h / 2 - at.y * k};
}

// Without a picture of its own a thing is a sleeve of plain card; an album's has its name printed on it, and an empty playlist's has nothing in it.
const char *art_of(const StreamItem *it) {
  if (it->art && *it->art) return it->art;
  if (it->kind == STREAM_PLAYLIST) {
    const char *first = newest_in(it->id)[0];
    if (first && *first) return first;
  }
  static char name[8][512];
  static int at;
  char *n = name[at = (at + 1) % 8];
  Color c = card(it->id);
  bool album = it->kind != STREAM_PLAYLIST;
  if (album) snprintf(n, sizeof *name, "card:%02x%02x%02x:%s\t%s", (int)(c.r * 255), (int)(c.g * 255), (int)(c.b * 255), it->title, strcmp(it->subtitle, "Unknown Artist") ? it->subtitle : "");
  else snprintf(n, sizeof *name, "empty:%02x%02x%02x", (int)(c.r * 255), (int)(c.g * 255), (int)(c.b * 255));
  return n;
}

const char *art_of_song(const StreamTrack *t) {
  if (t->art && *t->art) return t->art;
  bool album = *t->album;
  return art_of(&(StreamItem){.id = album && t->album_id ? t->album_id : t->id, .kind = STREAM_ALBUM, .title = album ? t->album : t->title, .subtitle = t->artist});
}
const char *who(const StreamTrack *t) { return strcmp(t->artist, "Unknown Artist") ? t->artist : ""; }

// Every front is as big and stands as high as any other. A playlist's newest albums look out over the top of it.
Stood stand(const StreamItem *it, Pose p, float size, float light) {
  const char *art = art_of(it);
  int front = sleeve(art, p, size, light), last = front;
  if (it->kind != STREAM_PLAYLIST) return (Stood){front, size};
  const char *const *behind = newest_in(it->id);
  Body body = *az_body_at(front);
  float step = size * .036f, apart = card_thick(size) + size * .016f;
  int back = 0;
  for (int i = 0; behind[i] && back < 3; i++) {
    if (!strcmp(behind[i], art)) continue;
    back++;
    float k = 1 - .035f * back, lean = (stream_id(behind[i]) & 1 ? 1 : -1) * .006f * back;
    Pose q = {beside(&body, (stream_id(behind[i]) & 2 ? 1 : -1) * size * .004f, step * back + size * (1 - k) / 2, -apart * back), p.yaw, p.pitch, p.roll + lean};
    int b = sleeve(behind[i], q, size * k, light * (1 - .10f * back));
    az_behind_body(b, last);
    last = b;
  }
  return (Stood){front, size};
}

// Out of the middle of its sleeve, between the two sheets of card, by `out` of its width.
int record(int front, const Disc *d, float out, float turn) {
  Body j = *az_body_at(front);
  float size = j.half.x * 2, wide = size * .957f, share = d->songs > 18 ? 18 : d->songs;
  const Pressing *made = pressing_of(d->album);
  const char *label = label_of(d, made);
  Cover c = cover(label, wide * .33f);
  Color base = label_color(d, made);
  int b = az_body(RECORD, (Pose){.at = beside(&j, size * out, 0, 0)}, (Vec3){wide / 2, wide / 2, fminf(j.half.z * .42f, 1.2f)}, fminf(j.half.z * .3f, .8f), (Color){base.r, base.g, base.b, c.in}, c.layer);
  Body *r = az_body_at(b);
  float x = r->x.w, y = r->y.w, z = r->z.w;
  r->x = j.x, r->y = j.y, r->z = j.z;                         // it lies as the sleeve does
  r->x.w = x, r->y.w = y, r->z.w = z;
  r->turn = (Vec4){cosf(turn), sinf(turn), 0, 0};
  r->id[2] |= LABEL;
  if (made) {
    az_vinyl(b, made->how, made->one, made->two, made->three);
    if (made->how == VINYL_PICTURE) {
      Cover whole = cover(d->art, wide);
      if (whole.layer >= 0) r->id[1] = whole.layer, r->id[2] &= ~(uint32_t)BLANK, r->side.a = whole.in;
    }
  }
  int n = (int)share / 2;                                     // a side's worth
  for (int i = 0; i < n - 1 && i < 8; i++) r->gaps[i] = (i + 1.f) / n + .018f * sinf(i * 5.f + d->songs);
  az_behind_body(b, front);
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

static Scroll *caught;
static bool wheels;                                           // by two fingers on the pad
bool scroll_catch(Scroll *s) {
  bool moved = s && fabsf(s->speed) > 64;
  if (s && s != caught) s->speed = 0;
  if (s) s->goes = false;
  caught = s;
  return moved;
}
void scroll_slows(float speed) {
  if (caught && caught->speed) caught->speed = speed;
}
bool scroll_caught(const Scroll *s) { return caught == s; }
void scroll_let_go(bool thrown) {
  if (wheels) return;
  if (caught && !thrown) caught->speed = 0;
  caught = NULL;
}
bool scroll_step(Scroll *s, float end, float dt) {
  if (s == caught) return false;
  if (s->goes) {
    s->at = toward(s->at, s->to, dt, 16);
    s->speed = 0;
    if (fabsf(s->at - s->to) < .3f) s->at = s->to, s->goes = false;
    return true;
  }
  float to = clampf(s->at, s->from, fmaxf(end, s->from)), past = s->at - to;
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
  float out = s->at < s->from ? s->from - s->at : s->at > end ? s->at - end : 0;
  bool further = (s->at < s->from && dy > 0) || (s->at > end && dy < 0);
  s->at -= further ? dy * .55f * powf(fmaxf(1 - out / view, 0), 2) : dy;
  s->speed = -speed;
}

void scroll_to(Scroll *s, float to) {
  s->to = to;
  s->goes = true;
}

void scroll_wheel(Scroll *s, AzWheel how, float dy, float end) {
  if (dy) on.moving = true;                                   // by a hand: all the frames there are
  s->goes = false;
  if (how == AZ_NOTCH) {                                      // a wheel that clicks: each click a push
    s->speed = clampf(s->speed + dy * 90, -6000, 6000);
    return;
  }
  if (how == AZ_FINGERS) {                                    // past its end it gives way, as under a finger
    scroll_catch(s);
    wheels = true;
    return scroll_drag(s, -dy, 0, end, on.h);
  }
  if (how == AZ_LIFTED) {
    wheels = false;
    s->speed = 0;
    if (caught == s) caught = NULL;
    return;
  }
  static bool bounced;
  if (how == AZ_STILL) return (void)(bounced = false);
  float low = s->from, high = fmaxf(end, s->from);
  if (s->at + dy >= low && s->at + dy <= high) {
    s->speed = 0;
    s->at += dy;
    bounced = false;
  } else if (!bounced) {                                      // what is left of the push goes into the spring
    bounced = true;
    s->at = clampf(s->at + dy, low, high) + (dy > 0 ? .5f : -.5f);
    s->speed = clampf(dy * 60, -1800, 1800);
  }
}

// ---- how far down one is

static struct { Scroll *s; float at, top, foot, end; double seen; } bars[4];
static int bar_held = -1;
static float bar_grip;
static float bar_high(int i) { return fmaxf(36, (bars[i].foot - bars[i].top) * (bars[i].foot - bars[i].top) / fmaxf(bars[i].end + bars[i].foot - bars[i].top, 1)); }
void scroll_bar(int i, Scroll *s, float x, float top, float foot, float end) {
  bool another = bars[i].s != s || fabsf(bars[i].end - end) > 1;
  if (!another && fabsf(bars[i].at - s->at) > .5f) bars[i].seen = on.now;
  bars[i] = (typeof(*bars)){s, s->at, top, foot, end, another ? -9 : bars[i].seen};
  if (end < 1 || foot - top < 80) return;
  Rect strip = {x - 14, top, 14, foot - top};
  bool on_it = on.wide && (bar_held == i || (over(strip) && on.now - bars[i].seen < 1.6));
  if (on_it) bars[i].seen = on.now;
  float ago = (float)(on.now - bars[i].seen), a = 1 - ease(ago, .8f, 1.1f);
  if (a <= 0) return;
  if (ago > .75f) on.moving = true;
  else az_wake_in(.8f - ago);
  float past = s->at < 0 ? -s->at : s->at > end ? s->at - end : 0, high = fmaxf(12, bar_high(i) - past * .4f), wide = on_it ? 7 : on.wide ? 5 : 3;
  float y = s->at < 0 ? top : s->at > end ? foot - high : top + (foot - top - high) * s->at / end;
  az_fill((Rect){x - wide - 3, y, wide, high}, wide / 2, fade(WHITE, (on_it ? .60f : .38f) * a));
  if (on.wide) az_hot(strip, H_SCROLL, i, NULL);
}
void scroll_bar_touch(AzPhase phase, int i, float y) {
  Scroll *s = bars[i].s;
  if (!s) return;
  float room_ = fmaxf(bars[i].foot - bars[i].top - bar_high(i), 1), at = bars[i].top + room_ * clampf(s->at / fmaxf(bars[i].end, 1), 0, 1);
  if (phase == AZ_TOUCH) {
    bar_held = i;
    bar_grip = y >= at && y < at + bar_high(i) ? y - at : bar_high(i) / 2;
  }
  s->speed = 0;
  s->goes = false;
  s->at = clampf((y - bar_grip - bars[i].top) / room_, 0, 1) * bars[i].end;
  if (phase >= AZ_UP) bar_held = -1;
}
bool scroll_page(Scroll *s, int key, float view, float end) {
  if (!s || (key != 'P' && key != 'N' && key != 'H' && key != 'E')) return false;
  float to = key == 'H' ? 0 : key == 'E' ? end : clampf(s->at + (key == 'N' ? view : -view), 0, end), far = to - s->at;
  if (fabsf(far) > 4000) s->at = to - copysignf(4000, far);   // a long way is a short one, seen at its end
  scroll_to(s, to);
  return true;
}

// ---- a song that is about to be played

void about_to(StreamId song, bool touched) {
  static StreamId on_it, told;
  static double since;
  if (song != on_it) on_it = song, since = on.now;
  if (song == told) return;
  if (!touched && on.now - since < .12) return az_wake_in(.13f);
  told = song;
  stream_expect(core, song);
}

// ---- what can be touched

bool over(Rect r) { return !on.covered && on.px >= r.x && on.px < r.x + r.w && on.py >= r.y && on.py < r.y + r.h; }

static struct { char name[64]; Rect r; double since; uint32_t seen; } tipped;
static uint32_t tips = 1;                                     // frames: there may be a long time between two
void tip(Rect r, const char *name) {
  if (!name) return;
  if (strncmp(tipped.name, name, sizeof tipped.name - 1) || tipped.seen + 1 != tips) {
    copy_text(tipped.name, sizeof tipped.name, name);
    tipped.since = on.now;
  }
  tipped.r = r;
  tipped.seen = tips;
}
void tip_draw(void) {
  static const float RESTS = .7f;
  if (tipped.seen != tips++ || !on.wide) return;
  float t = (float)(on.now - tipped.since), a = ease(t, RESTS, RESTS + .12f);
  if (t < RESTS) return az_wake_in(RESTS - t);
  if (a < 1) on.moving = true;
  TextStyle s = {.size = 12, .weight = 540, .color = fade(WHITE, .92f * a)};
  float w = az_text_width(tipped.name, s) + 18, x = clampf(tipped.r.x + tipped.r.w / 2 - w / 2, 8, on.w - w - 8), y = tipped.r.y > on.h / 2 ? tipped.r.y - 26 : tipped.r.y + tipped.r.h + 4;
  az_fill((Rect){x, y, w, 24}, 12, fade(RGB(0x2a2a2e), a));
  az_text(x + 9, y + 16.5f, tipped.name, s);
}

// Pressed in at once, and out again a little slower, so that the shortest touch is seen.
float hand(int what, int n) {
  static struct { int what, n; float at; double seen; } all[32];
  int free_ = 0;
  for (int i = 0; i < 32; i++) {
    if (all[i].what == what && all[i].n == n) {
      free_ = i;
      break;
    }
    if (all[i].seen < all[free_].seen) free_ = i;
  }
  bool in = pressed(what, n);
  if (all[free_].what != what || all[free_].n != n) {
    if (!in) return 0;
    all[free_] = (typeof(*all)){what, n, 0, on.now};
  }
  float dt = clampf((float)(on.now - all[free_].seen), 0, 1 / 16.f), to = in;
  all[free_].at = toward(all[free_].at, to, dt, in ? 40 : 12);
  all[free_].seen = on.now;
  if (fabsf(all[free_].at - to) > .004f) on.moving = true;
  else all[free_].at = to;
  return all[free_].at;
}
void button(AzIcon icon, float x, float y, float size, Color c, int what, const char *name) { button_in(44, icon, x, y, size, c, what, name); }
void button_in(float wide, AzIcon icon, float x, float y, float size, Color c, int what, const char *name) {
  Rect r = {x - wide / 2, y - 22, wide, 44};
  float in = hand(what, 0), k = (over(r) ? 1.08f : 1) * (1 - .16f * in);
  if (on.wide && !over(r)) c.a *= .86f;
  if (in > .01f && !on.wide) az_fill((Rect){x - 24, y - 24, 48, 48}, 24, fade(WHITE, .12f * in * c.a));
  if (what == H_TOGGLE) play_or_pause(icon == AZ_PAUSE, x, y, size * k, c);
  else az_icon(icon, x, y, size * k, c);
  if (c.a > .3f) az_hot(r, what, 0, name);
  if (on.wide && over(r) && c.a > .3f) tip(r, name);
}
// One goes as the other comes, a little further than it ends.
void play_or_pause(bool playing, float x, float y, float size, Color c) {
  static bool was;
  static double at = -9;
  static double seen;
  if (was != playing) {
    was = playing;
    at = on.now - seen > .5 ? -9 : on.now;
  }
  seen = on.now;
  float t = clampf((float)(on.now - at) / .26f, 0, 1), k = t - 1, back = 1 + 2.7f * k * k * k + 1.7f * k * k;
  if (t < 1) {
    az_icon(playing ? AZ_PLAY : AZ_PAUSE, x, y, size * (1 - .6f * ease(t, 0, .6f)), fade(c, 1 - ease(t, 0, .45f)));
    on.moving = true;
  }
  az_icon(playing ? AZ_PAUSE : AZ_PLAY, x, y, size * (.4f + .6f * back), fade(c, ease(t, .1f, .6f)));
}
float turns(Turning *t, StreamId is, const char *a, const char *b) {
  if (t->is != is) {
    memcpy(t->was, t->now, sizeof t->was);
    copy_text(t->now[0], sizeof t->now[0], a);
    copy_text(t->now[1], sizeof t->now[1], b);
    t->at = t->is && on.now - t->seen < .25 ? on.now : -9;     // what nobody saw change has changed
    t->is = is;
  }
  t->seen = on.now;
  float k = clampf((float)(on.now - t->at) / .30f, 0, 1);
  if (k < 1) on.moving = true;
  return k;
}

float changes(Changing *c, const char *art) {
  if (strncmp(c->now, art, sizeof c->now - 1)) {
    c->at = *c->now && on.now - c->seen < .25 ? on.now : -9;
    memcpy(c->was, c->now, sizeof c->was);
    copy_text(c->now, sizeof c->now, art);
  }
  c->seen = on.now;
  float k = ease((float)(on.now - c->at), 0, .5f);
  if (k < 1) on.moving = true;
  return k;
}

// ---- cards

static const float CORNER = 46;                               // about as round as the screen's own
void held_drag(Held *h, float dx, float dy) {
  h->x.at += dx;
  h->y.at += h->y.at < 0 && dy < 0 ? dy * .3f : dy;
  h->x.speed = h->y.speed = 0;
}
void held_drift(Held *h, float dt) {
  float left = expf(-6 * dt);
  h->x.at += h->x.speed * (1 - left) / 6;
  h->y.at += h->y.speed * (1 - left) / 6;
  h->x.speed *= left;
  h->y.speed *= left;
}
bool held_step(Held *h, float dt, bool finger) {
  if (finger) return false;                                   // each touch wakes the screen by itself
  bool moving = az_spring(&h->x, dt, .42f, .12f);
  return az_spring(&h->y, dt, .42f, .12f) || moving;
}
float held_far(const Held *h) { return clampf(hypotf(h->x.at * .5f, fmaxf(h->y.at, 0)) / (on.h * .7f), 0, 1); }
Card card_of(const Held *h, Rect from, float round, Vec2 on_it, Vec2 there, float scale, float in) {
  // Where the finger has it: smaller the further it is pulled, and still under it.
  float far = held_far(h), k = 1 - .40f * far, x = h->fx + h->x.at - k * h->fx, y = h->fy + h->y.at - k * h->fy;
  float s = mix(scale, k, in), wide = powf(fmaxf(in, 0), 1.4f);   // it closes round what it came from a little before it is there
  Vec2 at = {mix(there.x, k * on_it.x + x, in), mix(there.y, k * on_it.y + y, in)};
  Rect cut = {mix(from.x, x, wide), mix(from.y, y, wide), mix(from.w, on.w * k, wide), mix(from.h, on.h * k, wide)};
  float off = clampf(fmaxf((1 - in) * 8, far * 24), 0, 1);
  return (Card){cut, mix(round, CORNER * off, clampf(wide, 0, 1)), s, off, {at.x - s * on_it.x, at.y - s * on_it.y}};
}
void card_shade(const Card *c, float a) {
  if (c->off > .01f) az_shadow((Rect){c->cut.x, c->cut.y + 12, c->cut.w, c->cut.h}, c->round, 34, fade(BLACK, .7f * c->off * a));
}
// Its rim catches a little light: black on black is still a thing.
void card_end(int begun, const Card *c, float a) {
  if (c->off <= .01f && fabsf(c->scale - 1) < .001f) return az_card_keep(begun);   // it fills the screen: there is nothing to cut
  az_card_end(begun, c->cut, c->round, c->scale, c->move);
  if (c->off > .01f) az_stroke(c->cut, c->round, .75f, fade(WHITE, .20f * c->off * a));
}
// The first half goes into the dark. True: there is nothing else to draw.
bool fades(float in) {
  in = clampf(in, 0, 1);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, in < .5f ? in * 2 : (1 - in) * 2));
  return in < .5f;
}
void steps_back(int begun, float by) {
  if (by < .001f) return az_card_keep(begun);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, .52f * by));
  float k = 1 - .07f * by;
  Rect to = {on.w * (1 - k) / 2, on.h * (1 - k) / 2, on.w * k, on.h * k};
  az_card_end(begun, to, CORNER * clampf(by * 6, 0, 1), k, (Vec2){to.x, to.y});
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
