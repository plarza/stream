// The Mac's library: Cover Flow on a black floor, and under it what is on the one in the middle.
#include "app.h"

static Spring flow, out, lift;
static bool fingers;             // the wheel or the mouse has it
static float speed;
static int lifted = -1;
static Scroll list;
static StreamId list_of;

static bool round_(int n) { return n >= 16; }   // enough of them to go round in a circle, so that no side is ever empty
static int wrapped(int i, int n) { return ((i % n) + n) % n; }

int flow_middle(void) {
  int n;
  shelf(&n);
  if (!n) return 0;
  int i = (int)lroundf(flow.at);
  return round_(n) ? wrapped(i, n) : (int)clampf(i, 0, n - 1);
}
float flow_place(void) { return flow.to; }
static float bounded(float at) {
  int n;
  shelf(&n);
  return round_(n) ? at : clampf(at, 0, fmaxf(0, n - 1));
}
void flow_to(int place, bool now) {
  int n;
  shelf(&n);
  if (!n) return;
  float to = place;
  if (round_(n)) to = flow.at + remainderf(place - flow.at, n);   // the shorter way round
  flow.to = roundf(to);
  if (now) {
    flow.at = flow.to;
    flow.speed = 0;
  }
}
void flow_go(int by) { flow.to = roundf(bounded(roundf(flow.to) + by)); }

// The stage's measures: the cover, its reflection, and nothing cut off.
static float stage(void) { return clampf(on.h * mix(.50f, .60f, ease(on.h, 600, 900)), 300, 760); }
static float cover_size(void) { return (stage() - 62) / 1.40f; }
Spot flow_spot(void) { return (Spot){.x = on.w / 2, .y = 62 + cover_size() / 2, .size = cover_size()}; }

bool plays_from(StreamId id, bool *now) {
  const StreamPlayer *p = stream_player(core);
  bool yes = p && p->track && (p->context_id == id || (!p->context_id && p->track->album_id == id));
  if (now) *now = yes && p->status == STREAM_PLAYING;
  stream_release(p);
  return yes;
}

static void draw_stage(float leaving) {
  int n, middle = (int)lroundf(flow.at);
  const StreamItem *all = shelf(&n);
  float h = stage(), size = cover_size(), y = h / 2 - (62 + size / 2), floor = y - size / 2 - .5f;
  Room r = room(h * 2.1f);
  int scene = az_scene_begin(on.w, h, r), first = -1;
  // The record is out of the sleeve it plays from, and the ones beside make room for it.
  float turned = out.at * (1 - ease(fabsf(flow.at - middle), 0, .42f));
  int reach = (int)(on.w / (size * .25f) / 2) + 3;
  for (int i = middle - reach; i <= middle + reach; i++) {
    if (!round_(n) && (i < 0 || i >= n)) continue;
    int k = wrapped(i, n);
    float d = i - flow.at, near = clampf(d, -1, 1), far = d - near;
    near = near * (1.5f - .5f * near * near);
    float up = k == lifted && fabsf(d) > .5f ? lift.at : 0;
    float x = near * size * .80f + far * size * .235f + (d > 0 ? near * turned * size * .30f : 0) - (fabsf(d) < .5f ? turned * size * .10f : 0);
    float z = -fabsf(near) * size * .50f + up * size * .12f - 200 * leaving;
    if (fabsf(x) > on.w * .5f / (1 - z / r.distance * -1) + size * 1.4f) continue;
    Pose p = {.at = {x, y, z}, .yaw = -near * (1.14f - up * .22f)};
    float light = 1 - .42f * ease(fabsf(d), 1, reach);
    Stood s = stand(all + k, p, size, fmaxf(3, size * .012f), light);
    if (first < 0) first = s.front;
    if (fabsf(d) < .5f && turned > .01f) {
      float disc = s.size * .97f, slide = s.size * .50f * turned;
      const StreamPlayer *now = stream_player(core);
      const char *art = now && now->track ? now->track->art : all[k].art;
      Body c = *az_body_at(s.front);                          // it slides along the sleeve, however that stands
      float under = fmaxf(3, size * .012f) + 1;
      Vec3 at = {c.x.w + c.x.x * slide - c.z.x * under, c.y.w, c.z.w + c.x.z * slide - c.z.z * under};
      int b = record(art, (Pose){.at = at, .yaw = p.yaw}, disc, record_turn(), feed(all[k].id)->page ? (int)feed(all[k].id)->page->songs : 10);
      az_behind_body(b, s.front);
      stream_release(now);
    }
    Vec2 at = az_project((Vec3){x, y, z});
    float half = fabsf(d) < .6f ? size / 2 : size * .13f;
    if (leaving < .01f) az_hot((Rect){at.x - half, at.y - size / 2, half * 2, size}, H_FLOW, i, kept(all[k].title));
  }
  if (first >= 0) mirror_from(first, floor, size * .40f, .34f);
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, h}, scene, 1 - ease(leaving, .05f, .9f));
}

