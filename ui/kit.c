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

void line_cover(float x, float m, const char *art, float a) { cover_flat((Rect){x, m - LINE_COVER / 2, LINE_COVER, LINE_COVER}, 4, art, a, AZ_NOTE); }
void line_words(float x, float m, float right, const char *title, const char *under, bool heard, float a) {
  bool two = under && *under;
  az_text(x, two ? m - 3 : m + 5.5f, title, within(type(on.wide ? 15 : 16.5f, heard ? 680 : 510, (heard ? 1 : .92f) * a), right - x));
  if (two) az_text(x, m + 15, under, within(type(13.5f, 430, .54f * a), right - x));
}
void line_heard(float x, float m, float size, bool playing, float a) {
  az_fill((Rect){x, m - size / 2, size, size}, 4, fade(BLACK, .55f * a));
  dancing(x + size / 2, m, fade(WHITE, a), playing);
}

void cover_round(const char *art, float x, float y, float size, float alpha) { cover_flat((Rect){x - size / 2, y - size / 2, size, size}, size / 2, art, alpha, AZ_PERSON); }

// ---- the real things

Room room(float distance) { return (Room){.distance = distance, .light = 1, .sway = on.sway}; }
Room room_of_many(float distance) { return (Room){.distance = distance, .light = 1, .dark = .7f, .lamps = 4, .sway = {on.sway.x * 2, on.sway.y * 2}}; }

// What has no picture is a sleeve of plain coloured card: not a cover that hasn't come.
static Color card(StreamId id) {
  static const uint32_t cards[] = {0x7a3a33, 0x96653a, 0x877c50, 0x4a5f47, 0x3a565e, 0x3c4766, 0x5a4260, 0x74505a};
  uint32_t h = 2166136261u;                                   // by its text: an id is another number each time
  for (const char *t = stream_text(id); *t; t++) h = (h ^ (uint8_t)*t) * 16777619u;
  uint32_t c = cards[h >> 16 & 7];
  return RGB(c);
}

int sleeve(const char *art, Pose p, float size, float light) { return az_sleeve(cover(art, size), p, size, light); }

// Where such a place is on the screen, of the scene that is being made.
Vec2 seen_at(int body, float x, float y) {
  const Body *b = az_body_at(body);
  Vec3 at = {b->x.w + b->x.x * x + b->y.x * y + b->z.x * b->half.z, b->y.w + b->x.y * x + b->y.y * y + b->z.y * b->half.z, b->z.w + b->x.z * x + b->y.z * y + b->z.z * b->half.z};
  return az_project(at);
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
  int back = 0;
  for (int i = 0; behind[i] && back < 3; i++) {
    if (!strcmp(behind[i], art)) continue;
    back++;
    last = az_sleeve_behind(front, last, back, cover(behind[i], size), size, light, (stream_id(behind[i]) & 1 ? 1 : -1) * .006f * back);
  }
  return (Stood){front, size};
}

// Out of the middle of its sleeve, between the two sheets of card, by `out` of its width.
int record(int front, const Disc *d, float out, float turn) {
  float wide = az_body_at(front)->half.x * 2;
  const Pressing *made = pressing_of(d->album);
  AzDisc is = {.label = cover(label_of(d, made), wide * .33f), .picture = {.layer = -1}, .songs = d->songs, .strip = d->strip};
  is.label.color = label_color(d, made);
  if (made) is.how = made->how, is.one = made->one, is.two = made->two, is.three = made->three;
  if (made && made->how == VINYL_PICTURE) is.picture = cover(d->art, wide);
  return az_record(front, &is, out, turn);
}

// ---- a song from end to end

int strip_of(const StreamTrack *t, float *in) {
  static StreamId is;
  static double came;
  static bool had;
  const StreamShape *s = stream_shape(core, t);
  if (is != t->id) is = t->id, came = s ? -9 : 0, had = s != NULL;   // known already, it is simply there
  if (s && !had) had = true, came = on.now;
  *in = s ? ease((float)(on.now - came), 0, .45f) : 0;
  if (!s) return -1;
  if (*in < 1) on.moving = true;
  static_assert(sizeof *s == 3 * AZ_STRIP);
  int n = az_strip(t->id, s->loud);
  stream_release(s);
  return n;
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

void button(AzIcon icon, float x, float y, float size, Color c, int what, const char *name) { button_in(44, icon, x, y, size, c, what, name); }
void button_in(float wide, AzIcon icon, float x, float y, float size, Color c, int what, const char *name) {
  Rect r = {x - wide / 2, y - 22, wide, 44};
  if (on.wide && !az_over(r)) c.a *= .86f;
  if (what != H_TOGGLE) return az_button(r, icon, size, c, what, name);
  az_play_or_pause(icon == AZ_PAUSE, x, y, size * (az_over(r) ? 1.08f : 1) * (1 - .16f * az_sprung(what, 0)), c);
  if (c.a <= .3f) return;
  az_hot(r, what, 0, name);
  if (az_over(r)) az_tip(r, name);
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
