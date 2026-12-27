// What plays, on the whole screen. On the iPhone in the colours of its cover; on the Mac alone on a black floor.
#include "app.h"

static Spring in_, side;         // side: 0 the cover, 1 the words or the queue
static PlayerMode mode, last = PLAYER_LYRICS;
static float turn;               // of the record
static Scroll words, queue_;
static double words_left;        // when the finger last had the words
static bool pulled;
static StreamId words_of;
static struct { int n; float y, start; bool on; } grip;

float player_in(void) { return in_.at; }
bool player_is_open(void) { return in_.to > 0; }
float record_turn(void) { return turn; }

void player_open(PlayerMode m) {
  const StreamPlayer *p = stream_player(core);
  bool any = p && p->track;
  stream_release(p);
  if (!any) return;
  az_type_end();
  in_.to = 1;
  if (in_.at < .02f) side.at = m != PLAYER_COVER;
  player_mode(m);
}
void player_close(void) { in_.to = 0; }
void player_reset(void) {
  in_ = side = (Spring){};
  mode = PLAYER_COVER;
  words_of = 0;
  grip.on = false;
}
void player_mode(PlayerMode m) {
  mode = m;
  side.to = m != PLAYER_COVER;
  if (m != PLAYER_COVER) last = m;
  if (m == PLAYER_QUEUE) queue_ = (Scroll){};
  words_left = 0;
}

void player_choose(PlayerMode m) {
  if (!player_is_open()) player_open(m);
  else player_mode(mode == m ? PLAYER_COVER : m);
}

// ---- the words

enum { MOST_LINES = 1024 };
static float line_y[MOST_LINES + 1], words_end, words_view;
static int lines_n;

static int line_now(const StreamLyrics *l) {
  int64_t ms = (int64_t)((song_at() + .12f) * 1000);
  int at = -1;
  if (l->sync == STREAM_UNSYNCED) return -1;
  for (int i = 0; i < lines_n && l->lines[i].start_ms <= ms; i++) at = i;
  return at;
}

static void draw_words(const StreamTrack *t, Rect r, float size, float alpha, float dt) {
  const StreamLyrics *l = stream_lyrics(core, t);
  if (alpha <= .001f || !l || l->state != STREAM_LYRICS_FOUND) {
    if (l && l->state == STREAM_LYRICS_NONE) az_text(r.x, r.y + r.h * .4f, "No lyrics", display(size, .4f * alpha));
    stream_release(l);
    return;
  }
  TextStyle look = display(size, 1);
  look.weight = 720;
  look.wide = 104;
  float step = size * 1.2f, y = 0;
  lines_n = l->line_count < MOST_LINES ? (int)l->line_count : MOST_LINES;
  static StreamId measured;
  static float measured_w, measured_size;
  if (measured != t->id || measured_w != r.w || measured_size != size) {
    for (int i = 0; i < lines_n; i++) {
      line_y[i] = y;
      y += (*l->lines[i].text ? paragraph(0, 0, r.w, l->lines[i].text, look, step, false) : step * .5f) + size * .62f;
    }
    line_y[lines_n] = y;
    measured = t->id;
    measured_w = r.w;
    measured_size = size;
  }
  if (words_of != t->id) {
    words = (Scroll){};
    words_of = t->id;
    words_left = 0;
  }
  int now = line_now(l);
  words_end = fmaxf(0, line_y[lines_n] - r.h * .55f);
  words_view = r.h;
  bool follows = l->sync != STREAM_UNSYNCED && on.now - words_left > 3;
  if (follows) {
    float to = clampf(line_y[now < 0 ? 0 : now] - r.h * .26f, -r.h * .26f, words_end);
    if (fabsf(to - words.at) > .3f) on.moving = true;
    bool arriving = side.at < .5f;                            // it opens on the line that is sung
    words.at = arriving || fabsf(to - words.at) > r.h * 2 ? to : toward(words.at, to, dt, 7);
  }
  static float glow[MOST_LINES];
  az_clip(r);
  for (int i = 0; i < lines_n; i++) {
    float top = r.y + size + line_y[i] - words.at, high = line_y[i + 1] - line_y[i];
    if (top + high < r.y || top - size > r.y + r.h) continue;
    glow[i] = side.at < .5f ? i == now : toward(glow[i], i == now, dt, 12);
    if (fabsf(glow[i] - (i == now)) > .01f) on.moving = true;
    float edge = ease(top, r.y - size * .2f, r.y + size * 1.8f) * (1 - ease(top, r.y + r.h - size * 2.4f, r.y + r.h));
    float a = l->sync == STREAM_UNSYNCED ? .92f : mix(i < now ? .26f : .36f, 1, glow[i]);
    look.color = fade(WHITE, a * edge * alpha);
    paragraph(r.x, top, r.w, l->lines[i].text, look, step, true);
    if (l->sync != STREAM_UNSYNCED && alpha > .9f) az_hot((Rect){r.x, top - size, r.w, high}, H_LINE, i, kept(l->lines[i].text));
  }
  az_unclip();
  stream_release(l);
}