Feed *flow_feed(void) {
  int n;
  const StreamItem *all = shelf(&n);
  static StreamId shown;
  if (!n) return NULL;
  StreamId id = all[flow_middle()].id;
  // What was shown stays until it has faded; the ones that only fly past are not opened.
  if (id != shown && (fabsf(flow.at - flow.to) > .5f || fabsf(flow.speed) > 6)) return NULL;
  return feed(shown = id);
}

// ---- under it: whose it is on the left, its songs on the right

static float deck_top(void) { return stage() + 6; }
static float deck_left(void) { return clampf(on.w * .30f, 300, 460); }

void head_actions(Feed *f, float x, float y, float alpha) {
  bool playing;
  plays_from(f->id, &playing);
  Rect play = {x, y - 22, 104, 44};
  if (f->editing) {
    az_fill(play, 22, fade(WHITE, (pressed(H_DONE, 0) ? .75f : .94f) * alpha));
    az_text(x + 52, y + 5.5f, "Done", in_middle((TextStyle){.size = 15.5f, .weight = 640, .color = fade(BLACK, alpha)}));
    if (alpha > .5f) az_hot(play, H_DONE, 0, "Done");
    return;
  }
  bool lit = over(play), down = pressed(H_PLAY, 0);
  az_fill(play, 22, fade(WHITE, (down ? .75f : lit ? 1 : .94f) * alpha));
  az_icon(playing ? AZ_PAUSE : AZ_PLAY, x + 28, y, 15, fade(BLACK, alpha));
  az_text(x + 43, y + 5.5f, playing ? "Pause" : "Play", (TextStyle){.size = 15.5f, .weight = 640, .color = fade(BLACK, alpha)});
  if (alpha > .5f) az_hot(play, H_PLAY, 0, playing ? "Pause" : "Play");
  x += 104 + 32;
  const StreamPage *p = f->page;
  button(AZ_SHUFFLE, x, y, 17, fade(WHITE, .9f * alpha), H_PLAY_SHUFFLED, "Shuffle");
  if (p && p->can_download) {
    x += 46;
    bool here = p->downloaded >= p->can_download;
    button(here || p->coming ? AZ_SAVED : AZ_SAVE, x, y, 17, fade(here ? ink_of(cover(p->item.art, 0).color) : WHITE, .9f * alpha), H_DOWNLOAD, here ? "Remove download" : "Download");
  }
  if (p && !p->yours && p->item.source != STREAM_LOCAL) {
    x += 46;
    button(p->saved ? AZ_CHECK : AZ_PLUS, x, y, 17, fade(WHITE, .9f * alpha), H_SAVE, p->saved ? "In your library" : "Add to library");
  }
  x += 46;
  button(AZ_MORE, x, y, 17, fade(WHITE, .9f * alpha), H_MORE, "More");
}

void table_head(const Feed *f, float x, float y, float w, float alpha) {
  static const char *names[] = {"", "Title", "Artist", "Album", "Time"};
  float left = x + 20 + 46, right = x + w - 20 - 52, room_ = right - left;
  float at[] = {0, left, left + room_ * .42f, left + room_ * .70f, x + w - 20};
  for (int s = STREAM_BY_TITLE; s <= STREAM_BY_LENGTH; s++) {
    bool on_ = f->sort == s;
    TextStyle t = type(12.5f, on_ ? 620 : 480, (on_ ? .9f : .38f) * alpha);
    if (s == STREAM_BY_LENGTH) t = at_right(t);
    float wide = az_text(at[s], y, names[s], t), from = s == STREAM_BY_LENGTH ? at[s] - wide : at[s];
    if (on_) az_icon(f->reversed ? AZ_RISE : AZ_DOWN, s == STREAM_BY_LENGTH ? from - 12 : from + wide + 11, y - 4, 9, fade(WHITE, .7f * alpha));
    if (alpha > .5f) az_hot((Rect){from - 8, y - 16, wide + 28, 24}, H_SORT, s, names[s]);
  }
}

