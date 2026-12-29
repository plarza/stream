// What plays, on the whole screen. On the iPhone in the colours of its cover; on the Mac alone on a black floor.
#include "app.h"

static AzSheet sheet;
#define in_ sheet.in             // 0 the bar, 1 the whole screen
static Spring side;         // side: 0 the cover, 1 the words or the queue
static PlayerMode mode, last = PLAYER_LYRICS;
static float turn;               // of the record
static const float TURN = .8727f;   // radians a second: eight turns a minute
static AzScroll words, queue_;
static Vec2 disc_at;               // the record, where it can be taken hold of, and how big it is
static float disc_size, disc_from;
static struct { bool on, moved; float angle; } grabbed;
static float taken;              // 1 while it is
static Spring comes, goes;       // how far the record is out of its sleeve: only while it plays. Of the song before, on its way back in
static float sheet_high(void) { return fmaxf(on.h - dock_height(), 1); }
static StreamId words_of;
static const StreamLyrics *measured;   // whose lines stand where they do
static AzCarry grip;
static int queue_keyed = -1;
static Spring pull;              // to the side, in widths: the next song comes in from the right
static bool pulls;
static StreamId shown, was_before, was_after;
static Spring beside;            // the words or the queue beside the page
static PlayerMode beside_has;
static int beside_from;          // how many pages were open under it when it came: those opened since are over it
static const float BESIDE = 340;

float player_in(void) { return in_.at; }
float player_over(void) { return az_still && !sheet.held ? 0 : clampf(in_.at, 0, 1); }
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
  sheet = (AzSheet){};
  side = pull = beside = comes = goes = (Spring){};
  shown = was_before = was_after = 0;
  pulls = false;
  mode = PLAYER_COVER;
  words_of = 0;
  stream_release(measured);
  measured = NULL;
  grip = (AzCarry){};
  grabbed = (typeof(grabbed)){};
}
void player_mode(PlayerMode m) {
  mode = m;
  side.to = m != PLAYER_COVER;
  if (m != PLAYER_COVER) last = m;
  if (m == PLAYER_QUEUE) az_scroll_reset(&queue_);
  queue_keyed = -1;
  words.by_hand = 0;
}

void player_choose(PlayerMode m) {
  if (!player_is_open()) player_open(m);
  else player_mode(mode == m ? PLAYER_COVER : m);
}

// ---- the words

enum { MOST_LINES = 1024 };
static float line_y[MOST_LINES + 1], words_end, words_view, measured_w, measured_size;
static int lines_n, laid;
// How high each line is, so many of them in a frame: all of a thousand in six kinds of writing would hold up five. True once all are.
static bool lay_out(const StreamLyrics *l, float w, float size, TextStyle look, float step) {
  if (measured != l || measured_w != w || measured_size != size) {
    stream_release(measured);                                 // held, so that no other can be where it was
    measured = stream_keep(l);
    measured_w = w;
    measured_size = size;
    laid = 0;
    line_y[0] = 0;
  }
  lines_n = l->line_count < MOST_LINES ? (int)l->line_count : MOST_LINES;
  for (int most = laid + 64; laid < lines_n && laid < most; laid++)
    line_y[laid + 1] = line_y[laid] + (*l->lines[laid].text ? az_paragraph(0, 0, w, l->lines[laid].text, look, step, false) : step) + size * .62f;
  if (laid < lines_n) on.moving = true;
  return laid == lines_n;
}

static int line_now(const StreamLyrics *l) {
  int64_t ms = (int64_t)((song_at() + .12f) * 1000);
  int at = -1;
  if (l->sync == STREAM_UNSYNCED) return -1;
  for (int i = 0; i < lines_n && l->lines[i].start_ms <= ms; i++) at = i;
  return at;
}

// How much of a line is sung, by its words' own times.
static float sung(const StreamLyricLine *l, int64_t next, int64_t ms) {
  float all = 0, done = 0;
  for (uint32_t i = 0; i < l->word_count; i++) all += strlen(l->words[i].text);
  for (uint32_t i = 0; i < l->word_count && all > 0; i++) {
    int64_t from = l->words[i].start_ms, to = i + 1 < l->word_count ? l->words[i + 1].start_ms : next > from ? next : from + 600;
    float n = strlen(l->words[i].text);
    if (ms >= to) done += n;
    else {
      if (ms >= from) done += n * clampf((float)(ms - from) / fmaxf(to - from, 1), 0, 1);
      break;
    }
  }
  return all > 0 ? done / all : 1;
}