void player_line(int n) {
  const StreamPlayer *p = stream_player(core);
  const StreamLyrics *l = p && p->track ? stream_lyrics(core, p->track) : NULL;
  if (l && n < (int)l->line_count && l->lines[n].start_ms >= 0) stream_seek(core, (uint32_t)l->lines[n].start_ms);
  words_left = 0;
  stream_release(l);
  stream_release(p);
}

// ---- the queue: what was added, then what it plays from, then what comes by itself

static const float QUEUED = 58;
static int queue_count(const StreamQueue *q) { return q ? (int)(q->up_next_count + q->context_count + q->autoplay_count) : 0; }
static const StreamQueued *queued(const StreamQueue *q, int i) {
  if (i < 0) return NULL;
  uint32_t k = i;
  if (k < q->up_next_count) return q->up_next + k;
  k -= q->up_next_count;
  if (k < q->context_count) return q->context + k;
  k -= q->context_count;
  return k < q->autoplay_count ? q->autoplay + k : NULL;
}
static float queue_top;

static void draw_queue(Rect r, float alpha) {
  const StreamQueue *q = stream_queue(core);
  int n = queue_count(q);
  queue_top = r.y;
  if (alpha <= .001f || !n) {
    if (!n && alpha > .001f) az_text(r.x, r.y + r.h * .4f, "Nothing after this", display(24, .4f * alpha));
    stream_release(q);
    return;
  }
  az_clip(r);
  int to = grip.on ? (int)clampf((grip.y - r.y + queue_.at) / QUEUED, 0, n - 1) : -1;
  for (int i = (int)fmaxf(0, queue_.at / QUEUED - 1); i < n; i++) {
    float mid = r.y + i * QUEUED + QUEUED / 2 - queue_.at;
    // The others make way for the one that is carried.
    if (grip.on && i != grip.n) mid += i > grip.n && i <= to ? -QUEUED : i < grip.n && i >= to ? QUEUED : 0;
    if (grip.on && i == grip.n) mid = grip.y;
    if (mid - QUEUED > r.y + r.h) break;
    const StreamTrack *t = queued(q, i)->track;
    float edge = 1 - ease(mid, r.y + r.h - 70, r.y + r.h), a = alpha * edge;
    Rect row = {r.x - 8, mid - QUEUED / 2, r.w + 8, QUEUED};
    if (over(row) || pressed(H_JUMP, i) || (grip.on && i == grip.n)) az_fill(row, 12, fade(WHITE, (grip.on && i == grip.n ? .16f : .08f) * a));
    cover_flat((Rect){r.x, mid - 22, 44, 44}, 4, t->art, a, AZ_NOTE);
    az_text(r.x + 58, mid - 3, t->title, within(type(16, 520, .96f * a), r.w - 150));
    az_text(r.x + 58, mid + 15, t->artist, within(type(13.5f, 430, .54f * a), r.w - 150));
    az_icon(AZ_CLEAR, r.x + r.w - 58, mid, 11, fade(WHITE, .42f * a));
    az_icon(AZ_GRIP, r.x + r.w - 18, mid, 15, fade(WHITE, .42f * a));
    if (alpha < .9f) continue;
    az_hot((Rect){r.x - 8, row.y, r.w - 76, QUEUED}, H_JUMP, i, kept(t->title));
    az_hot((Rect){r.x + r.w - 76, row.y, 38, QUEUED}, H_TAKE_OUT, i, "Take out of the queue");
    az_hot((Rect){r.x + r.w - 38, row.y, 46, QUEUED}, H_GRIP, i, "Move");
  }
  az_unclip();
  stream_release(q);
}

