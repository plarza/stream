// A wall of covers. There is one kind: the library, an artist's records and the albums your files make up are all this, as large, as far apart
// and lit alike. The cover under the mouse comes forward, leans after it, says its name and can be played from there.
#include "app.h"

static const float ROUND = .44f;                              // the wall is a little round, so that each shows a side
static float gap_of(int n) { return on.wide ? clampf(34 - n, 18, 28) : n == 1 ? 0 : 13 - n; }

static Spot in_columns(const Grid *g, int i, int n) {
  float gap = gap_of(n), size = n == 1 && !on.wide ? g->w * .85f : (g->w - gap * (n - 1)) / n;
  float step = on.wide ? size * 1.03f + gap + 32 : n == 1 ? size * 1.04f + 88 : size * 1.05f + gap + 2;   // a stack looks out over its front
  return (Spot){.x = n == 1 ? g->x + g->w / 2 : g->x + size / 2 + (i % n) * (size + gap), .y = g->y + size * .59f + (i / n) * step, .size = size};
}
// Between two sizes one is on its way from the one to the other.
Spot grid_place(const Grid *g, int i) {
  int n = (int)floorf(g->columns);
  float t = g->columns - n;
  Spot a = in_columns(g, i, n);
  if (t < 1e-3f) return a;
  Spot b = in_columns(g, i, n + 1);
  t = ease(t, 0, 1);
  return (Spot){.x = mixf(a.x, b.x, t), .y = mixf(a.y, b.y, t), .size = mixf(a.size, b.size, t)};
}
float grid_height(const Grid *g, int count) {
  if (!count) return 0;
  Spot last = grid_place(g, count - 1);
  return last.y + last.size / 2 + (on.wide ? 44 : g->columns < 1.5f ? 84 : 24) - g->y;
}
static float away_at(float y) {                               // 0 in the middle of the screen, 1 past its ends
  float u = fabsf(y - on.h * .5f) / (on.h * .5f);
  return on.wide ? ease(u, .80f, 1.5f) : ease(u, .52f, 1.25f);
}
Spot grid_spot(const Grid *g, int i) {
  Spot s = grid_place(g, i);
  s.pitch = (s.y > on.h * .5f ? 1 : -1) * (on.wide ? .34f : .62f) * away_at(s.y) + g->lean;
  s.yaw = (s.x - g->x - g->w / 2) / fmaxf(g->w, on.page * .5f) * (on.wide ? ROUND : ROUND * .8f);
  if (on.wide) s.pitch -= (s.y - on.h * .5f) / on.h * .24f;
  return s;
}

static Pose stands(const Grid *g, int i, Spot s, float back, float t, float up) {
  float jump = az_still ? 0 : sinf(t * PI) * s.size * .22f * (float)((i * 7) % 3);   // on their way to another size some pass before others
  Pose p = {.at = {s.x - on.w / 2, on.h / 2 - s.y, back + jump - away_at(s.y) * (on.wide ? 40 : 90) - az_sprung(g->what, i) * (on.wide ? s.size * .10f : 84) + up * s.size * .16f}, .pitch = s.pitch, .yaw = s.yaw};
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
  float k = az_over(round) ? 1.08f : 1;
  az_shadow((Rect){x - r, y - r + 3, r * 2, r * 2}, r, 10, fade(BLACK, .45f));
  az_fill((Rect){x - r * k, y - r * k, r * 2 * k, r * 2 * k}, r * k, WHITE);
  az_icon(now ? AZ_PAUSE : AZ_PLAY, x + (now ? 0 : r * .06f), y, r * .92f, BLACK);
}
// The round sticker a new record comes with.
static void sticker(Vec2 at, float size, float alpha) {
  float r = clampf(size * .145f, 15, 25);
  az_shadow((Rect){at.x - r, at.y - r + 1.5f, r * 2, r * 2}, r, 5, fade(BLACK, .40f * alpha));
  az_fill((Rect){at.x - r, at.y - r, r * 2, r * 2}, r, fade(WHITE, alpha));
  az_text(at.x, at.y + r * .245f, "New", in_middle((TextStyle){.size = r * .70f, .weight = 760, .color = fade(BLACK, alpha)}));
}

// The first of those that can be seen: a wall of thousands costs no more than one of twenty.
static int first_seen(const Grid *g, int n) {
  int lo = 0, hi = n;
  while (lo < hi) {
    int mid = (lo + hi) / 2;
    Spot s = grid_place(g, mid);
    if (s.y < -s.size * 1.6f) lo = mid + 1;
    else hi = mid;
  }
  int row = (int)ceilf(g->columns) + 1;                       // between two sizes they aren't quite in order
  return lo > row ? lo - row : 0;
}