static void draw_words(const StreamTrack *t, Rect r, float size, float alpha, float dt, bool arriving, bool playing) {
  const StreamLyrics *l = stream_lyrics(core, t);
  TextStyle look = display(size, 1);
  look.weight = 720;
  look.wide = 104;
  float step = size * 1.2f;
  bool ready = l && l->state == STREAM_LYRICS_FOUND && lay_out(l, r.w, size, look, step);
  if (alpha <= .001f || !ready) {
    if (l && l->state == STREAM_LYRICS_NONE && alpha > .001f) az_text(r.x + r.w / 2, r.y + r.h * .42f, "No lyrics", in_middle(type(17, 560, .45f * alpha)));
    stream_release(l);
    return;
  }
  if (words_of != t->id) {
    az_scroll_reset(&words);
    words.by_hand = -100;
    words_of = t->id;
    arriving = true;
  }
  int now = line_now(l);
  int64_t ms = (int64_t)((song_at() + .12f) * 1000);
  words_end = fmaxf(0, line_y[lines_n] + 40 - r.h * .55f);
  words_view = r.h;
  words.from = l->sync == STREAM_UNSYNCED ? 0 : -r.h * .26f;  // the first line may stand where one that is sung does
  if (az_scroll_held(&words) || az_scroll_moves(&words)) words.by_hand = on.now;   // four seconds from when it has come to rest
  bool follows = l->sync != STREAM_UNSYNCED && on.now - words.by_hand > 4;
  if (follows) {
    float to = clampf(line_y[now < 0 ? 0 : now] - r.h * .26f, -r.h * .26f, words_end);
    if (fabsf(to - words.at) > .3f) on.moving = true;
    words.at = arriving || fabsf(to - words.at) > r.h * 2 ? to : toward(words.at, to, dt, 7);   // it opens on the line that is sung
  }
  if (playing && l->sync != STREAM_UNSYNCED) {
    if (now >= 0 && l->lines[now].word_count) on.slow = true;
    else if (now + 1 < lines_n) az_wake_in(fmaxf(.01f, (l->lines[now + 1].start_ms - ms) / 1000.f));
  }
  static float glow[MOST_LINES];
  static double looked;
  arriving |= on.now - looked > .25;
  looked = on.now;
  az_clip_soft(r, words.at - words.from);
  for (int i = 0; i < lines_n; i++) {
    float top = r.y + size + line_y[i] - words.at, high = line_y[i + 1] - line_y[i];
    if (top + high < r.y || top - size > r.y + r.h) continue;
    glow[i] = arriving ? i == now : toward(glow[i], i == now, dt, 12);
    if (fabsf(glow[i] - (i == now)) > .01f) on.moving = true;
    float edge = ease(top, r.y - size * .2f, r.y + size * 1.8f) * (1 - ease(top, r.y + r.h - size * 2.4f, r.y + r.h));
    float a = l->sync == STREAM_UNSYNCED ? .92f : mixf(i < now ? .26f : .36f, 1, glow[i]);
    if (l->sync != STREAM_UNSYNCED && (az_under_mouse(H_LINE, i) || az_pressed(H_LINE, i) || az_chosen(H_LINE, i))) a = fmaxf(a, .72f);
    const char *text = *l->lines[i].text ? l->lines[i].text : "♪";
    look.color = fade(WHITE, a * edge * alpha);
    if (i == now && l->lines[i].word_count) az_paragraph_lit(r.x, top, r.w, text, look, step, sung(l->lines + i, i + 1 < lines_n ? l->lines[i + 1].start_ms : -1, ms));
    else az_paragraph(r.x, top, r.w, text, look, step, true);
    if (l->sync != STREAM_UNSYNCED && alpha > .9f) az_hot((Rect){r.x, top - size, r.w, high}, H_LINE, i, kept(text));
  }
  if (l->source && *l->source) {
    char from[96];
    snprintf(from, sizeof from, "Lyrics from %s", l->source);
    az_text(r.x, r.y + size + line_y[lines_n] + 12 - words.at, from, type(13, 450, .45f * alpha));
  }
  az_unclip();
  if (alpha > .9f) az_scroll_area(&words, (Rect){r.x, r.y, r.w + 22, r.h}, words_end);
  stream_release(l);
}

void player_line(int n) {
  const StreamPlayer *p = stream_player(core);
  const StreamLyrics *l = p && p->track ? stream_lyrics(core, p->track) : NULL;
  if (l && n < (int)l->line_count && l->lines[n].start_ms >= 0) stream_seek(core, (uint32_t)l->lines[n].start_ms);
  words.by_hand = 0;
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
static float queue_top, queue_view = 400;
static const float HEADED = 46;
static float queue_y(const StreamQueue *q, int i) {           // where a row begins, under the headings before it
  uint32_t a = q->up_next_count, b = q->context_count;
  return i * QUEUED + HEADED * ((a > 0) + (i >= (int)a && b) + (i >= (int)(a + b) && q->autoplay_count));
}
static int queue_at(const StreamQueue *q, float y) {
  int n = queue_count(q), i = (int)clampf(y / QUEUED, 0, n - 1);
  while (i > 0 && queue_y(q, i) > y) i--;
  return i;
}
static float queue_end(void) {
  const StreamQueue *q = stream_queue(core);
  int n = queue_count(q);
  float end = n ? fmaxf(0, queue_y(q, n - 1) + QUEUED + 60 - queue_view) : 0;
  stream_release(q);
  return end;
}

static void queue_head(Rect r, float y, const char *text, bool clears, float alpha) {
  float a = alpha * (1 - ease(y, r.y + r.h - 80, r.y + r.h - 20));
  az_text(r.x, y + 30, text, within(display(15.5f, a), r.w - (clears ? 70 : 0)));
  if (!clears) return;
  az_link(r.x + r.w, y + 30, "Clear", at_right(type(14, 600, .7f * a)), H_QUEUE_CLEAR, 0);
}

static uint64_t queued_key(int i) {
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, i) : NULL;
  uint64_t key = s ? s->key : 0;
  stream_release(q);
  return key;
}
static bool queue_step(float dt) {
  if (!grip.on) return false;
  const StreamQueue *q = stream_queue(core);
  int n = queue_count(q);
  stream_release(q);
  return az_carry_step(&grip, dt, n, queued_key, &queue_, queue_top, queue_top + queue_view);
}