void queue_jump(int n) {
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, n) : NULL;
  if (s) stream_queue_jump(core, s->key);
  stream_release(q);
}
void queue_take_out(int n) {
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, n) : NULL;
  if (s) stream_queue_remove(core, &s->key, 1);
  stream_release(q);
}
void queue_grip(AzPhase phase, int n, float y) {
  if (phase == AZ_TOUCH) grip = (typeof(grip)){.n = n, .on = true, .start = y};
  grip.y = y;
  if (phase < AZ_UP) return;
  const StreamQueue *q = stream_queue(core);
  int count = queue_count(q), to = (int)clampf((y - queue_top + queue_.at) / QUEUED, 0, count - 1);
  if (phase == AZ_UP && q && to != grip.n && grip.n < count) {
    const StreamQueued *before = queued(q, to > grip.n ? to + 1 : to);
    stream_queue_move(core, queued(q, grip.n)->key, before ? before->key : 0);
  }
  grip.on = false;
  stream_release(q);
}

// ---- drawing it

static void progress(const StreamTrack *t, float x, float y, float w, float alpha, bool below, Color ink) {
  static Spring grown;
  float total = fmaxf(t->duration_ms / 1000.f, 1), now = song_at(), at = clampf(now / total, 0, 1);
  grown.to = scrubbing() || (on.wide && over((Rect){x, y - 14, w, 28}));
  grown.at = toward(grown.at, grown.to, 1 / 120.f, 16);
  if (fabsf(grown.at - grown.to) > .01f) on.moving = true;
  float thick = mix(5, 10, grown.at);
  char left[16], right[16];
  clock_text(left, now);
  clock_text(right, total);
  az_fill((Rect){x, y - thick / 2, w, thick}, thick / 2, fade(WHITE, .20f * alpha));
  az_clip((Rect){x, y - 10, fmaxf(w * at, .5f), 20});
  az_fill((Rect){x, y - thick / 2, w, thick}, thick / 2, fade(ink, alpha));
  az_unclip();
  float ty = below ? y + 23 : y + 4.5f, a = mix(.50f, .95f, grown.at) * alpha;
  az_text(below ? x : x - 14, ty, left, below ? numbers(type(12.5f, 520, a)) : at_right(numbers(type(12.5f, 520, a))));
  az_text(below ? x + w : x + w + 14, ty, right, below ? at_right(numbers(type(12.5f, 520, a))) : numbers(type(12.5f, 520, a)));
  if (alpha > .9f) az_hot((Rect){x, y - 18, w, 36}, H_SCRUB, 0, "Position");
}

