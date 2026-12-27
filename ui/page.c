// A page: an album, a playlist, an artist, a podcast. It comes out of the cover that was touched, and goes back into it.
#include "app.h"

enum { DEEP = 16 };
typedef struct {
  StreamItem it;
  char *words;
  Feed *feed;
  Spot from;
  Spring in;
  Scroll scroll;
} Page;
static Page pages[DEEP];
static int deep;

int pages_open(void) { return deep; }
float page_in(int i) { return i < deep ? pages[i].in.at : 0; }
StreamId page_id(int i) { return i < deep ? pages[i].it.id : 0; }
Feed *page_feed(void) { return deep ? pages[deep - 1].feed : NULL; }
static Page *top(void) { return deep ? pages + deep - 1 : NULL; }

static StreamItem copied(const StreamItem *it, char **words) {
  const char *art = it->art ? it->art : "";
  size_t a = strlen(it->title) + 1, b = strlen(it->subtitle) + 1, c = strlen(art) + 1;
  char *w = *words = malloc(a + b + c);
  StreamItem out = *it;
  out.title = memcpy(w, it->title, a);
  out.subtitle = memcpy(w + a, it->subtitle, b);
  out.art = memcpy(w + a + b, art, c);
  return out;
}

void page_open(const StreamItem *it, Spot from) {
  az_type_end();
  Page *t = top();
  if (t && t->it.id == it->id && t->in.to > 0) return;
  if (deep == DEEP) return;
  Page *p = pages + deep++;
  *p = (Page){.from = from, .in = {.to = 1}, .feed = feed(it->id)};
  p->it = copied(it, &p->words);
  feed_keep(p->feed);
}

void page_back(void) {
  for (int i = deep; i--;)
    if (pages[i].in.to > 0) {
      pages[i].in.to = 0;
      return;
    }
}

static bool has_record(const Page *p) { return p->it.kind == STREAM_ALBUM || p->it.kind == STREAM_PLAYLIST; }

// ---- its measures

static const float SIDE = 22;
static float cover_size(const Page *p) {
  if (on.wide) return clampf(fminf(on.w * .25f, on.h - dock_height() - 320), 180, 380);
  return has_record(p) ? on.w * .62f : on.w * .66f;
}
static float cover_top(void) { return on.wide ? 76 : on.top + 34; }
static float column(void) { return on.wide ? 44 + cover_size(&(Page){}) * 1.46f + 20 : 0; }   // past the record
static float title_size(const char *s) {   // a long name is set smaller, so that it still fits on two lines
  float size = on.wide ? 32 : 30, w = (on.wide ? column() - 44 : on.w) - SIDE * 2;
  while (size > 21 && paragraph(0, 0, w, s, display(size, 1), 1, false) > 2) size -= 1;
  return size;
}

static float head_end(const Page *p) {
  float t = title_size(p->it.title), w = on.w - SIDE * 2;
  return cover_top() + cover_size(p) + 26 + paragraph(0, 0, w, p->it.title, display(t, 1), t * 1.12f, false) + 56 + 66 + 12;
}

static int release_columns(void) { return on.wide ? (int)clampf((on.w - column()) / 190, 2, 6) : 2; }
static float release_size(void) {
  float w = on.wide ? on.w - column() - 48 : on.w - SIDE * 2, gap = 16;
  int n = release_columns();
  return (w - gap * (n - 1)) / n;
}
static float releases_height(const Page *p) {
  int n = p->feed->page ? (int)p->feed->page->release_count : 0, c = release_columns();
  return n ? 54 + (n + c - 1) / c * (release_size() + 58) : 0;
}

static float songs_width(void) { return on.wide ? on.w - column() - 24 : on.w; }
static float end(const Page *p) {
  float songs = feed_count(p->feed) * row_height(row_look(p->feed, songs_width())), foot = dock_height() ? dock_height() : on.foot;
  return fmaxf(0, (on.wide ? 88 : head_end(p)) + songs + releases_height(p) + 24 + foot - on.h);
}

// ---- drawing