static void draw_queue(Rect r, float alpha) {
  const StreamQueue *q = stream_queue(core);
  int n = queue_count(q);
  queue_top = r.y;
  queue_view = r.h;
  if (alpha <= .001f || !n) {
    if (!n && alpha > .001f) az_text(r.x, r.y + r.h * .4f, "Nothing after this", display(20, .4f * alpha));
    stream_release(q);
    return;
  }
  az_clip_soft((Rect){r.x - 18, r.y, r.w + 36, r.h}, queue_.at);
  int a_ = (int)q->up_next_count, b_ = (int)q->context_count;
  if (a_) queue_head(r, r.y - queue_.at, "Added by you", true, alpha);
  if (b_) {
    char from[256];
    snprintf(from, sizeof from, q->context_title && *q->context_title ? "From %s" : "Up next", q->context_title);
    queue_head(r, r.y + queue_y(q, a_) - HEADED - queue_.at, from, false, alpha);
  }
  if (q->autoplay_count) queue_head(r, r.y + queue_y(q, a_ + b_) - HEADED - queue_.at, "Autoplay", false, alpha);
  queue_step(0);
  for (int i = queue_at(q, fmaxf(0, queue_.at - QUEUED)); i < n; i++) {
    float mid = r.y + queue_y(q, i) + QUEUED / 2 - queue_.at;
    mid += az_carry_row(&grip, i);                            // the others make way for the one that is carried
    bool carried_ = az_carries(&grip, i);
    if (mid - QUEUED * 2 > r.y + r.h && !carried_) break;
    const StreamTrack *t = queued(q, i)->track;
    float edge = 1 - ease(mid, r.y + r.h - 70, r.y + r.h), a = alpha * edge;
    Rect row = {r.x - 16, mid - QUEUED / 2 + 1, r.w + 32, QUEUED - 2};
    bool lit = az_over(row) || i == queue_keyed;
    if (carried_) az_carry_plate(&grip, row, a);
    else az_ground(row, LINE_ROUND, H_JUMP, i, i == queue_keyed, a);
    float dx = swipe_draw(H_JUMP, i, row);
    line_cover(r.x + dx, mid, art_of_song(t), a);
    bool out = !on.wide || lit;                               // under a mouse only the row it is on offers anything
    line_words(r.x + dx + 58, mid, r.x + dx + r.w - (out ? 44 : 50), t->title, who(t), false, a);
    if (!out) {
      char long_[16];
      clock_text(long_, t->duration_ms / 1000.f);
      az_text(r.x + r.w, mid + 5, long_, at_right(numbers(type(13, 430, .40f * a))));
    } else {
      az_icon(AZ_CLEAR, r.x + r.w - 10, mid, 11 * (1 - .2f * az_sprung(H_TAKE_OUT, i)), fade(WHITE, .5f * a));
    }
    if (alpha < .9f) continue;
    az_hot((Rect){r.x - 8, row.y, r.w - 24, QUEUED}, H_JUMP, i, kept(t->title));   // rested on, it comes along
    az_hot((Rect){r.x + r.w - 32, row.y, 44, QUEUED}, H_TAKE_OUT, i, "Take out of the queue");
  }
  az_unclip();
  if (alpha > .9f) az_scroll_area(&queue_, (Rect){r.x - 24, r.y, r.w + (on.wide && in_.at < .5f ? 48 : 46), r.h}, queue_end());
  stream_release(q);
}

void queue_jump(int n) {
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, n) : NULL;
  if (s) stream_queue_jump(core, s->key);
  stream_release(q);
}
const StreamTrack *queue_track(int n) {                       // good while the queue is held
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, n) : NULL;
  stream_release(q);
  return s ? s->track : NULL;
}
uint64_t queue_key(int n) { return queued_key(n); }
void queue_take_out(int n) {
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *s = q ? queued(q, n) : NULL;
  if (s) stream_queue_remove(core, &s->key, 1);
  stream_release(q);
}
void queue_hand(const AzHand *h) {
  const StreamQueue *all = stream_queue(core);
  int count = queue_count(all);
  stream_release(all);
  az_carry_hand(&grip, h, h->on.n, count, queued_key(h->on.n), QUEUED, &queue_);
  if (!az_carry_done(&grip, h)) return;
  const StreamQueue *q = stream_queue(core);
  const StreamQueued *it = q ? queued(q, grip.n) : NULL, *before = q ? queued(q, grip.to > grip.n ? grip.to + 1 : grip.to) : NULL;
  if (it) stream_queue_move(core, it->key, before ? before->key : 0);
  stream_release(q);
}

// ---- drawing it

static void progress(const StreamTrack *t, float x, float y, float w, float alpha, bool below, Color ink) {
  static Spring grown;
  float total = fmaxf(t->duration_ms / 1000.f, 1), now = song_at(), at = clampf(now / total, 0, 1);
  grown.to = scrubbing() || az_pressed(H_SCRUB, 0) || (on.wide && az_over((Rect){x, y - 14, w, 28}));
  grown.at = toward(grown.at, grown.to, 1 / 120.f, 16);
  if (fabsf(grown.at - grown.to) > .01f) on.moving = true;
  float come, thick = mixf(5, 10, grown.at);
  int strip = strip_of(t, &come);
  char left[16], right[20];
  clock_text(left, now);
  *right = '-';
  clock_text(right + 1, total - now);
  if (strip >= 0) {                                           // the song itself, standing on its line; in the hand it stands up
    float high = below ? mixf(26, 52, grown.at) : mixf(22, 40, grown.at);
    az_wave((Rect){x, y - high / 2, w, high}, strip, at, come, 5, scrubbing() ? grown.at : 0, fade(ink, alpha), fade(WHITE, .26f * alpha));
  } else {
    az_fill((Rect){x, y - thick / 2, w, thick}, thick / 2, fade(WHITE, .20f * alpha));
    az_clip((Rect){x, y - 10, fmaxf(w * at, .5f), 20});
    az_fill((Rect){x, y - thick / 2, w, thick}, thick / 2, fade(ink, alpha));
    az_unclip();
  }
  float ty = below ? y + mixf(28, 38, grown.at) : y + 4.5f, a = mixf(.50f, .95f, grown.at) * alpha;
  az_text(below ? x : x - 14, ty, left, below ? numbers(type(12.5f, 520, a)) : at_right(numbers(type(12.5f, 520, a))));
  az_text(below ? x + w : x + w + 14, ty, right, below ? at_right(numbers(type(12.5f, 520, a))) : numbers(type(12.5f, 520, a)));
  if (alpha > .9f) az_hot((Rect){x, y - 22, w, 44}, H_SCRUB, 0, "Position");
}