static void controls(const StreamPlayer *p, float m, float y, float k, float gap, float alpha, Color ink) {
  bool playing = p->status == STREAM_PLAYING;
  button(playing ? AZ_PAUSE : AZ_PLAY, m, y, 46 * k, fade(WHITE, alpha), H_TOGGLE, playing ? "Pause" : "Play");
  button(AZ_PREV, m - gap, y, 32 * k, fade(WHITE, alpha), H_PREVIOUS, "Previous");
  button(AZ_NEXT, m + gap, y, 32 * k, fade(WHITE, alpha), H_NEXT, "Next");
  button(AZ_SHUFFLE, m - gap * 1.82f, y, 20 * k, fade(p->shuffle ? ink : WHITE, (p->shuffle ? 1 : .55f) * alpha), H_SHUFFLE, "Shuffle");
  button(AZ_REPEAT, m + gap * 1.82f, y, 20 * k, fade(p->repeat ? ink : WHITE, (p->repeat ? 1 : .55f) * alpha), H_REPEAT, "Repeat");
}

// The sleeve, and the record turning out of it. Comes up from the bar it was in.
static void things(const StreamTrack *t, Spot to, float out, float yaw, float floor) {
  float in = in_.at, q = clampf(in, 0, 1), s = on.wide ? 50 : 48;
  Spot from = {.x = (on.wide ? 20 : 14) + s / 2, .y = on.h - dock_height() + (on.wide ? 39 : 36), .size = s};
  float size = mix(from.size, to.size, in), x = mix(from.x, to.x, in) - on.w / 2, y = on.h / 2 - mix(from.y, to.y, in);
  int scene = az_scene_begin(on.w, on.h, room(on.wide ? 1500 : 1300)), first = next_body();
  int front = sleeve(t->art, (Pose){.at = {x, y, 60 * sinf(q * PI)}, .yaw = yaw * in}, size, mix(2, fmaxf(4, size * .014f), q), 1);
  if (first != front) first = front;
  Body b = *az_body_at(front);
  float slide = size * out * ease(in, .55f, 1.02f);
  if (slide > .5f) {
    int r = record(t->art, (Pose){.at = {b.x.w + b.x.x * slide - b.z.x * 6, b.y.w, b.z.w + b.x.z * slide - b.z.z * 6}, .yaw = yaw}, size * .965f, turn, 11);
    az_behind_body(r, front);
  }
  if (floor > 0) mirror_from(first, y - size / 2 - 2, size * .42f, .36f * q);
  az_scene_end();
  if (floor <= 0) az_shadow((Rect){on.w / 2 + x - size / 2 + 4, on.h / 2 - y - size / 2 + 16, size, size}, 6, 30, fade(BLACK, .42f * ease(in, .3f, 1)));
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1);
}