static void draw_cover(const Page *p, const StreamItem *it, float in, float up) {
  float size = cover_size(p), q = clampf(in, 0, 1);
  Spot from = p->from;
  int place = on.wide ? -1 : shelf_place(p->it.id);
  if (place >= 0 && !search_on() && p == pages) from = wall_spot(place);
  float shown = from.size;
  float x = mix(from.x, SIDE + (on.wide ? 22 : 0) + size / 2, in), y = mix(from.y, cover_top() + size / 2 + up, in), s = mix(shown, size, in);
  if (y + s < -40) {
    az_scene_skip();
    return;
  }
  int scene = az_scene_begin(on.w, on.h, room(1500));
  Pose pose = {.at = {x - on.w / 2, on.h / 2 - y, 90 * sinf(q * PI)}, .yaw = mix(from.yaw, has_record(p) ? .10f : .05f, in), .pitch = mix(from.pitch, 0, in)};
  Stood front = stand(it, pose, s, mix(fmaxf(3, shown * .03f), 5, q), 1);
  float out = has_record(p) ? ease(in, .62f, 1.02f) : 0;
  if (out > .01f) {
    bool now;
    bool here = plays_from(p->it.id, &now);
    Body b = *az_body_at(front.front);
    float slide = front.size * .46f * out;
    Vec3 at = {b.x.w + b.x.x * slide - b.z.x * 5, b.y.w, b.z.w + b.x.z * slide - b.z.z * 5};
    int r = record(it->art, (Pose){.at = at, .yaw = pose.yaw}, front.size * .97f, here ? record_turn() : -1.1f * out, feed_count(p->feed));
    az_behind_body(r, front.front);
  }
  az_scene_end();
  float k = ease(in, .3f, 1);
  az_shadow((Rect){x - s / 2 + 6, y - s / 2 + 18, s * 1.0f, s * .98f}, 6, 30, fade(BLACK, .50f * k));
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1);
}

static void draw_releases(const Page *p, float x, float y0, float alpha) {
  const StreamPage *page = p->feed->page;
  int n = page ? (int)page->release_count : 0, c = release_columns();
  if (!n || y0 > on.h) {
    az_scene_skip();
    return;
  }
  float size = release_size(), step = size + 58;
  int scene = az_scene_begin(on.w, on.h, room(1300));
  int first = (int)clampf((-y0 - 54) / step, 0, n) * c;
  for (int i = first; i < n; i++) {
    float cx = x + size / 2 + i % c * (size + 16), cy = y0 + 54 + i / c * step + size / 2;
    if (cy - size / 2 > on.h) break;
    float back = pressed(H_RELEASE, i) ? 30 : over((Rect){cx - size / 2, cy - size / 2, size, size}) ? -14 : 0;
    stand(&page->releases[i].item, (Pose){.at = {cx - on.w / 2, on.h / 2 - cy, -back}, .yaw = (on.w / 2 - cx) / on.w * .14f}, size, 4, 1);
  }
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, alpha);
  az_text(x, y0 + 36, "Albums", display(19, alpha));
  for (int i = first; i < n; i++) {
    float left = x + i % c * (size + 16), y = y0 + 54 + i / c * step + size;
    if (y - size > on.h) break;
    const StreamItem *it = &page->releases[i].item;
    az_text(left, y + 22, it->title, within(type(15, 560, .95f * alpha), size));
    az_text(left, y + 39, it->subtitle, within(type(13, 430, .48f * alpha), size));
    if (alpha > .9f) az_hot((Rect){left, y - size, size, step - 10}, H_RELEASE, i, it->title);
  }
}

static void draw_songs(const Page *p, float x, float w, float y0, float from, float foot, float alpha) {
  RowLook look = row_look(p->feed, w);
  float h = row_height(look);
  int n = feed_count(p->feed);
  for (int i = (int)fmaxf(0, (from - y0) / h); i < n; i++) {
    float mid = y0 + i * h + h / 2;
    if (mid - h / 2 > foot) break;
    song_row(p->feed, i, x, w, mid, alpha, look);
  }
}