static void controls(const StreamPlayer *p, float m, float y, float k, float gap, float alpha) {
  bool playing = p->status == STREAM_PLAYING;
  button(playing ? AZ_PAUSE : AZ_PLAY, m, y, 46 * k, fade(WHITE, alpha), H_TOGGLE, playing ? "Pause" : "Play");
  button(AZ_PREV, m - gap, y, 32 * k, fade(WHITE, alpha), H_PREVIOUS, "Previous");
  button(AZ_NEXT, m + gap, y, 32 * k, fade(WHITE, alpha), H_NEXT, "Next");
  button(AZ_SHUFFLE, m - gap * 1.82f, y, 20 * k, fade(WHITE, (p->shuffle ? 1 : .42f) * alpha), H_SHUFFLE, "Shuffle");
  button(AZ_REPEAT, m + gap * 1.82f, y, 20 * k, fade(WHITE, (p->repeat ? 1 : .42f) * alpha), H_REPEAT, "Repeat");
}

// Each name opens its own page.
void names(const StreamTrack *t, float x, float y, float w, TextStyle s) {
  bool middle = s.flags & TEXT_CENTER;
  s.flags = 0;
  if (!*who(t)) return;
  float wide = az_text_width(t->artist, s), alpha = s.color.a, high = on.wide ? 28 : 44, up = s.size * .35f + high / 2;
  if (t->artist_count < 2 || wide > w) {
    float from = middle ? x - fminf(wide, w) / 2 : x;
    if (wide <= w && t->artist_id) return (void)az_link(from, y, t->artist, s, H_WHO, 0);
    az_crawl(from, y, w, t->artist, s);
    Rect r = {from - 6, y - up, fminf(wide, w) + 12, high};
    if (az_over(r)) az_fill((Rect){from, y + 3.5f, fminf(wide, w), 1}, 0, fade(WHITE, .6f * alpha));
    if (alpha > .4f && t->artist_id) az_hot(r, H_WHO, 0, t->artist);
    return;
  }
  // The credit as it is written, with each name found in it.
  float at = middle ? x - wide / 2 : x;
  az_text(at, y, t->artist, s);
  for (uint32_t i = 0; i < t->artist_count; i++) {
    const char *in = strstr(t->artist, t->artists[i].name);
    if (!in) continue;
    float part[2];
    az_text_part(t->artist, (int)(in - t->artist), (int)(in - t->artist + strlen(t->artists[i].name)), s, part);
    float bx = part[0], nw = part[1] - part[0];
    Rect r = {at + bx - 2, y - up, nw + 4, high};
    if (az_over(r) || az_press(H_WHO_ELSE, (int)i) > 0) az_fill((Rect){at + bx, y + 3.5f, nw, 1}, 0, fade(WHITE, .6f * alpha));
    if (alpha > .5f) az_hot(r, H_WHO_ELSE, (int)i, t->artists[i].name);
  }
}

static void sounds_like(const StreamTrack *t, float x, float y, bool middle, float alpha) {   // "FLAC 24/96"
  if (!t->quality || !*t->quality) return;
  TextStyle s = type(11, 640, .72f * alpha);
  s.track = .4f;
  float w = az_text_width(t->quality, s) + 14;
  if (middle) x -= w / 2;
  az_stroke((Rect){x, y - 13, w, 19}, 6, 1, fade(WHITE, .28f * alpha));
  az_text(x + 7, y + .5f, t->quality, s);
}

// The sleeve, and the record turning out of it. Comes up from the bar it was in. Beside it, out of sight until it is pulled, the songs before and after.
static void things(const StreamPlayer *p, Spot to, float out, float yaw, float floor) {
  const StreamTrack *t = p->track;
  const char *art = art_of_song(t);
  float in = in_.at, q = clampf(in, 0, 1), s = on.wide ? 50 : 48, list = on.wide ? ease(side.at, 0, 1) : 0, apart = on.wide ? on.w * mixf(.8f, .5f, list) : on.w;
  float gone = fminf(fabsf(pull.at), 1);                      // with a list beside it, one goes into the dark before it is there
  Spot from = {.x = (on.wide ? 20 : 14) + s / 2, .y = on.h - dock_height() + (on.wide ? 39 : 36), .size = s};
  float size = mixf(from.size, to.size, in), x = mixf(from.x, to.x, in) - on.w / 2 + pull.at * apart * q, y = on.h / 2 - mixf(from.y, to.y, in);
  float slide = out * comes.at * ease(in, .55f, 1.02f) + .05f * taken;   // under the hand it comes out a little further
  Room r = room(mixf(1500, to.size * 3.4f, q));
  r.before = (Vec2){(x + size * .5f * slide) * q, y * q};     // in front of the jacket and its record, which turn as one thing does
  r.dark = floor > 0 ? (floor < 1 ? .4f : .8f) * q : .3f;
  int scene = az_scene_begin(on.w, on.h, r);
  float lean = on.wide && on.px >= 0 && in > .9f ? clampf(on.px / on.w - .5f, -.5f, .5f) * .18f : 0;
  static Spring near;                                         // under the mouse it comes a little nearer
  near.to = on.wide && az_under_mouse(H_COVER, 0);
  if (az_moves(&near, 1 / 120.f, AZ_FEEL_ROW)) az_more();
  int front = sleeve(art, (Pose){.at = {x, y, 60 * sinf(q * PI) + size * .04f * near.at - size * .10f * az_sprung(H_COVER, 0)}, .yaw = (yaw + lean) * in}, size, 1 - list * ease(gone, .1f, .9f));
  float cut_in;
  int strip = strip_of(t, &cut_in);
  int black = slide <= .002f ? -1 : record(front, &(Disc){t->album_id, art, *t->album ? t->album : t->title, who(t), 12, strip + 1}, slide, turn);
  int other_ = -1, its_black = -1;
  if (fabsf(pull.at) > .001f) {
    const StreamTrack *other = pull.at > 0 ? p->before : p->after;
    if (other) {
      const char *its = art_of_song(other);
      other_ = sleeve(its, (Pose){.at = {x - copysignf(apart, pull.at), y, 0}, .yaw = yaw}, size, 1 - list * ease(1 - gone, .1f, .9f));
      if (goes.at > .004f) its_black = record(other_, &(Disc){other->album_id, its, *other->album ? other->album : other->title, who(other), 12, 0}, out * goes.at, turn);
    }
  }
  if (floor > 0) {
    az_floor(front, black, y - size / 2 - .5f, size * .62f, .40f * q);
    if (other_ >= 0) az_floor(other_, its_black, y - size / 2 - .5f, size * .62f, .40f * q);
  }
  else if (fabsf(pull.at) < .999f) az_wall_shadow(front, slide, size * .20f, .80f * ease(in, .3f, 1) * (1 - ease(gone, 0, .5f)));
  az_scene_end();
  bool cut = list > 0 && gone > .001f;
  if (cut) az_clip((Rect){0, 0, on.w * mixf(1, .574f, list), on.h});
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1);
  if (cut) az_unclip();
  disc_size = slide > .1f && fabsf(pull.at) < .001f ? size * .957f * cosf(yaw) : 0;
  disc_at = (Vec2){on.w / 2 + x + size * slide * cosf(yaw), on.h / 2 - y};
  disc_from = on.w / 2 + x + size / 2 * cosf(yaw);
  if (p->after && in > .9f) cover_soon(art_of_song(p->after), size);
}