static float list_end;
static void draw_deck(float alpha) {
  int n;
  const StreamItem *all = shelf(&n), *it = all + flow_middle();
  // The words belong to the cover that is nearest, and fade as it leaves the middle.
  alpha *= 1 - ease(fabsf(flow.at - roundf(flow.at)), .10f, .42f);
  float top = deck_top(), foot = on.h - dock_height(), x = 44, left = deck_left();
  if (alpha <= .001f) return;
  Feed *f = flow_feed();
  float size = on.w > 1500 ? 36 : 29, y = top + size;
  y += paragraph(x, y, left - x - 24, it->title, display(size, alpha), size * 1.12f, true) - size * 1.12f;
  const char *detail = f && f->page && *f->page->detail ? f->page->detail : "", *by = f && f->page ? f->page->by.name : it->subtitle;
  if (by && *by) {
    y += 27;
    float wide = az_text(x, y, by, within(type(16, 520, .86f * alpha), left - x - 24));
    if (f && f->page && f->page->by.id) az_hot((Rect){x - 6, y - 18, wide + 12, 26}, H_WHO, 0, kept(by));
  }
  if (*detail) az_text(x, y += 22, detail, within(type(13.5f, 430, .46f * alpha), left - x - 24));
  if (!f) return;
  if (y + 42 < foot - 24 && feed_count(f)) head_actions(f, x, y + 42, alpha);

  float list_x = left + 8, w = on.w - list_x - 24;
  int songs = feed_count(f);
  if (list_of != f->id) {
    list = (Scroll){};
    list_of = f->id;
  }
  RowLook look = row_look(f, w);
  float h = row_height(look), y0 = top + (look == ROW_TABLE ? 30 : 4);
  az_clip((Rect){list_x, y0, w, foot - y0});
  if (look == ROW_NUMBER) {                                   // an album: two columns, or one if they are few
    int columns = songs > 6 && w > 640 ? 2 : 1, per = (songs + columns - 1) / columns;
    float wide = columns == 2 ? (w - 16) / 2 : w;
    list_end = fmaxf(0, per * h + 24 - (foot - y0));
    for (int i = 0; i < songs; i++) {
      float mid = y0 + i % per * h + h / 2 - list.at;
      if (mid > y0 - h && mid < foot + h) song_row(f, i, list_x + i / per * (wide + 16), wide, mid, alpha, look);
    }
  } else {
    list_end = fmaxf(0, songs * h + 24 - (foot - y0));
    for (int i = (int)fmaxf(0, list.at / h); i < songs; i++) {
      float mid = y0 + i * h + h / 2 - list.at;
      if (mid > foot + h) break;
      song_row(f, i, list_x, w, mid, alpha, look);
    }
  }
  az_unclip();
  if (list.at > 1) az_gradient((Rect){list_x, y0, w, 24}, 0, BLACK, fade(BLACK, 0), 0, 1);
  if (list_end - list.at > 1) az_gradient((Rect){list_x, foot - 40, w, 40}, 0, fade(BLACK, 0), BLACK, 0, 1);
  if (look == ROW_TABLE && songs) table_head(f, list_x, top + 14, w, alpha);
}

void flow_draw(float leaving) {
  int n;
  shelf(&n);
  if (!n) {
    az_scene_skip();
    return;
  }
  draw_stage(leaving);
  draw_deck(1 - ease(leaving, 0, .35f));
}

bool flow_step(float dt) {
  int n;
  const StreamItem *all = shelf(&n);
  bool moving = false;
  static float seen;
  if (fingers) {
    speed = toward(speed, (flow.at - seen) / dt, dt, 40);
    moving = true;
  } else moving |= az_spring(&flow, dt, .46f, 0);
  seen = flow.at;
  if (n) {
    out.to = plays_from(all[flow_middle()].id, NULL);
    moving |= az_spring(&out, dt, .62f, .10f);
    if (out.at > .3f) {
      bool now;
      plays_from(all[flow_middle()].id, &now);
      moving |= now;                                          // the record turns
    }
  }
  const AzHot *h = on.px >= 0 && on.py < stage() ? az_hot_at(on.px, on.py) : NULL;
  int up = h && h->what == H_FLOW && n && fabsf(h->n - flow.at) > .5f ? wrapped(h->n, n) : -1;
  if (up >= 0) lifted = up;
  lift.to = up >= 0;
  moving |= az_spring(&lift, dt, .30f, .10f);
  moving |= scroll_step(&list, list_end, dt);
  return moving;
}

// ---- moving it

static float per_cover(void) { return cover_size() * .36f; }

static void let_go(void) {
  fingers = false;
  flow.to = roundf(bounded(flow.at + clampf(speed * .20f, -6, 6)));
  flow.speed = speed;
  speed = 0;
}

// On the stage it turns the flow, by as much as the fingers move; under it, it scrolls the songs.
bool flow_wheel(AzWheel how, float dx, float dy, float x, float y) {
  if (y > stage() && fabsf(dy) >= fabsf(dx)) {
    if (x > deck_left()) scroll_wheel(&list, how, dy, list_end);
    return true;
  }
  float d = fabsf(dx) > fabsf(dy) ? dx : dy;
  if (how == AZ_NOTCH) {
    flow_go(d > 0 ? 1 : -1);
    return true;
  }
  if (how == AZ_LIFTED || how == AZ_STILL) {
    if (fingers) let_go();
    return true;
  }
  if (how == AZ_MOMENTUM) return true;                        // the spring has it from where the fingers left
  fingers = true;
  flow.at = bounded(flow.at + d / per_cover());
  return true;
}

bool flow_drag(AzPhase phase, float dx, float y0) {
  if (y0 > stage()) return false;
  if (phase >= AZ_UP) {
    if (fingers) let_go();
    return true;
  }
  fingers = true;
  flow.at = bounded(flow.at - dx / per_cover());
  return true;
}

// The one in the middle plays; any other comes there.
void flow_press(int place) {
  int n;
  const StreamItem *all = shelf(&n);
  if (!n) return;
  if (place != (int)lroundf(flow.to)) {
    flow.to = place;
    return;
  }
  StreamId id = all[wrapped(place, n)].id;
  if (plays_from(id, NULL)) stream_toggle(core);
  else stream_play_item(core, id, false, answered, NULL);
}