void page_draw(int i) {
  Page *p = pages + i;
  feed(p->it.id);                                             // looks whether anything changed
  const StreamPage *page = p->feed->page;
  StreamItem it = p->it;
  if (page) {
    if (*page->item.title) it.title = page->item.title;
    if (page->item.art && *page->item.art) it.art = page->item.art;
  }
  if (!it.art || !*it.art) {
    const StreamTrack *t = feed_track(p->feed, 0);
    if (t) it.art = t->art;
  }
  float in = p->in.at, dark = ease(in, .04f, .80f), v = ease(in, .42f, 1), up = -p->scroll.at, slide = 44 * (1 - v);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  az_hot((Rect){0, 0, on.w, on.h}, H_NONE, 0, NULL);
  Cover c = cover(it.art, 0);
  float deep_ = on.wide ? on.h : cover_top() + cover_size(p) * 1.75f;
  if (c.layer >= 0 && up > -deep_) az_wash((Rect){0, on.wide ? 0 : up, on.w, deep_}, c.layer, c.color, .5f, fade(RGB(0x787878), dark * c.in), 1);

  float foot = on.h - dock_height(), size = title_size(it.title), left = SIDE + (on.wide ? 22 : 0);
  float text_w = (on.wide ? column() - 44 : on.w) - SIDE * 2, y = cover_top() + cover_size(p) + 26 + size + (on.wide ? 0 : up) + slide;
  draw_cover(p, &it, in, on.wide ? 0 : up);
  if (y > -160) {
    y += paragraph(left, y, text_w, it.title, display(size, v), size * 1.12f, true) - size * 1.12f;
    const char *by = page && page->by.name && *page->by.name ? page->by.name : NULL;
    float w = 0;
    if (by) {
      w = az_text(left, y + 26, by, within(type(16.5f, 560, .92f * v), text_w));
      if (page->by.id && v > .9f) az_hot((Rect){left - 6, y + 8, w + 12, 28}, H_WHO, 0, by);
    }
    const char *detail = page ? page->detail : it.subtitle;
    if (detail) az_text(left, y + (by ? 46 : 26), detail, within(type(14, 430, .52f * v), text_w));
    if (feed_count(p->feed)) head_actions(p->feed, left, y + 84, v);
  }

  if (on.wide) {
    float x = column(), w = songs_width(), y0 = 88 - p->scroll.at;
    RowLook look = row_look(p->feed, w);
    az_clip((Rect){x, look == ROW_TABLE ? 84 : 60, w, foot - 60});
    draw_songs(p, x, w, y0, 60, foot, v);
    draw_releases(p, x + 20, y0 + feed_count(p->feed) * row_height(look), v);
    az_unclip();
    if (look == ROW_TABLE && feed_count(p->feed)) table_head(p->feed, x, 76, w, v);
    button(AZ_LEFT, 100, 26, 16, fade(WHITE, v), H_BACK, "Back");
  } else {
    float y0 = head_end(p) + up + slide;
    draw_songs(p, 0, on.w, y0, 0, foot, v);
    draw_releases(p, SIDE, y0 + feed_count(p->feed) * row_height(row_look(p->feed, on.w)), v);
    // Its name goes with you once it has left the screen.
    float gone = ease(p->scroll.at, cover_top() + cover_size(p) - on.top - 30, cover_top() + cover_size(p) + 40 - on.top) * v;
    if (p->scroll.at > 4) {
      Rect strip = {0, 0, on.w, on.top + 58};
      az_behind(strip);
      az_edge(strip, 14, fade(BLACK, .5f * v), 0, -1);
      az_fill((Rect){0, 0, on.w, on.top + 30}, 0, fade(BLACK, .9f * gone));
      az_gradient((Rect){0, on.top + 30, on.w, 28}, 0, fade(BLACK, .9f * gone), fade(BLACK, 0), 0, 1);
      az_text(on.w / 2, on.top + 22, it.title, within(in_middle(type(16, 650, gone)), on.w - 80));
    }
    az_fill((Rect){on.w / 2 - 18, on.top + 4, 36, 5}, 2.5f, fade(WHITE, .34f * v * (1 - ease(p->scroll.at, 0, 24))));
  }
}

// ---- moving

static void drop(Page *p) {
  feed_let_go(p->feed);
  free(p->words);
  *p = (Page){};
}

bool page_step(float dt, bool held) {
  bool moving = false;
  for (int i = 0; i < deep; i++)
    if (!(held && i == deep - 1)) moving |= az_spring(&pages[i].in, dt, pages[i].in.to > 0 ? .46f : .40f, pages[i].in.to > 0 ? .08f : 0);
  while (deep && pages[deep - 1].in.to == 0 && pages[deep - 1].in.at < .004f && !held) {
    drop(pages + --deep);
    moving = true;
  }
  Page *p = top();
  if (p) moving |= scroll_step(&p->scroll, end(p), dt);
  if (p) p->scroll.held = false;
  return moving;
}

void pages_close(void) {
  while (deep) drop(pages + --deep);
}

static bool pulled;
void page_drag(float dy, float v) {
  Page *p = top();
  if (!p) return;
  if (!pulled && (dy < 0 || p->scroll.at > 0)) {
    p->scroll.held = true;
    scroll_drag(&p->scroll, dy, v, end(p), on.h);
    if (p->scroll.at >= 0) return;
    p->scroll = (Scroll){};
  }
  pulled = true;                                              // the finger has the page, not what's on it
  p->scroll = (Scroll){};
  p->in.at = clampf(p->in.at - dy / (on.h * .62f), 0, 1);
  p->in.speed = 0;
}
void page_drop(float v) {
  Page *p = top();
  if (p && pulled) {
    p->in.speed = -v / (on.h * .62f);
    p->in.to = p->in.at > .80f && v < 500 ? 1 : v < -300 ? 1 : 0;
  }
  pulled = false;
}
bool page_is_pulled(void) { return pulled; }
void page_wheel(AzWheel how, float dy) {
  Page *p = top();
  if (p) scroll_wheel(&p->scroll, how, dy, end(p));
}

void page_release(int n) {
  Page *p = top();
  if (!p || !p->feed->page || n >= (int)p->feed->page->release_count) return;
  float size = release_size();
  int c = release_columns();
  float x = (on.wide ? column() + 20 : SIDE) + size / 2 + n % c * (size + 16);
  float y0 = (on.wide ? 88 : head_end(p)) - p->scroll.at + feed_count(p->feed) * row_height(row_look(p->feed, songs_width()));
  page_open(&p->feed->page->releases[n].item, (Spot){.x = x, .y = y0 + 54 + n / c * (size + 58) + size / 2, .size = size});
}