static bool colours(void) { return !az_still && preference_on(on.wide ? "visualizerMac" : "visualizer", !on.wide); }
static void draw_colours(const StreamPlayer *p, Cover c, float dark, Color how) {
  if (c.layer < 0) return;
  if (!colours()) return az_wash((Rect){0, 0, on.w, on.h}, c.layer, c.color, (float)fmod(song_at() * .035, 2 * PI), fade(how, dark * c.in), 0, NULL);
  const Heard *h = hear();
  float loud[5] = {};
  for (int i = 0; i < HEARD_BANDS; i++) loud[i / 12] += h->band[i] / 12;
  loud[4] = h->kick;
  az_wash((Rect){0, 0, on.w, on.h}, c.layer, c.color, fmodf(h->flow * .25f, 2 * PI), fade(how, dark * c.in), 0, loud);
  float left = 0;                                             // what was sounded last goes out to the end
  for (int k = 0; k < AZ_VOICES; k++)
    for (int i = 0; i < AZ_AGO; i++) left = fmaxf(left, h->voice[k][i]);
  if (p->status == STREAM_PLAYING || left > .01f) on.slow = true;
}

static void feet(float x0, float x1, float y, float size, float v) {   // the row under the controls
  float step = (x1 - x0) / 4;
  button(AZ_LYRICS, x0, y, size, fade(WHITE, (mode == PLAYER_LYRICS ? 1 : .42f) * v), H_LYRICS, "Lyrics");
  button(AZ_WAVE, x0 + step, y, size, fade(WHITE, (colours() ? 1 : .42f) * v), H_COLOURS, "Moving colours");
  button(AZ_AIRPLAY, x0 + step * 2, y, size, fade(WHITE, .60f * v), H_ROUTE, "Play on");
  button(AZ_MORE, x0 + step * 3, y, size, fade(WHITE, .60f * v), H_PLAYER_MORE, "More");
  button(AZ_QUEUE, x1, y, size, fade(WHITE, (mode == PLAYER_QUEUE ? 1 : .42f) * v), H_QUEUE, "Queue");
}