// `leaving`: how far something comes over it. `chosen`: by the arrow keys, or -1.
void grid_draw(const Grid *g, int n, const StreamItem *(*at)(int i), bool (*is_new)(int i), int chosen, float leaving, float alpha) {
  float back = az_still ? 0 : -340 * leaving, t = g->columns - floorf(g->columns), here = (1 - ease(leaving, .05f, .9f)) * alpha;
  bool still = leaving < .01f, touched = leaving < .985f && alpha > .5f;   // what is over it takes what it gets; on its way out that is nothing
  float distance = on.wide ? fmaxf(on.w, on.h) * 1.05f : 1100;
  struct { Vec2 at; float size, light; } stickers[16];
  struct { int i; Spot s; float up; } up[32];
  int new_ = 0, ups = 0, first = first_seen(g, n);
  Room r = room_of_many(distance);
  r.before.x = g->x + g->w / 2 - on.w / 2;                    // the camera stands before the wall, wherever in the window that is
  int scene = az_scene_begin(on.w, on.h, r);
  int last = first;
  for (int i = first; i < n; i++, last = i) {
    const StreamItem *it = at(i);
    Spot s = grid_spot(g, i);
    if (s.y > on.h + s.size * 1.6f || !it) break;
    if (s.y < -s.size * 1.6f) continue;
    Rect about = {s.x - s.size / 2 - 4, s.y - s.size / 2 - 4, s.size + 8, s.size + 8};
    if (page_is_out(it->id)) {                                // it is with its page; touched on its way back, it turns round
      if (touched) az_hot(about, g->what, i, kept(it->title));
      continue;
    }
    if (s.y > on.h + s.size * .6f || s.y < -s.size * .6f) {   // just out of sight: its cover is fetched before it is seen
      cover_soon(it->kind == STREAM_ARTIST ? it->art : art_of(it), s.size);
      continue;
    }
    float over = on.wide ? az_raised(g->what, i, still && (i == chosen || az_under_mouse(g->what, i) || az_under_mouse(g->plays, i))) : 0;
    if (over > .02f && ups < 32) up[ups++] = (typeof(*up)){i, s, over};
    float light = (1 - (on.wide ? .30f : .62f) * away_at(s.y)) * (1 - .30f * az_press(g->what, i));
    int front = it->kind == STREAM_ARTIST ? -1 : stand(it, stands(g, i, s, back, t, over), s.size, light).front;
    if (front >= 0 && new_ < 16 && is_new && is_new(i)) stickers[new_++] = (typeof(*stickers)){seen_at(front, s.size * .345f, s.size * .345f), s.size, light};
    if (touched) az_hot(about, g->what, i, kept(it->title));
  }
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, here);
  for (int i = 0; i < new_ && here > 0; i++) sticker(stickers[i].at, stickers[i].size, here * stickers[i].light);
  for (int i = first; i < last && here > 0; i++) {            // an artist isn't a record: only a picture of them, and flat
    const StreamItem *it = at(i);
    if (it->kind != STREAM_ARTIST || page_is_out(it->id)) continue;
    Spot s = grid_spot(g, i);
    if (s.y < -s.size || s.y > on.h + s.size) continue;
    float over = on.wide ? az_raised(g->what, i, still && (i == chosen || az_under_mouse(g->what, i))) : 0;
    cover_round(it->art, s.x, s.y, s.size * (1 + over * .03f - az_sprung(g->what, i) * .07f), here * (1 - .3f * az_press(g->what, i)) * (1 - .62f * away_at(s.y)));
  }
  for (int k = 0; k < ups && still; k++) {                    // its name under it, and what plays it on it
    const StreamItem *it = at(up[k].i);
    Spot s = up[k].s;
    char line[256];
    snprintf(line, sizeof line, *it->subtitle && strcmp(it->subtitle, "Unknown Artist") ? "%s  ·  %s" : "%s", it->title, it->subtitle);
    az_text(s.x, s.y + s.size / 2 + 25 + fmaxf(0, s.size - 240) * .05f + 2 * (1 - up[k].up), line, within(in_middle(type(13.5f, 540, .92f * up[k].up * alpha)), s.size + 12));
    if (up[k].up < .5f || s.size < 110) continue;
    float round = clampf(s.size * .10f, 17, 24), x = s.x + s.size / 2 - round - 10, y = s.y + s.size / 2 - round - 10;
    beat(x, y, round, it->id);
    az_hot((Rect){x - round - 4, y - round - 4, round * 2 + 8, round * 2 + 8}, g->plays, up[k].i, "Play");
  }
  float names = on.wide ? 0 : (1 - ease(g->columns, 1.02f, 1.4f)) * (1 - ease(leaving, 0, .4f)) * alpha;   // one to a row, each says its name
  for (int i = first; i < last && names > 0; i++) {
    Spot s = grid_spot(g, i);
    float y = s.y + s.size / 2 + 34, a = names * (1 - ease(fabsf(s.y - on.h * .45f), on.h * .26f, on.h * .46f));
    if (y < 0 || y > on.h + 40) continue;
    az_text(s.x, y, at(i)->title, within(in_middle(display(20, a)), on.w - 60));
    az_text(s.x, y + 21, at(i)->subtitle, within(in_middle(type(14, 450, .55f * a)), on.w - 60));
  }
}