static void draw_phone(const StreamPlayer *p, float dt) {
  const StreamTrack *t = p->track;
  float in = in_.at, dark = ease(in, .04f, .80f), v = ease(in, .45f, 1), z = ease(side.at, 0, 1), m = on.w / 2, slide = 50 * (1 - v);
  Cover c = cover(t->art, 0);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  if (c.layer >= 0) az_wash((Rect){0, 0, on.w, on.h}, c.layer, c.color, (float)fmod(song_at() * .035, 2 * PI), fade(RGB(0xb0b0b0), dark * c.in), 0);
  az_gradient((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, .10f * dark), fade(BLACK, .62f * dark), 0, 1);
  Color ink = WHITE;

  float foot = on.h - fmaxf(on.foot, 14), low = foot - 262, big = fminf(on.w * .68f, low - on.top - 86);
  Spot large = {.x = 28 + big / 2, .y = on.top + 40 + (low - on.top - 74) / 2, .size = big}, small = {.x = 28 + 29, .y = on.top + 56, .size = 58};
  things(t, (Spot){.x = mix(large.x, small.x, z), .y = mix(large.y, small.y, z), .size = mix(large.size, small.size, z)}, mix(.40f, .24f, z), .12f, 0);
  if (v > .9f && z < .1f) az_hot((Rect){20, on.top + 24, on.w - 40, low - on.top - 60}, H_COVER, 0, "Album");

  float tx = mix(28, 118, z), ty = mix(low, on.top + 53, z) + slide;
  az_text(tx, ty, t->title, within(display(mix(25, 18, z), v), on.w - tx - 74));
  float wide = az_text(tx, ty + mix(27, 21, z), t->artist, within(type(mix(17.5f, 15, z), 480, .70f * v), on.w - tx - 74));
  if (v > .9f) az_hot((Rect){tx - 6, ty + 6, wide + 12, 30}, H_WHO, 0, t->artist);
  button(AZ_PLUS, on.w - 42, ty + 6, 22, fade(WHITE, .9f * v), H_ADD, "Add to playlist");

  Rect r = {28, on.top + 104, on.w - 56, low - on.top - 74};
  float a = v * ease(side.at, .35f, 1);
  if (last == PLAYER_LYRICS) draw_words(t, r, 26, a, dt);
  else draw_queue(r, a);

  progress(t, 28, low + 62 + slide, on.w - 56, v, true, ink);
  controls(p, m, low + 144 + slide, 1, (on.w - 84) / 3.64f, v, WHITE);
  float fy = foot - 26;
  button(AZ_LYRICS, 42, fy, 21, fade(WHITE, (mode == PLAYER_LYRICS ? 1 : .60f) * v), H_LYRICS, "Lyrics");
  button(AZ_QUEUE, on.w - 42, fy, 21, fade(WHITE, (mode == PLAYER_QUEUE ? 1 : .60f) * v), H_QUEUE, "Queue");
  if (p->context_title) az_text(m, fy + 5, p->context_title, within(in_middle(type(13, 520, .44f * v)), on.w - 150));
  az_fill((Rect){m - 18, on.top + 4, 36, 5}, 2.5f, fade(WHITE, .34f * v));
}

static void draw_window(const StreamPlayer *p, float dt) {
  const StreamTrack *t = p->track;
  float in = in_.at, dark = ease(in, .04f, .85f), v = ease(in, .45f, 1), z = ease(side.at, 0, 1), m = on.w / 2, slide = 40 * (1 - v);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  Color ink = ink_of(cover(t->art, 0).color);
  float size = fminf(fminf(on.h * .50f, (on.h - 252) / 1.3f), on.w * .34f), cy = 54 + size / 2 + (on.h - 760) * .03f;
  things(t, (Spot){.x = m - size * .22f - on.w * .19f * z, .y = cy, .size = size}, .47f, .12f, 1);
  if (v > .9f) az_hot((Rect){m - size - on.w * .19f * z, cy - size / 2, size * 1.8f, size}, H_COVER, 0, "Album");
  Rect r = {on.w * .575f, 64, on.w * .36f, on.h - 280};
  float a = v * ease(side.at, .35f, 1);
  if (last == PLAYER_LYRICS) draw_words(t, r, on.w > 1500 ? 34 : 28, a, dt);
  else draw_queue(r, a);

  float y = on.h - 158 + slide;
  az_text(m, y, t->title, within(in_middle(display(on.w > 1500 ? 36 : 29, v)), on.w * .7f));
  float wide = az_text(m, y + 28, t->artist, within(in_middle(type(17, 480, .62f * v)), on.w * .6f));
  if (v > .9f) az_hot((Rect){m - wide / 2 - 6, y + 10, wide + 12, 28}, H_WHO, 0, t->artist);
  float w = fminf(720, on.w - 240);
  progress(t, m - w / 2, y + 62, w, v, false, ink);
  float cy2 = y + 112;
  controls(p, m, cy2, .76f, 78, v, ink);
  button(AZ_PLUS, m - w / 2 + 8, cy2, 19, fade(WHITE, .7f * v), H_ADD, "Add to playlist");
  button(AZ_LYRICS, m + w / 2 - 52, cy2, 18, fade(mode == PLAYER_LYRICS ? ink : WHITE, (mode == PLAYER_LYRICS ? 1 : .7f) * v), H_LYRICS, "Lyrics");
  button(AZ_QUEUE, m + w / 2 - 8, cy2, 18, fade(mode == PLAYER_QUEUE ? ink : WHITE, (mode == PLAYER_QUEUE ? 1 : .7f) * v), H_QUEUE, "Queue");
  button(AZ_CLEAR, on.w - 34, 30, 15, fade(WHITE, .7f * v), H_CLOSE, "Close");
}