// A sheet that comes up out of the bar. Its sleeve isn't on it: that flies there from the bar by itself.
static void draw_phone(const StreamPlayer *p, float dt) {
  const StreamTrack *t = p->track;
  float in = in_.at, top = az_sheet_top(&sheet, sheet_high()), dark = ease(in, 0, .14f), v = ease(in, .08f, .55f), z = ease(side.at, 0, 1), m = on.w / 2;
  Cover c = cover(art_of_song(t), 0);
  float foot = on.h - fmaxf(on.foot, 14), low = foot - 276, big = fminf(on.w * .65f, low - on.top - 86);
  Spot large = {.x = 28 + big / 2, .y = on.top + 40 + (low - on.top - 74) / 2, .size = big}, small = {.x = 28 + 29, .y = on.top + 56, .size = 58};

  az_shadow((Rect){0, top, on.w, on.h}, 40, 30, fade(BLACK, .5f * dark));
  int card = az_card_begin();
  AzMark before = az_mark();
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  // The lighter the cover the darker its colours are laid, for the words on them.
  float bright = .2126f * c.color.r + .7152f * c.color.g + .0722f * c.color.b, tone = .69f - .36f * ease(bright, .30f, .95f);
  static AzChanging cover_;                                     // one song's colours run into the next one's
  float changed = az_changes(&cover_, art_of_song(t));
  if (changed < 1) {
    Cover old = cover(cover_.was, 0);
    if (old.layer >= 0) draw_colours(p, old, dark, (Color){tone, tone, tone, 1});
  }
  draw_colours(p, c, dark * changed, (Color){tone, tone, tone, 1});
  az_gradient((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, .10f * dark), fade(BLACK, .62f * dark), 0, 1);
  if (colours()) {                                            // and the music itself, between the sleeve and its name
    const Heard *h = hear();
    az_radiate((Rect){0, low - 142, on.w, 168}, h->voice[0], h->since, c.layer, c.color, 84, 44, 0, 168, 0, .9f * v * c.in * (1 - ease(side.at, 0, .35f)));
  }
  if (v > .9f && z < .1f) az_hot((Rect){20, on.top + 24, on.w - 40, low - on.top - 60}, H_COVER, 0, "Album");
  if (v > .9f && z > .9f) az_hot((Rect){20, on.top + 19, 86, 74}, H_SLEEVE, 0, "Cover");

  // Its name stands under the sleeve or beside it, and goes from one to the other without crossing anything.
  static AzTurning name;
  float k = az_turns(&name, t->id, t->title, who(t));
  for (int at = 0; at < 2; at++) {
    float w = v * (at ? ease(side.at, .55f, 1) : 1 - ease(side.at, 0, .35f));
    if (w < .004f) continue;
    float tx = at ? 118 : 28, ty = at ? on.top + 53 : low, tw = on.w - tx - 74, by = at ? 21 : 27, small_ = at ? 15 : 17.5f;
    if (k < 1) {
      float gone = 1 - ease(k, 0, .5f), x = tx - 14 * (1 - gone);
      az_text(x, ty, name.was[0], within(display(at ? 18 : 25, w * gone), tw));
      az_text(x, ty + by, name.was[1], within(type(small_, 480, .70f * w * gone), tw));
    }
    float come = ease(k, .3f, 1), x = tx + 14 * (1 - come);
    az_crawl(x, ty, tw, t->title, display(at ? 18 : 25, w * come));
    names(t, x, ty + by, tw, type(small_, 480, .70f * w * come));
    if (!at) sounds_like(t, x, ty + 49, false, w * come);
    button(AZ_PLUS, on.w - 42, ty + 6, 22, fade(WHITE, .9f * w), H_ADD, "Add to playlist");
  }

  Rect r = {28, on.top + 104, on.w - 56, low - on.top - 60};
  // The words and the queue take each other's place in a breath.
  static PlayerMode to, from;
  static double since = -9;
  if (to != last) from = to, to = last, since = side.at < .3f ? -9 : on.now;
  float past = (float)(on.now - since);
  PlayerMode showing = past < .10f ? from : to;
  float there = past < .10f ? 1 - past / .10f : clampf((past - .10f) / .16f, 0, 1);
  if (there < 1) on.moving = true;
  float a = v * ease(side.at, .45f, 1) * ease(there, 0, 1);
  r.y += 10 * (1 - there);
  bool playing = p->status == STREAM_PLAYING;
  if (showing == PLAYER_LYRICS) draw_words(t, r, 26, a, dt, side.at < .5f, playing);
  else draw_queue(r, a);

  progress(t, 28, low + 80, on.w - 56, v, true, WHITE);
  controls(p, m, low + 158, 1, (on.w - 84) / 3.64f, v);
  feet(42, on.w - 42, foot - 26, 21, v);
  if (in_.to <= 0) az_unmark(before);
  // Only its upper corners are seen: it goes on below the screen.
  float round = 46 * clampf(top / 24, 0, 1);
  if (fabsf(top) < .25f) az_card_keep(card);
  else az_card_end(card, (Rect){0, top, on.w, on.h + 64}, round, 1, (Vec2){0, top});
  if (round > .5f) az_stroke((Rect){0, top, on.w, on.h + 64}, round, .75f, fade(WHITE, .20f * dark * clampf(top / 24, 0, 1)));

  // By itself the sleeve stands in the middle, and all but faces you. As its record comes out it makes room for it, and turns.
  float c_ = comes.at, alone = fminf(on.w * .74f, low - on.top - 74);
  large.x = mixf(m, large.x, c_), large.size = mixf(alone, large.size, c_);
  things(p, (Spot){.x = mixf(large.x, small.x, z), .y = mixf(large.y, small.y, z), .size = mixf(large.size, small.size, z)}, mixf(.40f, .24f, z), mixf(-.14f, -.44f, mixf(c_, 1, z)), 0);
  if (v > .9f && z < .1f && disc_size > 0) az_hot((Rect){disc_from, disc_at.y - disc_size / 2, disc_at.x + disc_size / 2 - disc_from, disc_size}, H_DISC, 0, "Record");
}

static void draw_window(const StreamPlayer *p, float dt) {
  const StreamTrack *t = p->track;
  float in = in_.at, dark = ease(in, .04f, .85f), v = ease(in, .45f, 1), z = ease(side.at, 0, 1), m = on.w / 2, slide = 40 * (1 - v);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  Cover c = cover(art_of_song(t), 0);
  bool lit = colours();
  float size = fminf(fminf(on.h * .58f, (on.h - 252) / 1.3f), on.w * .34f), cy = 54 + size / 2 + (on.h - 760) * .03f, floor = cy + size * .47f, mid = m - on.w * .205f * z;
  if (lit) {                                                  // a stage: light behind the record, a floor that gives it back, and the music going out over it
    const Heard *h = hear();
    draw_colours(p, c, dark, RGB(0xa8a8a8));
    float high = fmaxf(c.color.r, fmaxf(c.color.g, c.color.b)), k = .80f / fmaxf(high, .2f), wide = size * (1.9f + .25f * h->energy);
    Color light = {fminf(c.color.r * k, 1), fminf(c.color.g * k, 1), fminf(c.color.b * k, 1), (.20f + .16f * h->energy + .08f * h->kick) * dark * c.in};
    az_gradient((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, .62f * dark), fade(BLACK, .10f * dark), 0, 1);
    az_shadow((Rect){mid - wide / 2, cy - wide * .38f, wide, wide * .76f}, wide * .38f, size * .75f, light);
    az_gradient((Rect){0, floor, on.w, on.h - floor}, 0, fade(BLACK, 0), fade(BLACK, .96f * dark), 0, 1);   // the wall goes over into the floor without a line, as in a studio
    az_radiate((Rect){0, 0, on.w, on.h}, h->voice[0], h->since, c.layer, c.color, floor - size * .36f, size * .40f, size * .16f, floor, .40f, dark * c.in * ease(in, .5f, 1));
  }
  things(p, (Spot){.x = m - size * .22f * comes.at - on.w * .205f * z, .y = cy, .size = size}, .48f, mixf(-.16f, -.50f, comes.at), lit ? .45f : 1);
  if (v > .9f) az_hot((Rect){m - size * (.5f + .22f * comes.at) - on.w * .205f * z, cy - size / 2, size * (1 + .45f * comes.at), size}, H_COVER, 0, "Album");
  if (v > .9f && disc_size > 0) az_hot((Rect){disc_from, disc_at.y - disc_size / 2, disc_at.x + disc_size / 2 - disc_from, disc_size}, H_DISC, 0, "Record");
  Rect r = {on.w * .575f, 64, on.w * .36f, on.h - 204};
  float a = v * ease(side.at, .55f, 1);
  if (last == PLAYER_LYRICS) draw_words(t, r, on.w > 1500 ? 34 : 28, a, dt, side.at < .5f, p->status == STREAM_PLAYING);
  else draw_queue(r, a);

  float y = on.h - 158 + slide, under = m - on.w * .205f * z;   // its name goes with it
  az_crawl(under, y, on.w * mixf(.7f, .46f, z), t->title, in_middle(display(on.w > 1500 ? 36 : 29, v)));
  names(t, under, y + 28, on.w * mixf(.6f, .44f, z), in_middle(type(17, 480, .62f * v)));
  float w = fminf(720, on.w - 240);
  progress(t, m - w / 2, y + 62, w, v, false, WHITE);
  float cy2 = y + 112;
  controls(p, m, cy2, .76f, 78, v);
  sounds_like(t, m - w / 2 + 34, cy2 + 5, false, v);
  button(AZ_PLUS, m - w / 2 + 8, cy2, 19, fade(WHITE, .7f * v), H_ADD, "Add to playlist");
  feet(on.w - 218, on.w - 38, cy2, 18, v);
  button(AZ_CLEAR, on.w - 34, 30, 15, fade(WHITE, .7f * v), H_CLOSE, "Close");
}

// ---- beside the page, in a window with the room for it

float beside_width(void) { return BESIDE * clampf(beside.at, 0, 1); }
bool beside_open(void) { return beside.to > 0; }
int beside_over(void) { return beside_from; }
PlayerMode beside_mode(void) { return beside_has; }
void beside_close(void) { beside.to = 0; }
void beside_choose(PlayerMode m) {
  if (player_is_open() || !on.wide || on.w < 960) return player_choose(m);
  const StreamPlayer *p = stream_player(core);
  bool any = p && p->track;
  stream_release(p);
  if (!any) return;
  if (beside.to > 0 && beside_has == m) return beside_close();
  if (beside.to <= 0) beside_from = search_on() + pages_staying();
  beside_has = m;
  beside.to = 1;
  if (m == PLAYER_QUEUE) az_scroll_reset(&queue_);
  words.by_hand = 0;
}
bool beside_step(float dt) {
  if (on.w < 960) beside.to = 0;
  if (beside_from > search_on() + pages_staying()) beside_from = search_on() + pages_staying();
  return az_moves(&beside, dt, AZ_FEEL_SHEET);
}
void beside_draw(void) {
  static double before;
  float dt = clampf((float)(on.now - before), 0, 1 / 16.f), at = beside.at;
  before = on.now;
  const StreamPlayer *p = at > .002f ? stream_player(core) : NULL;
  if (!p || !p->track) return stream_release(p);
  float x = on.w - BESIDE * at, foot = on.h - dock_height();
  Rect box = {x, 0, BESIDE, foot};
  az_fill(box, 0, RGB(0x0c0c0d));
  az_fill((Rect){x, 0, .5f, foot}, 0, fade(WHITE, .14f));
  az_hot(box, H_NONE, 0, "");                                 // its own ground
  az_text(x + 24, 33, beside_has == PLAYER_LYRICS ? "Lyrics" : "Queue", display(17, 1));
  button(AZ_CLEAR, x + BESIDE - 30, 27, 12, fade(WHITE, .7f), H_BESIDE_AWAY, "Close");
  Rect r = {x + 24, 58, BESIDE - 48, foot - 58};
  if (beside_has == PLAYER_LYRICS) draw_words(p->track, r, 23, 1, dt, at < .1f, p->status == STREAM_PLAYING);
  else draw_queue(r, 1);
  stream_release(p);
}

void player_draw(void) {
  static double before;
  float dt = clampf((float)(on.now - before), 0, 1 / 16.f);
  before = on.now;
  const StreamPlayer *p = stream_player(core);
  if (p && p->track) {
    AzMark before = az_mark();                                // on its way back what is under it is touched again
    if (in_.to > 0) az_cover(false);
    float in = in_.at;
    bool still = az_still && in < .998f && !sheet.held;
    if (still && in < .5f) az_scene_skip(), az_fades(on.w, on.h, in);
    else {
      if (still) in_.at = 1;
      if (on.wide) draw_window(p, dt);
      else draw_phone(p, dt);
      if (still) in_.at = in, az_fades(on.w, on.h, in);
    }
    if (in_.to <= 0) az_unmark(before);
  }
  stream_release(p);
}

// ---- moving it