void player_draw(void) {
  static double before;
  float dt = clampf((float)(on.now - before), 0, 1 / 16.f);
  before = on.now;
  const StreamPlayer *p = stream_player(core);
  if (p && p->track) {
    az_hot((Rect){0, 0, on.w, on.h}, H_NONE, 0, NULL);
    if (on.wide) draw_window(p, dt);
    else draw_phone(p, dt);
  }
  stream_release(p);
}

// ---- moving it

bool player_step(float dt, bool held) {
  const StreamPlayer *p = stream_player(core);
  bool playing = p && p->status == STREAM_PLAYING && !p->waiting, any = p && p->track;
  stream_release(p);
  if (!any) in_.to = 0;
  bool moving = false;
  if (!(held && pulled)) moving |= az_spring(&in_, dt, in_.to > 0 ? .46f : .38f, in_.to > 0 ? .06f : 0);
  moving |= az_spring(&side, dt, .40f, 0);
  // 33 and a third a minute. It takes a moment to come up to speed, and to stop.
  static float speed;
  speed = toward(speed, playing ? 3.4907f : 0, dt, playing ? 3 : 5);
  if (speed < .01f && !playing) speed = 0;
  turn = fmodf(turn - speed * dt, 2 * PI);
  if (in_.at > .4f) {
    moving |= speed > 0;
    if (mode == PLAYER_LYRICS) moving |= scroll_step(&words, words_end, dt) && on.now - words_left < 3;
    const StreamQueue *q = stream_queue(core);
    if (mode == PLAYER_QUEUE) moving |= scroll_step(&queue_, fmaxf(0, queue_count(q) * QUEUED - on.h * .45f), dt);
    stream_release(q);
  }
  words.held = queue_.held = false;
  return moving || grip.on;
}

bool player_drag(float x0, float y0, float dy, float v) {
  bool list = on.wide ? x0 > on.w * .56f && y0 < on.h - 200 : y0 > on.top + 100 && y0 < on.h - 290;
  if (!pulled && mode == PLAYER_LYRICS && list) {
    words.held = true;
    words_left = on.now;
    scroll_drag(&words, dy, v, words_end, on.h);
    return false;
  }
  if (!pulled && mode == PLAYER_QUEUE && list && (queue_.at > 0 || dy < 0)) {
    queue_.held = true;
    const StreamQueue *q = stream_queue(core);
    scroll_drag(&queue_, dy, v, fmaxf(0, queue_count(q) * QUEUED - on.h * .45f), on.h);
    stream_release(q);
    return false;
  }
  if (on.wide) return false;                                  // nothing is pulled down in a window
  pulled = true;
  in_.at = clampf(in_.at - dy / (on.h * .62f), 0, 1);
  in_.speed = 0;
  return true;
}
void player_drop(float v) {
  if (!pulled) return;
  pulled = false;
  in_.speed = -v / (on.h * .62f);
  in_.to = in_.at > .80f && v < 500 ? 1 : v < -300 ? 1 : 0;
}
void player_wheel(AzWheel how, float dy) {
  if (mode == PLAYER_LYRICS) {
    words_left = on.now;
    scroll_wheel(&words, how, dy, words_end);
  }
  const StreamQueue *q = stream_queue(core);
  if (mode == PLAYER_QUEUE) scroll_wheel(&queue_, how, dy, fmaxf(0, queue_count(q) * QUEUED - on.h * .45f));
  stream_release(q);
}