bool player_step(float dt) {
  const StreamPlayer *p = stream_player(core);
  bool p_plays = p && p->status == STREAM_PLAYING, playing = p_plays && !p->waiting, any = p && p->track;
  StreamId id = any ? p->track->id : 0, before = p && p->before ? p->before->id : 0, after = p && p->after ? p->after->id : 0;
  stream_release(p);
  if (id != shown) {                                          // it came from where it stood: the right for the next, the left for the one before
    if (shown && id && (in_.at > .5f || (!on.wide && in_.at < .02f))) pull.at += id == was_before && id != was_after ? -1 : id == was_after || in_.at > .5f ? 1 : 0;   // one picked out of a list comes from nowhere
    if (az_still && !pulls) pull.at = 0;
    if (fabsf(pull.at) > 1.2f) pull.at = copysignf(1.2f, pull.at);
    if (fabsf(pull.at) > .01f) goes = (Spring){comes.at, 0, comes.speed}, comes = (Spring){};   // the record of the one before goes back into its sleeve as that leaves
    shown = id;
  }
  was_before = before;
  was_after = after;
  if (!any) in_.to = 0;
  bool moving = false;
  moving |= az_sheet_step(&sheet, dt);
  // It comes out once it plays and its sleeve is there, and goes back in as it stops.
  bool sounds = p_plays || grabbed.on || scrubbing();
  comes.to = sounds && fabsf(pull.at) < .25f;
  if (in_.at < .02f) comes = (Spring){comes.to, comes.to, 0};
  if (comes.to || !sounds) moving |= az_moves(&comes, dt, comes.to ? AZ_FEEL_COMES_OUT : AZ_FEEL_MOVE) && in_.at > .02f;
  moving |= az_moves(&goes, dt, AZ_FEEL_SHEET);
  moving |= az_moves(&side, dt, AZ_FEEL_SHEET);
  moving |= queue_step(dt);
  if (!pulls) moving |= az_moves(&pull, dt, AZ_FEEL_SHEET);
  // Eight turns a minute: a quarter of a real one's 33, which is restless to look at. It takes a moment to come up to speed, and to stop.
  static float speed;
  if (grabbed.on) speed = 0;
  float to = grabbed.on;
  if (fabsf(taken - to) > .004f) taken = toward(taken, to, dt, 18), moving = true;
  else taken = to;
  speed = toward(speed, playing && !grabbed.on && !az_still ? TURN : 0, dt, playing ? 3 : 5);
  if (speed < .004f && !playing) speed = 0;
  turn = fmodf(turn - speed * dt, 2 * PI);
  if (in_.at > .4f) on.slow |= speed > 0;
  return moving;
}

// The record in the hand: turned as fast as it turns by itself, the song goes as fast as it goes by itself, on or back, and sounds so. Let go, it plays from there.
bool disc_touch(AzPhase phase, float x, float y) {
  float angle = atan2f(y - disc_at.y, x - disc_at.x);
  if (phase == AZ_TOUCH) {
    grabbed = (typeof(grabbed)){.on = true, .angle = angle};
    scrub_turn(phase, 0);
    return true;
  }
  if (!grabbed.on) return false;
  float by = angle - grabbed.angle;
  if (by > PI) by -= 2 * PI;
  if (by < -PI) by += 2 * PI;
  if (hypotf(x - disc_at.x, y - disc_at.y) < 12) by = 0;      // at the hole there is no telling
  if (!grabbed.moved && fabsf(by) < .02f && phase == AZ_MOVE) return true;
  grabbed.angle = angle;
  if (phase == AZ_MOVE) grabbed.moved = true;
  turn = fmodf(turn - by, 2 * PI);
  if (grabbed.moved) scrub_turn(phase, by / TURN);
  bool was = grabbed.moved;
  if (phase >= AZ_UP) grabbed = (typeof(grabbed)){};
  return was;
}

AzScroll *player_scroll(void) { return mode == PLAYER_QUEUE ? &queue_ : &words; }
bool player_key(int key) {
  if (mode != PLAYER_QUEUE) return false;
  const StreamQueue *q = stream_queue(core);
  int n = queue_count(q);
  bool its = n > 0 && (key == 'd' || key == 'u' || (queue_keyed >= 0 && queue_keyed < n && (key == '\n' || key == 127)));
  if (its && (key == 'd' || key == 'u')) {
    queue_keyed = (int)clampf(queue_keyed + (key == 'd' ? 1 : -1), 0, n - 1);
    float y = queue_y(q, queue_keyed);
    az_scroll_show(&queue_, y - HEADED, y + QUEUED * 2);
    az_mouse_away();
  }
  stream_release(q);
  if (its && key == '\n') queue_jump(queue_keyed), queue_keyed = -1;
  if (its && key == 127) {
    queue_take_out(queue_keyed);
    if (queue_keyed >= n - 1) queue_keyed = n - 2;
  }
  return its;
}
// The sheet comes up out of the bar with the finger, and goes down with it.
void player_hand(const AzHand *h) {
  if (h->phase == AZ_TOUCH && !player_is_open()) player_open(PLAYER_COVER);
  if (h->phase != AZ_TOUCH || player_is_open()) az_sheet_hand(&sheet, h, sheet_high());
}

// Pulled to the side it moves with the finger, and goes on to the song it was thrown at.
float player_pulled(void) { return pull.at; }
void player_pull(AzPhase phase, float dx, float v) {
  const StreamPlayer *p = stream_player(core);
  bool end = !p || (pull.at + dx > 0 ? !p->before : !p->after);
  if (phase == AZ_MOVE) {
    pulls = true;
    pull.at = clampf(pull.at + dx / (in_.at > .5f ? on.w : on.w - 118) * (end ? .3f : 1), -1, 1);   // on the bar it has less far to go
    pull.speed = 0;
  } else {
    pulls = false;
    pull.speed = v / on.w;
    float rest = az_rest(pull.at, pull.speed);                // where it was thrown
    if (phase == AZ_UP && rest < -.5f && p && p->after) stream_next(core), az_felt(AZ_TICK);
    else if (phase == AZ_UP && rest > .5f && p && p->before) stream_back(core), az_felt(AZ_TICK);
  }
  stream_release(p);
}
