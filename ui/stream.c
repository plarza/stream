#include "stream.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define PI 3.14159265f
#define PINK RGB(0xff2d55)
#define GROUND RGB(0x0c0c0e)
void (*st_ask)(int, const char *, int, float); void (*st_picture)(const char *, int, int);
static TextStyle T(float size, float weight, Color c) { return (TextStyle){.size = size, .weight = weight, .color = c}; }
static float cl(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float mix(float a, float b, float t) { return a + (b - a) * t; }
static float ease(float v, float a, float b) { v = cl((v - a) / (b - a), 0, 1); return v * v * (3 - 2 * v); }
static uint64_t hash(const char *s) { uint64_t h = 1469598103934665603ull; for (; *s; s++) h = (h ^ (uint8_t)*s) * 1099511628211ull; return h ? h : 1; }

// ---- what it was told, kept in one block each
typedef struct { char *words; size_t n, cap; } Words;
static const char *keep(Words *w, const char *s) { if (!s) s = ""; size_t l = strlen(s) + 1; if (w->n + l > w->cap) return ""; char *at = w->words + w->n; memcpy(at, s, l); w->n += l; return at; }
static void room_for(Words *w, size_t n) { if (w->cap < n) { free(w->words); w->words = malloc(n); w->cap = n; } w->n = 0; }
typedef struct { StItem *v; int n; Words w; } Items;
static void take(Items *to, const StItem *v, int n) {
  // The new ones may come out of the old: they are copied first.
  size_t need = 1; for (int i = 0; i < n; i++) { const char *s[] = {v[i].id, v[i].title, v[i].by, v[i].art, v[i].behind[0], v[i].behind[1], v[i].behind[2]}; for (int k = 0; k < 7; k++) need += (s[k] ? strlen(s[k]) : 0) + 1; }
  Items new = {malloc(sizeof(StItem) * (n + 1)), n, {}}; room_for(&new.w, need);
  for (int i = 0; i < n; i++) new.v[i] = (StItem){keep(&new.w, v[i].id), keep(&new.w, v[i].title), keep(&new.w, v[i].by), keep(&new.w, v[i].art), {keep(&new.w, v[i].behind[0]), keep(&new.w, v[i].behind[1]), keep(&new.w, v[i].behind[2])}, v[i].kind};
  free(to->v); free(to->w.words); *to = new;
}
typedef struct { StSong *v; int from, n; Words w; } Songs;
static void take_songs(Songs *to, int from, const StSong *v, int n) {
  size_t need = 1; for (int i = 0; i < n; i++) { const char *s[] = {v[i].key, v[i].id, v[i].title, v[i].by, v[i].art}; for (int k = 0; k < 5; k++) need += (s[k] ? strlen(s[k]) : 0) + 1; }
  Songs new = {malloc(sizeof(StSong) * (n + 1)), from, n, {}}; room_for(&new.w, need); for (int i = 0; i < n; i++) { new.v[i] = v[i]; new.v[i].key = keep(&new.w, v[i].key); new.v[i].id = keep(&new.w, v[i].id); new.v[i].title = keep(&new.w, v[i].title); new.v[i].by = keep(&new.w, v[i].by); new.v[i].art = keep(&new.w, v[i].art); }
  free(to->v); free(to->w.words); *to = new;
}

// ---- covers: asked for when first drawn, kept while there is room, the longest unseen going first
enum { BIG = 20, SMALL = AZ_THUMBS };
typedef struct { uint64_t key; int state; uint32_t seen; double born; Color color; } Slot;   // state 0 empty, 1 asked, 2 here, 3 there is none
static Slot slots[2][SMALL]; static uint32_t frame_no; static double now_; static bool fading;
static Slot *slot_of(int layer) { return layer >= AZ_SMALL ? &slots[1][layer - AZ_SMALL] : &slots[0][layer]; }
static Slot *find_slot(const char *art, bool big, int *layer) {
  if (!art || !*art) return NULL; uint64_t k = hash(art); Slot *s = slots[!big]; int n = big ? BIG : SMALL, old = -1;
  for (int i = 0; i < n; i++) if (s[i].key == k) { s[i].seen = frame_no; *layer = i + (big ? 0 : AZ_SMALL); return s + i; }
  for (int i = 0; i < n; i++) if (s[i].state != 1 && s[i].seen + 1 < frame_no && (old < 0 || s[i].seen < s[old].seen)) old = i;
  if (old < 0) return NULL; s[old] = (Slot){.key = k, .state = 1, .seen = frame_no}; *layer = old + (big ? 0 : AZ_SMALL); if (st_picture) st_picture(art, *layer, big ? AZ_COVER : AZ_THUMB); return s + old;
}
static int cover(const char *art, bool big, Color *c, float *in) {   // the layer to draw it from, or -1
  int l = -1, m = -1; Slot *a = find_slot(art, false, &l), *b = big ? find_slot(art, true, &m) : NULL; if (c) *c = RGB(0x26262a); if (in) *in = 1; Slot *s = b && b->state == 2 ? b : a && a->state == 2 ? a : NULL; if (!s) return -1;
  if (c) *c = s->color; if (in) { *in = s == b && a && a->state == 2 ? 1 : cl((float)(now_ - s->born) / .25f, 0, 1); if (*in < 1) fading = true; } return s == b ? m : l;
}
void st_pictured(int layer, const char *art, const Color *c) { Slot *s = slot_of(layer); if (s->key != hash(art)) return; s->state = c ? 2 : 3; s->born = now_; if (c) s->color = *c; }
static void picture(Rect r, float radius, const char *art, float a, AzIcon none) {
  float in; int l = cover(art, r.w * 3 > 400, NULL, &in); if (l < 0 || in < 1) { az_fill(r, radius, (Color){.15f, .15f, .165f, a}); if (l < 0) az_icon(none, r.x + r.w / 2, r.y + r.h / 2, r.w * .4f, fade(WHITE, .25f * a)); } if (l >= 0) az_image(r, radius, l, a * in);
}

// ---- the real things
static Light evening(float distance) { return (Light){.light = {-.45f, .75f, .75f}, .softness = .22f, .sun = {1, .86f, .70f, 1.3f}, .room = 1.1f, .turn = .30f, .exposure = 1, .distance = distance}; }
static Body *sleeve(const char *art, bool big, Vec3 at, float yaw, float pitch, float roll, float size, float thick, int flags) {
  Color c; float in; int l = cover(art, big, &c, &in); Body *b = az_body(SLEEVE, (Pose){at, yaw, pitch, roll}, (Vec3){size / 2, size / 2, thick / 2}, fminf(thick * .4f, 1.6f), (Color){1, 1, 1, 1}, .42f);
  b->col.r = b->col.g = b->col.b = in; b->id[1] = l < 0 ? 0 : (uint32_t)l; b->side = (Color){c.r * c.r, c.g * c.g, c.b * c.b, 1}; b->id[3] = flags | (l < 0 ? PLAINLY : 0); return b;
}
// A playlist is a stack of albums: what was added last looks out behind it. Gives the front one; the whole fits in `size`.
static Body *thing(const StItem *it, bool big, Vec3 at, float yaw, float pitch, float size, float thick, int flags) {
  if (it->kind != ST_PLAYLIST) return sleeve(it->art, big, at, yaw, pitch, 0, size, thick, flags);
  float s = size * .84f, step = size * .072f; at.y -= (size - s) / 2; Body *b = sleeve(it->art, big, at, yaw, pitch, 0, s, thick, flags); Vec4 X = b->x, Y = b->y, Z = b->z;
  for (int i = 1; i < 4; i++) { const char *art = *it->behind[i - 1] ? it->behind[i - 1] : it->art; float k = 1 - .055f * i, up = step * i + s * (1 - k) / 2, back = -(thick + 2.5f) * i, over = (i & 1 ? 1 : -1) * s * .012f; sleeve(art, false, (Vec3){at.x + X.x * over + Y.x * up + Z.x * back, at.y + X.y * over + Y.y * up + Z.y * back, at.z + X.z * over + Y.z * up + Z.z * back}, yaw, pitch, (i & 1 ? -.022f : .018f), s * k, thick, flags); }
  return b;
}
static void reflection(const StItem *it, Vec3 at, float yaw, float pitch, float size, float thick, float reach) {
  float s = it->kind == ST_PLAYLIST ? size * .84f : size, foot = at.y - size / 2; Body *b = sleeve(it->art, false, (Vec3){at.x, foot - s / 2 - 2, at.z - 3}, yaw, -pitch, 0, s, thick, REFLECTION); b->y.x = -b->y.x; b->y.y = -b->y.y; b->y.z = -b->y.z; b->gaps[0] = reach;
}
static char label_of[2][64]; static int label_n;
static void label(int slot, const char *title, const char *by, const char *art) {   // the paper in the middle of a record
  char key[64]; snprintf(key, sizeof key, "%.40s|%.20s", title, by); Color c; cover(art, false, &c, NULL); if (!strcmp(key, label_of[slot]) || !az_print_begin(slot, hash(key) + (uint64_t)(c.r * 255) + (uint64_t)(c.g * 65280))) return; (void)label_n;
  if (c.r + c.g + c.b < .6f) c = (Color){.62f, .56f, .44f, 1}; Color ink = c.r * .21f + c.g * .72f + c.b * .07f > .45f ? RGB(0x161412) : RGB(0xfaf6ee); Rect r = {0, 0, 1024, 1024}; az_fill(r, 0, c); az_stroke((Rect){27, 27, 970, 970}, 485, 5, fade(ink, .55f));
  TextStyle t = T(74, 800, ink); t.flags = TEXT_CENTER; t.max = 690; az_text(512, 280, title, t); t = T(50, 500, fade(ink, .85f)); t.flags = TEXT_CENTER; t.max = 720; az_text(512, 355, by, t); t = T(44, 700, ink); t.flags = TEXT_CENTER; az_text(216, 527, "SIDE A", t); az_text(808, 527, "33 RPM", t); az_print_end();
}
static void record(int slot, Vec3 at, float yaw, float roll, float size, int songs) {
  Body *b = az_body(RECORD, (Pose){at, yaw, 0, roll}, (Vec3){size / 2, size / 2, .9f}, .7f, RGB(0x09090a), .3f); b->uv = (Vec4){0, 0, .5f, .5f}; b->id[2] = slot; int n = songs / 2; if (n > 8) n = 8; for (int i = 0; i < n - 1; i++) b->gaps[i] = (i + 1.f) / n + .02f * sinf(i * 5.f);
}
typedef struct { float x, y, size; } Cell;
// Flies a cover from where it was to where the page has it; its record slides out as it lands.
static void landing(float w, float h, const StItem *it, int slot, Cell from, float yaw0, Cell to, float yaw1, float out1, float p, float spin, int songs) {
  float q = cl(p, 0, 1), size = mix(from.size, to.size, p), out = out1 * ease(p, .55f, 1), x = mix(from.x, to.x, p) - w / 2, y = h / 2 - mix(from.y, to.y, p), yaw = mix(yaw0, yaw1, p), k = ease(q, .3f, 1); if (out > 1) label(slot, it->title, it->by, it->art);
  int s = az_scene_begin(w, h, evening(1500)); Vec3 at = {x, y, 56 + 120 * sinf(q * PI)}; Body *b = thing(it, true, at, yaw, 0, size, 3 + 3 * q, 0); Vec4 X = b->x, Z = b->z; float real = b->half.x * 2, cy_ = b->y.w;
  if (out > 1) { float z = it->kind == ST_PLAYLIST ? -28 : -5; record(slot, (Vec3){at.x + X.x * out + Z.x * z, cy_, at.z + X.z * out + Z.z * z}, yaw, .5f + spin, real * .955f, songs); } az_scene_end();
  float cx = w / 2 + x, cy = h / 2 - cy_; if (out > size * .15f) az_shadow((Rect){cx + out - real * .46f + 6, cy - real * .46f + 12, real * .92f, real * .92f}, real * .46f, 22, fade(BLACK, .5f * k)); az_shadow((Rect){cx - real / 2 + 8, cy - real / 2 + 16, real * .97f, real}, 8, 26, fade(BLACK, .55f * k)); az_scene_image((Rect){0, 0, w, h}, s, 1);
}

// ---- the state
enum { DEEP = 8, HOLD = 420 };
enum { H_NONE, H_SEARCH, H_CLEAR, H_ME, H_ITEM, H_FOUND, H_BAR, H_PLAY, H_NEXT, H_PREV, H_SCRUB, H_ROW, H_MORE, H_P_PLAY, H_P_SHUFFLE, H_P_SAVE, H_P_DOWN, H_P_PIN, H_P_HOLD, H_ADD, H_LYRICS, H_QUEUE, H_COVER, H_LINE, H_JUMP, H_OUT, H_SHUFFLE, H_REPEAT, H_CHOICE, H_AWAY, H_FLOW, H_WHO, H_BACK, H_CLOSE };
typedef struct { StItem it; Words w; StPage head; Words hw; bool known; Songs rows; Items more; float scroll, fling; Spring in; Cell from; float yaw; int wall; } Page;   // wall: which on the wall it came from, or -1
static Items wall, found; static char query[256], asked[256]; static bool all_found, wide; static float W, H, top_, foot_;
static Page pages[DEEP], mid; static int deep; /* mid: the record in the middle of the Mac's flow */ static Spring columns = {3, 3, 0}, player, flow; static float scroll, fling, list, list_fling, spin; static int mode, held; static float mode_in = 1;
static StPlayer play; static Words play_w; static struct { char song[128]; StLine *v; int n; bool timed; Words w; float scroll, still; } words; static Songs queue; static float queue_scroll, queue_fling;
static struct { StChoice *v; int n; char title[128]; Words w; Spring in; float scroll; } menu; static char me[512]; static bool signed_in; static char said[256]; static double said_at;
static struct { bool down, moved, long_, scrub, pull; float x0, y0, x, y, last, speed, scrub_at; double t0, t1; AzHot on; } f; static bool pinching; static float began, pinch_y; static int side;   // side: a sideways drag on the Mac's flow
static float px = -1, py = -1;
static void ask(int what, const char *id, int n, float v) { if (st_ask) st_ask(what, id ? id : "", n, v); }
static const StItem *spot(int i) { return &wall.v[i]; }
static bool searching(void) { return *query; }
static float seconds(void) { if (!play.status) return 0; float s = play.seconds + (play.status == 1 && !play.waiting ? (float)(now_ - play.at) : 0); return cl(s, 0, play.total); }

// ---- where things stand
static float TOP(void) { return top_ + 66; } static float BAR(void) { return wide ? 76 : 90 + fmaxf(foot_, 12); }
static Cell cell_in(int i, int n) { float size = n == 1 ? W * .76f : (W - 36) / (n + .10f * (n - 1)), step = size * 1.10f, left = (W - (n * step - size * .10f)) / 2; return (Cell){left + size / 2 + i % n * step, TOP() + size / 2 + i / n * size * (n == 1 ? 1.36f : 1.26f), size}; }
static Cell cell_at(int i) { float c = columns.at; int n = (int)floorf(c); n = n < 1 ? 1 : n > 7 ? 7 : n; float t = c - n; Cell a = cell_in(i, n); if (t < 1e-3f) return a; Cell b = cell_in(i, n + 1); t = t * t * (3 - 2 * t); return (Cell){mix(a.x, b.x, t), mix(a.y, b.y, t), mix(a.size, b.size, t)}; }
static float wall_end(void) { if (!wall.n) return 0; Cell c = cell_at(wall.n - 1); return fmaxf(0, c.y + c.size * .8f + BAR() - H); }
static float found_end(void) { return fmaxf(0, found.n * 76 + TOP() + BAR() + 20 - H); }
static int nearest(float x, float y) { int best = -1; float d = 1e9f; for (int i = 0; i < wall.n; i++) { Cell c = cell_at(i); float q = hypotf(c.x - x, c.y - scroll - y); if (q < d) { d = q; best = i; } } return best; }
static void zoom_to(float c) { if (held < 0 || held >= wall.n) { columns.at = c; return; } float y = cell_at(held).y - scroll; columns.at = c; scroll = cell_at(held).y - y; }
static float HEAD(void) { return top_ + 469; } static bool numbered(const Page *p) { return p->it.kind == ST_ALBUM; } static float row_h(const Page *p) { return numbered(p) ? 48 : 58; }
static float page_end(const Page *p) { if (wide) return fmaxf(0, 64 + p->head.songs * row_h(p) + (p->more.n ? 20 + p->more.n * 76 : 0) + 20 + (play.status ? BAR() : 0) - H); return fmaxf(0, HEAD() + p->head.songs * row_h(p) + (p->more.n ? 16 + p->more.n * 76 : 0) + BAR() + 20 - H); }
static const StSong *song_at(Page *p, int i) { if (i < p->rows.from || i >= p->rows.from + p->rows.n) { int from = i - 24 < 0 ? 0 : i - 24; ask(ST_ROWS, p->it.id, from, 96); } i -= p->rows.from; return i >= 0 && i < p->rows.n ? p->rows.v + i : NULL; }

// ---- what the app says
void st_wall(const StItem *v, int n) {
  // An open page's cover flies back to where it stands now; the flow stays on the record it was at.
  char at[256] = ""; int k = (int)lroundf(flow.to); if (k >= 0 && k < wall.n) snprintf(at, sizeof at, "%s", wall.v[k].id); take(&wall, v, n); for (int i = 0; i < n; i++) if (!strcmp(wall.v[i].id, at) && i != k) flow.at = flow.to = i; if (flow.to >= n) flow.at = flow.to = n ? n - 1 : 0;
  for (int d = 0; d < deep; d++) if (pages[d].wall >= 0) { pages[d].wall = -1; for (int i = 0; i < n; i++) if (!strcmp(wall.v[i].id, pages[d].it.id)) pages[d].wall = i; }
}
void st_found(const char *q, const StItem *v, int n, bool all) { if (strcmp(q, query)) return; take(&found, v, n); all_found = all; }
static void page_head(Page *p, const StPage *h) { size_t need = 8; const char *s[] = {h->id, h->title, h->detail, h->art}; for (int i = 0; i < 4; i++) need += s[i] ? strlen(s[i]) + 1 : 1; Words w = {}; room_for(&w, need); p->head = *h; p->head.id = keep(&w, h->id); p->head.title = keep(&w, h->title); p->head.detail = keep(&w, h->detail); p->head.art = keep(&w, h->art); free(p->hw.words); p->hw = w; p->known = true; }
static Page *page_named(int *i, const char *id) { for (; *i <= deep; (*i)++) { Page *p = *i < deep ? pages + *i : &mid; if (p->it.id && !strcmp(p->it.id, id)) { (*i)++; return p; } } return NULL; }
#define EACH(p, id) for (int each = 0; (p = page_named(&each, id));)
void st_page(const StPage *h) { Page *p; EACH(p, h->id) page_head(p, h); }
void st_rows(const char *id, int from, const StSong *v, int n) { Page *p; EACH(p, id) take_songs(&p->rows, from, v, n); }
void st_rows_changed(const char *id) { Page *p; EACH(p, id) p->rows.n = 0; }
void st_more(const char *id, const StItem *v, int n) { Page *p; EACH(p, id) take(&p->more, v, n); }
void st_playing(const StPlayer *p) { bool other = strcmp(play.id ? play.id : "", p->id ? p->id : ""); size_t need = 8; const char *s[] = {p->id, p->title, p->by, p->art, p->context}; for (int i = 0; i < 5; i++) need += s[i] ? strlen(s[i]) + 1 : 1; Words w = {}; room_for(&w, need); play = *p; play.id = keep(&w, p->id); play.title = keep(&w, p->title); play.by = keep(&w, p->by); play.art = keep(&w, p->art); play.context = keep(&w, p->context); free(play_w.words); play_w = w; if (other && player.to > 0 && mode) ask(mode == 1 ? ST_LYRICS : ST_QUEUE, play.id, 0, 0); if (!p->status) player.to = 0; }
void st_lyrics(const char *song, const StLine *v, int n, bool timed) { size_t need = 1; for (int i = 0; i < n; i++) need += strlen(v[i].text) + 1; free(words.v); free(words.w.words); words.w = (Words){}; room_for(&words.w, need); words.v = malloc(sizeof(StLine) * (n + 1)); for (int i = 0; i < n; i++) words.v[i] = (StLine){v[i].at, keep(&words.w, v[i].text)}; words.n = n; words.timed = timed; words.scroll = 0; words.still = 0; snprintf(words.song, sizeof words.song, "%s", song); }
void st_queue(const StSong *v, int n) { take_songs(&queue, 0, v, n); }
void st_choices(const char *title, const StChoice *v, int n) { size_t need = 1; for (int i = 0; i < n; i++) need += strlen(v[i].id) + strlen(v[i].title) + 2; free(menu.v); free(menu.w.words); menu.w = (Words){}; room_for(&menu.w, need); menu.v = malloc(sizeof(StChoice) * (n + 1)); for (int i = 0; i < n; i++) { menu.v[i] = v[i]; menu.v[i].id = keep(&menu.w, v[i].id); menu.v[i].title = keep(&menu.w, v[i].title); } menu.n = n; menu.scroll = 0; snprintf(menu.title, sizeof menu.title, "%s", title); menu.in.to = 1; }
void st_me(const char *art, bool in) { snprintf(me, sizeof me, "%s", art ? art : ""); signed_in = in; }
void st_say(const char *s) { snprintf(said, sizeof said, "%s", s); said_at = now_; }
static void open_item(const StItem *it, Cell from, float yaw, int at) {
  if (deep && !strcmp(pages[deep - 1].it.id, it->id) && pages[deep - 1].in.to > 0) return; az_type_end(); if (deep == DEEP) return; Page *p = pages + deep++; *p = (Page){.from = from, .yaw = yaw, .wall = at, .in = {0, 1, 0}};
  size_t need = 8; const char *s[] = {it->id, it->title, it->by, it->art, it->behind[0], it->behind[1], it->behind[2]}; for (int i = 0; i < 7; i++) need += (s[i] ? strlen(s[i]) : 0) + 1; room_for(&p->w, need); p->it = (StItem){keep(&p->w, it->id), keep(&p->w, it->title), keep(&p->w, it->by), keep(&p->w, it->art), {keep(&p->w, it->behind[0]), keep(&p->w, it->behind[1]), keep(&p->w, it->behind[2])}, it->kind};
  fling = list_fling = 0; player.to = 0; ask(ST_OPEN, p->it.id, it->kind, 0);
}
void st_open(const StItem *it) { for (int i = 0; i < wall.n; i++) if (!strcmp(wall.v[i].id, it->id)) { if (wide) { flow.to = i; while (deep) pages[--deep].in.to = 0; player.to = 0; } else { Cell c = cell_at(i); c.y -= scroll; open_item(it, c, 0, i); } return; } open_item(it, (Cell){W / 2, H + 100, 120}, 0, -1); }
void st_show_player(int m) { if (m < 0) { player.to = 0; return; } if (!play.status) return; mode = m; player.to = 1; if (m) ask(m == 1 ? ST_LYRICS : ST_QUEUE, play.id, 0, 0); }
static void typed(const char *id, const char *s, bool done) {
  if (strcmp(id, "search")) { ask(ST_TYPED, id, done, 0); return; } if (!strcmp(query, s)) return; snprintf(query, sizeof query, "%s", s); size_t l = strlen(query); while (l && (query[l - 1] & 0xc0) == 0x80 && l >= sizeof query - 4) query[--l] = 0; list = list_fling = 0; if (!*query) { take(&found, NULL, 0); asked[0] = 0; } else all_found = false; ask(ST_SEARCH, query, 0, 0);
}
void st_search(const char *q) { player.to = 0; for (int i = 0; i < deep; i++) pages[i].in.to = 0; az_type("search", q, false); typed("search", q, false); }

// ---- pieces
static void clock_(char *o, float s, const char *sign) { int t = (int)fmaxf(0, s); t >= 3600 ? snprintf(o, 16, "%s%d:%02d:%02d", sign, t / 3600, t / 60 % 60, t % 60) : snprintf(o, 16, "%s%d:%02d", sign, t / 60, t % 60); }
static void playback(float x, float y, float w, float thick, float a, bool below, bool dot, bool live) {
  float total = fmaxf(1, play.total), s = f.scrub ? f.scrub_at * total : seconds(), at = cl(s / total, 0, 1); char l[16], r[16]; clock_(l, s, ""); clock_(r, total - s, "-"); TextStyle t = T(below ? 12 : 11, 550, fade(WHITE, .6f * a)); t.flags = TEXT_DIGITS; float ty = below ? y + 22 : y + 4; az_text(x, ty, l, t); t.flags |= TEXT_RIGHT; az_text(x + w, ty, r, t);
  if (!below) { float room = play.total >= 3600 ? 54 : 38; x += room; w -= room * 2 + 4; } if (f.scrub) thick += 3; az_fill((Rect){x, y - thick / 2, w, thick}, thick / 2, fade(WHITE, .22f * a)); az_fill((Rect){x, y - thick / 2, fmaxf(w * at, thick), thick}, thick / 2, fade(WHITE, a)); if (dot) az_fill((Rect){x + w * at - 7, y - 7, 14, 14}, 7, fade(WHITE, a)); if (live) az_hot((Rect){x, y - 16, w, 32}, H_SCRUB, 0, "Position");
}
static void button(AzIcon i, float x, float y, float size, float a, int what, const char *name) { bool over = wide && hypotf(px - x, py - y) < 22; az_icon(i, x, y, size, fade(WHITE, a * (over ? 1 : .94f))); if (a > .5f) az_hot((Rect){x - 24, y - 24, 48, 48}, what, 0, name); }
static void search_field(Rect r, float a) {
  bool on = az_typing_is("search"); const char *q = query; float m = r.y + r.h / 2; az_glass(r, r.h / 2, (Glass){.kind = GLASS_DARK}); az_fill(r, r.h / 2, fade(BLACK, .22f * a)); az_icon(AZ_SEARCH, r.x + 23, m, 16, fade(WHITE, .62f * a)); TextStyle t = T(16.5f, 480, *q ? fade(WHITE, a) : fade(WHITE, .5f * a)); t.max = r.w - 84; float w = az_text(r.x + 43, m + 5.8f, *q ? q : "Search", t);
  if (on) az_fill((Rect){r.x + 43 + (*q ? w + 1.5f : -2), m - 10, 2, 20}, 1, PINK); az_hot(r, H_SEARCH, 0, "Search"); if (*q) { az_icon(AZ_CLEAR, r.x + r.w - 23, m, 14, fade(WHITE, .6f * a)); az_hot((Rect){r.x + r.w - 46, r.y, 46, r.h}, H_CLEAR, 0, "Clear"); }
}
static void head_bar(float a) {   // search, and you
  float h = wide ? 36 : 44, y = wide ? 12 : top_ + 2, d = h; Rect r = wide ? (Rect){W / 2 - 200, y, 400, h} : (Rect){16, y, W - 32 - d - 10, h}; search_field(r, a); Rect c = {W - 16 - d, y, d, d}; float in; int l = cover(me, false, NULL, &in);
  if (l >= 0) { az_image(c, d / 2, l, a * in); az_stroke(c, d / 2, 1, fade(WHITE, .16f * a)); } else { az_glass(c, d / 2, (Glass){.kind = GLASS_DARK}); az_icon(AZ_PERSON, c.x + d / 2, y + d / 2, d * .42f, fade(WHITE, .85f * a)); } az_hot(c, H_ME, 0, "Settings");
}
static void dock(float down) {
  if (!play.status) return; float h = BAR(), y = H - h + down, m = y + (wide ? 38 : 36); az_behind(); az_glass((Rect){-60, y, W + 120, h + 140}, 0, (Glass){.kind = GLASS_DARK}); az_fill((Rect){0, y, W, h + 140}, 0, fade(BLACK, .30f)); az_hot((Rect){0, y, W, h}, H_BAR, 0, "Now playing"); AzIcon pp = play.status == 1 ? AZ_PAUSE : AZ_PLAY; const char *pn = play.status == 1 ? "Pause" : "Play";
  if (wide) {
    picture((Rect){24, m - 24, 48, 48}, 6, play.art, 1, AZ_DISC); TextStyle t = T(15, 650, WHITE); t.max = 240; az_text(86, m - 2, play.title, t); t = T(13, 450, fade(WHITE, .6f)); t.max = 240; az_text(86, m + 16, play.by, t); button(AZ_PREV, 382, m, 21, 1, H_PREV, "Previous"); button(pp, 432, m, 28, 1, H_PLAY, pn); button(AZ_NEXT, 482, m, 21, 1, H_NEXT, "Next"); playback(540, m, W - 540 - 190, 5, 1, false, false, true); button(AZ_PLUS, W - 140, m, 19, .9f, H_ADD, "Add to playlist"); button(AZ_LYRICS, W - 90, m, 19, .9f, H_LYRICS, "Lyrics"); button(AZ_QUEUE, W - 42, m, 19, .9f, H_QUEUE, "Queue"); return;
  }
  picture((Rect){20, m - 23, 46, 46}, 6, play.art, 1, AZ_DISC); TextStyle t = T(16, 650, WHITE); t.max = W - 208; az_text(78, m - 3, play.title, t); t = T(13.5f, 450, fade(WHITE, .62f)); t.max = W - 208; az_text(78, m + 16, play.by, t); button(pp, W - 90, m, 26, 1, H_PLAY, pn); button(AZ_NEXT, W - 38, m, 21, 1, H_NEXT, "Next"); playback(20, y + 77, W - 40, 4, 1, false, false, true);
}
static const char *kind_of(int k) { static const char *n[] = {"Song", "Album", "Artist", "Playlist", "Podcast"}; return n[k < 0 || k > 4 ? 0 : k]; }
static float col_l, col_r;   // the column lists are in
// A list of results, each with its cover standing in it.
static void results(const Items *v, float y0, float from, float to, float a, int what, bool said_kind) {
  int first = (int)fmaxf(0, (from - y0) / 76), last = (int)fminf(v->n, (to - y0) / 76 + 1); if (first >= last) { az_scene_skip(); return; } float left = col_l, right = col_r;
  int s = az_scene_begin(W, H, evening(1500)); for (int i = first; i < last; i++) { StItem it = v->v[i]; float y = y0 + i * 76 + 38; thing(&it, false, (Vec3){left + 48 - W / 2, H / 2 - y, 0}, .34f, 0, 56, 5, ALONE); } az_scene_end(); az_scene_image((Rect){0, 0, W, H}, s, a);
  for (int i = first; i < last; i++) {
    const StItem *it = v->v + i; float y = y0 + i * 76, m = y + 38; bool on = play.status && !strcmp(play.id, it->id); if (wide && py > y && py < y + 76 && px > left && px < right) az_fill((Rect){left + 6, y + 2, right - left - 12, 72}, 14, fade(WHITE, .06f * a)); TextStyle t = T(17, 600, fade(on ? PINK : WHITE, a)); t.max = right - left - 96 - 44; az_text(left + 92, m - 3, it->title, t);
    char n[256]; if (!said_kind) snprintf(n, sizeof n, "%s", it->by); else if (it->kind == ST_SONG) snprintf(n, sizeof n, "%s", it->by); else if (*it->by && it->kind != ST_ARTIST) snprintf(n, sizeof n, "%s · %s", kind_of(it->kind), it->by); else snprintf(n, sizeof n, "%s", kind_of(it->kind)); t = T(14, 450, fade(WHITE, .52f * a)); t.max = right - left - 96 - 44; az_text(left + 92, m + 17, n, t); if (on) az_icon(AZ_WAVE, right - 32, m, 16, fade(PINK, a)); else if (it->kind != ST_SONG) az_icon(AZ_RIGHT, right - 30, m, 13, fade(WHITE, .28f * a)); az_hot((Rect){left, y, right - left, 76}, what, i, it->title);
  }
}
static void words_at(float x, float y, const char *s) { TextStyle t = T(17, 550, fade(WHITE, .55f)); t.flags = TEXT_CENTER; t.max = W - 60; az_text(x, y, s, t); }

// ---- the wall of covers
static void draw_wall(float q) {
  int hole = deep && pages[deep - 1].wall >= 0 && pages[deep - 1].in.at > .001f ? pages[deep - 1].wall : -1; for (int i = 0; i < deep; i++) if (i < deep - 1 && pages[i].wall >= 0 && pages[deep - 1].in.at < .999f) hole = hole < 0 ? pages[i].wall : hole;
  Light l = evening(900); int s = az_scene_begin(W, H, l); float back = -260 * q, t = columns.at - floorf(columns.at); bool still = t < .02f || t > .98f;
  for (int i = 0; i < wall.n; i++) {
    if (i == hole) continue; Cell c = cell_at(i); float y = c.y - scroll; if (y < -c.size * .8f || y > H + c.size * .8f) continue; const StItem *it = spot(i);
    float lift = sinf(t * PI) * c.size * .25f * (float)(i % 3), X = c.x - W / 2, Y = H / 2 - y, yaw = -X / W * .50f, tilt = (y - H * .42f) / H * .20f, thick = fmaxf(3, c.size * .036f); thing(it, columns.at < 3.6f, (Vec3){X, Y, back + lift}, yaw, tilt, c.size, thick, ALONE);
    if (still) reflection(it, (Vec3){X, Y, back + lift}, yaw, tilt, c.size, thick, c.size * (columns.at < 1.5f ? .32f : .24f)); if (q < .01f) az_hot((Rect){c.x - c.size * .55f, y - c.size * .6f, c.size * 1.1f, c.size * 1.24f}, H_ITEM, i, it->title);
  }
  az_scene_end(); az_scene_image((Rect){0, 0, W, H}, s, 1 - .92f * ease(q, .1f, .95f)); float names = (1 - ease(columns.at, 1.05f, 1.6f)) * (1 - 2 * q);
  if (names > 0) for (int i = 0; i < wall.n; i++) { Cell c = cell_at(i); float y = c.y - scroll + c.size / 2; if (y < 0 || y > H) continue; TextStyle u = T(21, 700, fade(WHITE, names)); u.flags = TEXT_CENTER; u.max = W - 60; az_text(W / 2, y + 40, spot(i)->title, u); u = T(14.5f, 500, fade(WHITE, .6f * names)); u.flags = TEXT_CENTER; u.max = W - 60; az_text(W / 2, y + 61, *spot(i)->by ? spot(i)->by : kind_of(spot(i)->kind), u); }
}

// ---- a page: an album, a playlist, an artist, a podcast
static void song_row(Page *p, int i, float x, float w, float mid, float v, bool number) {
  const StSong *s = song_at(p, i); az_hot((Rect){x, mid - row_h(p) / 2, w, row_h(p)}, H_ROW, i, s ? s->title : ""); if (wide && py > mid - row_h(p) / 2 && py < mid + row_h(p) / 2 && px > x && px < x + w) az_fill((Rect){x + 4, mid - row_h(p) / 2 + 1, w - 8, row_h(p) - 2}, 10, fade(WHITE, .06f * v)); if (!s) return; bool on = play.status && !strcmp(play.id, s->id); char k[16]; float tx = x + 58;
  if (number) { if (on) az_icon(AZ_WAVE, x + 34, mid, 15, fade(PINK, v)); else { snprintf(k, sizeof k, "%d", i + 1); TextStyle u = T(15, 500, fade(WHITE, .42f * v)); u.flags = TEXT_CENTER | TEXT_DIGITS; az_text(x + 34, mid + 5, k, u); } } else { picture((Rect){x + 20, mid - 21, 42, 42}, 5, s->art, v, AZ_DISC); tx = x + 74; if (on) { az_fill((Rect){x + 20, mid - 21, 42, 42}, 5, fade(BLACK, .5f * v)); az_icon(AZ_WAVE, x + 41, mid, 16, fade(WHITE, v)); } }
  float end = x + w - 22; clock_(k, s->seconds, ""); TextStyle u = T(14, 400, fade(WHITE, .42f * v)); u.flags = TEXT_RIGHT | TEXT_DIGITS; end -= az_text(end, mid + 5, k, u) + 10; if (s->coming > 0) { az_fill((Rect){end - 22, mid - 2, 20, 4}, 2, fade(WHITE, .2f * v)); az_fill((Rect){end - 22, mid - 2, 20 * s->coming, 4}, 2, fade(WHITE, .8f * v)); end -= 30; } else if (s->here) { az_icon(AZ_SAVED, end - 7, mid, 13, fade(WHITE, .4f * v)); end -= 24; }
  u = T(16.5f, on ? 600 : 470, fade(on ? PINK : WHITE, .96f * v)); u.max = end - tx; if (number) az_text(tx, mid + 5.8f, s->title, u); else { az_text(tx, mid - 3, s->title, u); u = T(13.5f, 450, fade(WHITE, .5f * v)); u.max = end - tx; az_text(tx, mid + 15, s->by, u); }
}
static float PAGE_L(void) { return fmaxf(400, W * .40f); }
static void page_actions(Page *p, float x, float m, float v) {
  bool live = v > .9f; float a = .92f * v; if (p->head.songs || !p->known) { az_fill((Rect){x, m - 22, 132, 44}, 22, fade(PINK, v)); az_icon(AZ_PLAY, x + 42, m, 18, fade(WHITE, v)); az_text(x + 60, m + 6, "Play", T(17, 600, fade(WHITE, v))); if (live) az_hot((Rect){x, m - 22, 132, 44}, H_P_PLAY, 0, "Play"); } if (!p->known) return; x += p->head.songs ? 174 : 12;
  if (p->head.songs) { button(AZ_SHUFFLE, x, m, 20, a, H_P_SHUFFLE, "Shuffle"); x += 52; } if (p->head.can_download || p->head.here) { az_icon(p->head.here ? AZ_SAVED : AZ_SAVE, x, m, 20, fade(p->head.here || p->head.coming ? PINK : WHITE, a)); if (live) az_hot((Rect){x - 24, m - 24, 48, 48}, H_P_DOWN, 0, p->head.here ? "Remove download" : "Download"); x += 52; }
  if (p->head.can_save) { az_icon(p->head.saved ? AZ_CHECK : AZ_PLUS, x, m, 20, fade(p->head.saved ? PINK : WHITE, a)); if (live) az_hot((Rect){x - 24, m - 24, 48, 48}, H_P_SAVE, 0, p->head.saved ? "In your library" : "Add to library"); x += 52; } az_icon(AZ_PIN, x, m, 20, fade(p->head.pinned ? PINK : WHITE, a)); if (live) az_hot((Rect){x - 24, m - 24, 48, 48}, H_P_PIN, 0, p->head.pinned ? "Unpin" : "Pin");
}
// On the Mac a page is the window: what it is on the left, its songs on the right.
static void draw_page_wide(int k) {
  Page *p = pages + k; float P = p->in.at, q = cl(P, 0, 1), v = ease(q, .35f, 1); StItem now = p->it; if (p->known && *p->head.art) now.art = p->head.art; if (p->known && *p->head.title) now.title = p->head.title; float foot = H - (play.status ? BAR() : 0), side_ = PAGE_L(), size = cl(fminf(side_ - 130, foot - 330), 160, 340); bool rec = p->it.kind == ST_ALBUM || p->it.kind == ST_PLAYLIST;
  az_fill((Rect){0, 0, W, H}, 0, fade(GROUND, ease(q, .1f, .95f))); az_hot((Rect){0, 0, W, H}, H_NONE, 0, NULL); int l = cover(now.art, false, NULL, NULL); if (l >= 0) az_wash_down((Rect){0, 0, W, H}, l, 7, (Color){.34f, .34f, .34f, ease(q, .1f, .95f)});
  float cy = 78 + size / 2; landing(W, H, &now, 0, p->from, p->yaw, (Cell){W * .012f + 60 + size / 2, cy, size * .95f}, rec ? .16f : 0, rec ? size * .32f : 0, P, 0, p->head.songs); float y = cy + size / 2 + 44; TextStyle t = T(26, 750, fade(WHITE, v)); t.max = side_ - 80; az_text(48, y, now.title, t); t = T(14.5f, 500, fade(WHITE, .6f * v)); t.max = side_ - 80; az_text(48, y + 24, p->known ? p->head.detail : p->it.by, t); page_actions(p, 48, y + 68, v);
  float rh = row_h(p), x = side_, w = W - side_ - 24, y0 = 64 - p->scroll; int n = p->known ? p->head.songs : 0; az_clip((Rect){x, 0, W - x, foot}); for (int i = (int)fmaxf(0, (p->scroll - 64) / rh); i < n; i++) { float mid = y0 + i * rh + rh / 2; if (mid - rh / 2 > foot) break; song_row(p, i, x, w, mid, v, numbered(p)); }
  col_l = x; col_r = x + w; float ym = y0 + n * rh + 20; if (p->more.n && v > .9f && ym < foot) results(&p->more, ym, 0, foot, v, H_MORE, false); else az_scene_skip(); az_unclip(); button(AZ_LEFT, 104, 27, 17, v, H_BACK, "Back");
}
static void draw_page(int k) {
  if (wide) { draw_page_wide(k); return; }
  Page *p = pages + k; float P = p->in.at, q = cl(P, 0, 1), wash = ease(q, .1f, .95f), v = ease(q, .45f, 1), up = -p->scroll, slide = 60 * (1 - v) + up; const StItem *it = &p->it; const char *title = p->known && *p->head.title ? p->head.title : it->title; StItem now = *it; if (p->known && *p->head.art) now.art = p->head.art; now.title = title;
  az_fill((Rect){0, 0, W, H}, 0, fade(GROUND, wash)); az_hot((Rect){0, 0, W, H}, H_NONE, 0, NULL); int l = cover(now.art, false, NULL, NULL); if (up > -470 && l >= 0) az_wash_down((Rect){0, up, W, top_ + 412}, l, 7, (Color){.42f, .42f, .42f, wash});
  Cell c = p->from; float yaw = p->yaw; if (p->wall >= 0 && p->wall < wall.n && !searching()) { c = cell_at(p->wall); c.y -= scroll; yaw = -(c.x - W / 2) / W * .50f; } bool rec = it->kind == ST_ALBUM || it->kind == ST_PLAYLIST; if (up > -(top_ + 340)) landing(W, H, &now, 0, c, yaw, (Cell){W / 2 - (rec ? 50 : 0), top_ + 178 + up, 214}, rec ? .26f : 0, rec ? 106 : 0, P, 0, p->head.songs); else az_scene_skip();
  float y = top_ + 365 + slide; TextStyle t = T(25, 700, fade(WHITE, v)); t.max = W - 44; az_text(22, y, title, t); t = T(14, 500, fade(WHITE, .6f * v)); t.max = W - 44; az_text(22, y + 23, p->known ? p->head.detail : *it->by ? it->by : kind_of(it->kind), t);
  page_actions(p, 22, y + 64, v);
  float head = HEAD() + slide, rh = row_h(p); int n = p->known ? p->head.songs : 0; for (int i = (int)fmaxf(0, (p->scroll - HEAD()) / rh); i < n; i++) { float mid = head + i * rh + rh / 2; if (mid - rh / 2 > H - (play.status ? BAR() : 0)) break; song_row(p, i, 0, W, mid, v, numbered(p)); }
  if (p->more.n && v > .9f) { float y0 = head + n * rh + 16; if (y0 < H) { col_l = 0; col_r = W; results(&p->more, y0, 0, H, v, H_MORE, false); } else az_scene_skip(); } else az_scene_skip();
  if (p->scroll > 2) { az_behind(); az_edge((Rect){0, 0, W, top_ + 26}, 10, fade(GROUND, .8f * v), 0, -1); } az_fill((Rect){W / 2 - 19, top_ + 2, 38, 5}, 2.5f, fade(WHITE, .38f * v * (1 - ease(p->scroll, 0, 30))));
}

// ---- the player
static float wrap(float x, float y, float w, const char *s, TextStyle t, float step, bool draw) {
  char line[512]; int n = 0, sp = -1; float at = 0; for (const char *p = s;; p++) { if (!*p) { line[n] = 0; if (draw) az_text(x, y + at, line, t); return at + step; } if (*p == ' ') sp = n; if (n < 511) { line[n++] = *p; line[n] = 0; } if ((*p & 0xc0) == 0x80 || (p[1] & 0xc0) == 0x80) continue; if (az_text_width(line, t) > w && sp > 0) { char rest[512]; memcpy(rest, line + sp + 1, n - sp); line[sp] = 0; if (draw) az_text(x, y + at, line, t); at += step; n -= sp + 1; memcpy(line, rest, n + 1); sp = -1; } }
}
static void draw_lyrics(Rect r, float a, float size) {
  if (strcmp(words.song, play.id)) return; if (!words.n) { words_at(r.x + r.w / 2, r.y + r.h / 2, "No lyrics"); return; }
  int on = -1; float s = seconds() + .15f; if (words.timed) for (int i = 0; i < words.n && words.v[i].at <= s; i++) on = i; az_clip(r); TextStyle t = T(size, 750, WHITE); float y = 0, at = 0; static float hs[2048]; int n = words.n > 2048 ? 2048 : words.n; for (int i = 0; i < n; i++) { hs[i] = wrap(0, 0, r.w, words.v[i].text, t, size * 1.22f, false) + size * .55f; if (i == on) at = y; y += hs[i]; }
  float end = fmaxf(0, y - r.h * .6f); if (words.timed && words.still <= 0) { float to = cl(at - r.h * .24f, -r.h * .2f, end), d = to - words.scroll; if (fabsf(d) > .5f) { words.scroll += d * .12f; fading = true; } } y = r.y + size - words.scroll;
  for (int i = 0; i < n; y += hs[i], i++) { if (y + hs[i] < r.y || y - size > r.y + r.h) continue; float edge = ease(y, r.y - 10, r.y + 50) * (1 - ease(y, r.y + r.h - 70, r.y + r.h)); t.color = fade(WHITE, a * edge * (!words.timed ? .9f : i == on ? 1 : i < on ? .34f : .42f)); wrap(r.x, y, r.w, words.v[i].text, t, size * 1.22f, true); if (words.timed) az_hot((Rect){r.x, y - size, r.w, hs[i]}, H_LINE, i, words.v[i].text); } az_unclip();
}
static void draw_queue(Rect r, float a) {
  if (!queue.n) return; az_clip(r); float rh = 58; for (int i = (int)fmaxf(0, queue_scroll / rh); i < queue.n; i++) { float mid = r.y + i * rh + rh / 2 - queue_scroll; if (mid - rh / 2 > r.y + r.h) break; const StSong *s = queue.v + i; picture((Rect){r.x, mid - 22, 44, 44}, 5, s->art, a, AZ_DISC); TextStyle t = T(16.5f, 550, fade(WHITE, a)); t.max = r.w - 110; az_text(r.x + 58, mid - 3, s->title, t); t = T(13.5f, 450, fade(WHITE, .55f * a)); t.max = r.w - 110; az_text(r.x + 58, mid + 15, s->by, t); az_hot((Rect){r.x, mid - rh / 2, r.w - 44, rh}, H_JUMP, i, s->title); az_icon(AZ_CLEAR, r.x + r.w - 14, mid, 13, fade(WHITE, .4f * a)); az_hot((Rect){r.x + r.w - 40, mid - rh / 2, 44, rh}, H_OUT, i, "Take out of the queue"); } az_unclip();
}
static StItem playing_item(void) { return (StItem){play.id, *play.context ? play.context : play.title, play.by, play.art, {"", "", ""}, ST_ALBUM}; }
static void draw_player(void) {
  float P = player.at, q = cl(P, 0, 1), wash = ease(q, .1f, .95f), v = ease(q, .45f, 1), slide = 60 * (1 - v), m = W / 2; StItem it = playing_item(); int l = cover(play.art, false, NULL, NULL); az_hot((Rect){0, 0, W, H}, H_NONE, 0, NULL); AzIcon pp = play.status == 1 ? AZ_PAUSE : AZ_PLAY; const char *pn = play.status == 1 ? "Pause" : "Play"; float side_ = mode ? mode_in : 1 - mode_in; bool alt = side_ > .01f; float A = 1 - ease(side_, 0, .6f), B = ease(side_, .4f, 1);
  if (wide) {   // alone on a black floor
    az_fill((Rect){0, 0, W, H}, 0, fade(BLACK, wash)); Light e = evening(1100); e.tip = .05f; e.sun.a = 1.1f; float size = fminf(H * .55f, W * .36f), y = H / 2 - (H * .39f), base = H / 2 - y - size / 2; (void)base; float cy = H * .11f, shift = -ease(side_, 0, 1) * W * .17f; label(1, it.title, it.by, it.art); int s = az_scene_begin(W, H, e); Body *g = az_body(GLOSS, (Pose){.at = {0, cy - size / 2 - 5, -200}}, (Vec3){1800, 4, 1200}, 0, RGB(0x0b0b0d), .22f); g->side = (Color){0, 0, 0, 1}; float out = size * .5f * ease(q, .5f, 1); Body *b = sleeve(it.art, true, (Vec3){-size * .25f + shift, cy, 40 - 300 * (1 - q)}, .14f, 0, 0, size, 7, 0); Vec4 X = b->x, Z = b->z; record(1, (Vec3){b->x.w + X.x * out + Z.x * -5, cy - 3, b->z.w + X.z * out + Z.z * -5}, .14f, .4f + spin, size * .955f, 12); az_scene_end(); az_scene_image((Rect){0, 0, W, H}, s, wash);
    if (alt) { Rect r = {W * .60f, 70, W * .35f, H - 270}; if (mode == 1) draw_lyrics(r, B * v, 27); else draw_queue(r, B * v); } float y0 = H - 176 + slide; TextStyle t = T(31, 750, fade(WHITE, v)); t.flags = TEXT_CENTER; t.max = W * .7f; az_text(m, y0, play.title, t); t = T(16.5f, 500, fade(WHITE, .65f * v)); t.flags = TEXT_CENTER; t.max = W * .7f; float bw = az_text(m, y0 + 26, play.by, t); az_hot((Rect){m - bw / 2, y0 + 8, bw, 26}, H_WHO, 0, play.by); playback(m - 330, y0 + 62, 660, 6, v, false, true, v > .9f);
    float by = y0 + 116; button(pp, m, by, 38, v, H_PLAY, pn); button(AZ_PREV, m - 82, by, 27, v, H_PREV, "Previous"); button(AZ_NEXT, m + 82, by, 27, v, H_NEXT, "Next"); button(AZ_PLUS, m - 316, by, 21, .75f * v, H_ADD, "Add to playlist"); az_icon(AZ_SHUFFLE, m - 164, by, 18, fade(play.shuffle ? PINK : WHITE, (play.shuffle ? 1 : .6f) * v)); az_hot((Rect){m - 186, by - 22, 44, 44}, H_SHUFFLE, 0, "Shuffle"); az_icon(AZ_REPEAT, m + 164, by, 18, fade(play.repeat ? PINK : WHITE, (play.repeat ? 1 : .6f) * v)); az_hot((Rect){m + 142, by - 22, 44, 44}, H_REPEAT, 0, "Repeat"); az_icon(AZ_LYRICS, m + 272, by, 20, fade(mode == 1 ? PINK : WHITE, .8f * v)); az_hot((Rect){m + 250, by - 22, 44, 44}, H_LYRICS, 0, "Lyrics"); az_icon(AZ_QUEUE, m + 316, by, 20, fade(mode == 2 ? PINK : WHITE, .8f * v)); az_hot((Rect){m + 294, by - 22, 44, 44}, H_QUEUE, 0, "Queue"); button(AZ_CLEAR, W - 34, 28, 17, .8f * v, H_CLOSE, "Close"); return;
  }
  if (l >= 0) az_wash((Rect){0, 0, W, H}, l, 6.6f, (Color){.69f, .69f, .69f, wash}); else az_fill((Rect){0, 0, W, H}, 0, fade(RGB(0x202024), wash)); az_gradient((Rect){0, 0, W, H}, 0, fade(BLACK, .08f * wash), fade(BLACK, .52f * wash), 0, 1); float low = H - 874 + 588, k = W / 402;
  Cell to = {W / 2 - 52 * k, (top_ + low - 30) / 2 + 8, 262 * k}; if (alt) { float z = ease(side_, 0, 1); to = (Cell){mix(to.x, 54, z), mix(to.y, top_ + 48, z), mix(to.size, 54, z)}; } landing(W, H, &it, 1, (Cell){43, H - BAR() + 36, 46}, 0, to, .16f, mix(116 * k, 13, ease(side_, 0, 1)), P, spin, 12); if (A > .5f && v > .9f) az_hot((Rect){20, top_ + 20, W - 40, low - top_ - 60}, H_COVER, 0, "Album");
  float ty = mix(low, top_ + 42, ease(side_, 0, 1)) + slide, tx = mix(28, 100, ease(side_, 0, 1)); TextStyle t = T(mix(26, 19, side_), 700, fade(WHITE, v)); t.max = W - tx - 70; az_text(tx, ty, play.title, t); t = T(mix(17, 15, side_), 500, fade(WHITE, .7f * v)); t.max = W - tx - 70; float bw = az_text(tx, ty + mix(26, 21, side_), play.by, t); if (v > .9f) az_hot((Rect){tx - 6, ty + 8, bw + 12, 28}, H_WHO, 0, play.by); button(AZ_PLUS, W - 42, ty + 4, 24, .92f * v, H_ADD, "Add to playlist");
  if (alt) { Rect r = {28, top_ + 100, W - 56, low - top_ - 100 + 34}; if (mode == 1 || (!mode && B > 0)) draw_lyrics(r, B * v, 26); else draw_queue(r, B * v); }
  az_fill((Rect){W / 2 - 19, top_ + 2, 38, 5}, 2.5f, fade(WHITE, .38f * v)); playback(28, low + 66 + slide, W - 56, 6, v, true, true, v > .9f); float by = low + 152 + slide; button(pp, m, by, 48, v, H_PLAY, pn); button(AZ_PREV, m - 92, by, 34, v, H_PREV, "Previous"); button(AZ_NEXT, m + 92, by, 34, v, H_NEXT, "Next");
  az_icon(AZ_SHUFFLE, 42, by, 20, fade(play.shuffle ? PINK : WHITE, (play.shuffle ? 1 : .55f) * v)); az_hot((Rect){18, by - 24, 48, 48}, H_SHUFFLE, 0, "Shuffle"); az_icon(AZ_REPEAT, W - 42, by, 20, fade(play.repeat ? PINK : WHITE, (play.repeat ? 1 : .55f) * v)); az_hot((Rect){W - 66, by - 24, 48, 48}, H_REPEAT, 0, "Repeat");
  float fy = H - fmaxf(foot_, 12) - 26; az_icon(AZ_LYRICS, 42, fy, 22, fade(mode == 1 ? PINK : WHITE, (mode == 1 ? 1 : .72f) * v)); az_hot((Rect){18, fy - 24, 48, 48}, H_LYRICS, 0, "Lyrics"); az_icon(AZ_QUEUE, W - 42, fy, 22, fade(mode == 2 ? PINK : WHITE, (mode == 2 ? 1 : .72f) * v)); az_hot((Rect){W - 66, fy - 24, 48, 48}, H_QUEUE, 0, "Queue"); if (*play.context) { t = T(13, 550, fade(WHITE, .5f * v)); t.flags = TEXT_CENTER; t.max = W - 140; az_text(m, fy + 4, play.context, t); }
}

// ---- the Mac: Cover Flow, with what's on the record in the middle under it
static void page_drop(Page *p) { free(p->w.words); free(p->hw.words); free(p->rows.v); free(p->rows.w.words); free(p->more.v); free(p->more.w.words); *p = (Page){}; }
static Page *middle(void) {
  if (!wall.n) return NULL; const StItem *it = wall.v + (int)lroundf(cl(flow.at, 0, wall.n - 1)); if (mid.it.id && !strcmp(mid.it.id, it->id)) return &mid; if (fabsf(flow.at - flow.to) > .3f) return NULL;
  if (mid.it.id) ask(ST_CLOSED, mid.it.id, 0, 1); page_drop(&mid); room_for(&mid.w, strlen(it->id) + strlen(it->title) + strlen(it->by) + strlen(it->art) + 8); mid.it = (StItem){keep(&mid.w, it->id), keep(&mid.w, it->title), keep(&mid.w, it->by), keep(&mid.w, it->art), {"", "", ""}, it->kind}; mid.wall = -1; list = 0; ask(ST_OPEN, mid.it.id, it->kind, 1); return &mid;
}
static void draw_flow(void) {
  float fh = cl(H * .58f, 380, 620), size = fh * .56f, y = fh * .03f; Light l = evening(fh * 1.9f); l.sun.a = 1.1f; l.look = (Vec3){0, -size * .02f, 0}; l.tip = .05f; int s = az_scene_begin(W, fh, l); Body *g = az_body(GLOSS, (Pose){.at = {0, y - size / 2 - 5, -200}}, (Vec3){W * 1.2f, 4, 1100}, 0, RGB(0x0b0b0d), .22f); g->side = (Color){0, 0, 0, 1}; int c = (int)lroundf(flow.at);
  for (int i = c - 14 < 0 ? 0 : c - 14; i < wall.n && i <= c + 14; i++) { float d = i - flow.at, a = cl(d, -1, 1), off = fabsf(d) > 1 ? (fabsf(d) - 1) * (d > 0 ? 1 : -1) : 0, x = a * size * .74f + off * size * .30f, z = -fabsf(a) * size * .42f - fabsf(off) * 3; if (fabsf(x) > W * .75f) continue; thing(spot(i), fabsf(d) < 4, (Vec3){x, y, z}, -a * 1.12f, 0, size, 4, fabsf(d) > 6 ? ALONE : 0); float px_ = W / 2 + x * .92f; if (fabsf(d) < .5f && (spot(i)->kind == ST_ALBUM || spot(i)->kind == ST_PLAYLIST)) { label(0, spot(i)->title, spot(i)->by, spot(i)->art); float k = 1 - 2 * fabsf(d), s_ = spot(i)->kind == ST_PLAYLIST ? size * .84f : size; record(0, (Vec3){x + s_ * .24f * k, y - (size - s_) / 2, z - (spot(i)->kind == ST_PLAYLIST ? 24 : 4)}, 0, .4f, s_ * .95f, 12); } float hw = fabsf(d) < .6f ? size * .5f : size * .16f; az_hot((Rect){px_ - hw, fh / 2 - y - size / 2, hw * 2, size}, H_FLOW, i, spot(i)->title); }
  az_scene_end(); az_scene_image((Rect){0, 0, W, fh}, s, 1); Page *p = middle(); if (!wall.n) return; int k = (int)lroundf(cl(flow.at, 0, wall.n - 1)); TextStyle t = T(27, 700, WHITE); t.flags = TEXT_CENTER; t.max = W * .6f; az_text(W / 2, fh - 28, spot(k)->title, t);
  t = T(15, 500, fade(WHITE, .6f)); t.flags = TEXT_CENTER; t.max = W * .6f; az_text(W / 2, fh - 5, p && p->known && *p->head.detail ? p->head.detail : spot(k)->by, t); if (!p || !p->known) return;
  float y0 = fh + 14, foot = H - (play.status ? BAR() : 0), cw = fminf(350, (W - 48) / 3), left = W / 2 - cw * 1.5f; int n = p->head.songs; az_clip((Rect){0, y0, W, foot - y0}); if (n <= 3 * (int)((foot - y0) / 48) && numbered(p)) { int per = (n + 2) / 3; for (int i = 0; i < n; i++) song_row(p, i, left + (per ? i / per : 0) * cw, cw, y0 + (per ? i % per : 0) * 48 + 24, 1, true); } else { float rh = row_h(p); for (int i = (int)fmaxf(0, list / rh); i < n; i++) { float mid = y0 + i * rh + rh / 2 - list; if (mid - rh / 2 > foot) break; song_row(p, i, left, cw * 3, mid, 1, numbered(p)); } } az_unclip();
}
static float flow_end(void) { Page *p = middle(); if (!p || !p->known) return 0; float fh = cl(H * .58f, 380, 620); float room = H - (play.status ? BAR() : 0) - fh - 14; if (p->head.songs <= 3 * (int)(room / 48) && numbered(p)) return 0; return fmaxf(0, p->head.songs * row_h(p) + 16 - room); }
static Page *top_page(void) { return deep ? pages + deep - 1 : NULL; }

static void draw_menu(void) {
  float q = cl(menu.in.at, 0, 1); if (q <= .002f) return; float w = wide ? 340 : W - 24, rh = 52, h = fminf(menu.n * rh + 52, H * .7f), x = (W - w) / 2, y = wide ? (H - h) / 2 + 20 * (1 - q) : mix(H, H - fmaxf(foot_, 12) - h, menu.in.at); az_fill((Rect){0, 0, W, H}, 0, fade(BLACK, .5f * ease(q, 0, 1))); az_hot((Rect){0, 0, W, H}, H_AWAY, 0, "Close"); az_fill((Rect){x, y, w, h}, 30, fade(RGB(0x1c1c1f), wide ? q : 1)); TextStyle t = T(14, 600, fade(WHITE, .5f * q)); t.flags = TEXT_CENTER; t.max = w - 40; az_text(x + w / 2, y + 32, menu.title, t); az_clip((Rect){x, y + 46, w, h - 52});
  for (int i = 0; i < menu.n; i++) { float m = y + 48 + i * rh + rh / 2 - menu.scroll; if (m < y + 20 || m > y + h + rh) continue; Color c = menu.v[i].red ? PINK : WHITE; if (wide && px > x && px < x + w && fabsf(py - m) < rh / 2) az_fill((Rect){x + 8, m - rh / 2, w - 16, rh}, 14, fade(WHITE, .07f)); az_icon(menu.v[i].icon, x + 36, m, 18, fade(c, .9f * q)); t = T(17, 520, fade(c, q)); t.max = w - 90; az_text(x + 66, m + 6, menu.v[i].title, t); az_hot((Rect){x, m - rh / 2, w, rh}, H_CHOICE, i, menu.v[i].title); } az_unclip();
}
static int me_layer(const char *art) { return cover(!strcmp(art, "me") ? me : art, false, NULL, NULL); }
void st_draw(float w, float h, float scale, double now, bool wide__, Rect safe) {
  (void)scale; W = w; H = h; wide = wide__; now_ = now; frame_no++; fading = false; top_ = wide ? 12 : safe.y; foot_ = h - safe.y - safe.h; az_on_text = typed; az_menu_picture = me_layer; az_hot_begin(); az_fill((Rect){0, 0, w, h}, 0, BLACK); label_of[0][0] = label_of[1][0] = 0;
  float Q = cl(player.at, 0, 1); Page *p = top_page(); int from = 0; bool hidden = ease(Q, .1f, .95f) >= 1; for (int i = 0; i < deep; i++) if (pages[i].in.at >= .97f) from = i; bool covered = hidden || (deep && pages[from].in.at >= .97f); float q = p ? cl(pages[0].in.at, 0, 1) : 0;
  if (!covered) {
    float a = 1 - ease(q, 0, .4f); if (searching()) { col_l = wide ? W / 2 - 330 : 0; col_r = wide ? W / 2 + 330 : W; results(&found, TOP() - list, TOP() - 76, H, a, H_FOUND, true); if (!found.n && a > .5f && all_found) words_at(W / 2, H * .36f, "No results"); } else if (wide) draw_flow(); else draw_wall(fmaxf(q, Q));
    if (a > .02f) { if (!wide || searching()) { az_behind(); az_edge((Rect){0, 0, w, TOP() - (wide ? 6 : 0)}, 10, fade(BLACK, .82f * a), 0, -1); } az_behind(); head_bar(a); }
  } else az_scene_skip();
  if (!hidden) { for (int i = from; i < deep; i++) if (pages[i].in.at > .001f) { if (i > from + 1) break; draw_page(i); } if (deep - from < 1) { az_scene_skip(); az_scene_skip(); } }
  if (!hidden) dock(BAR() * 1.4f * ease(Q, 0, .35f)); if (Q > .001f && play.status) draw_player();
  if (az_menu_is_open()) az_menu_draw(w, h, wide); draw_menu();
  float s = (float)(now - said_at); if (*said && s < 2.6f) { float a = ease(s, 0, .2f) * (1 - ease(s, 2.3f, 2.6f)); fading = true; TextStyle t = T(15, 600, fade(WHITE, a)); t.flags = TEXT_CENTER; t.max = W - 90; float tw = fminf(az_text_width(said, T(15, 600, WHITE)), W - 90), y = H - BAR() - 62; az_fill((Rect){W / 2 - tw / 2 - 20, y, tw + 40, 42}, 21, (Color){.17f, .17f, .18f, .96f * a}); az_text(W / 2, y + 26.5f, said, t); }
}

// ---- moving
static bool glide(float *at, float *v, float end, float dt) { bool on = false; if (fabsf(*v) > 4) { *at += *v * dt; *v *= expf(-2.1f * dt); on = true; } else *v = 0; float to = cl(*at, 0, end); if (fabsf(to - *at) > .1f) { *at += (to - *at) * (1 - expf(-14 * dt)); *v *= expf(-16 * dt); return true; } *at = to; return on; }
static void page_free(Page *p) { ask(ST_CLOSED, p->it.id, 0, 0); page_drop(p); }
static void hold(void);
bool st_step(float dt, double now) {
  now_ = now; bool on = false; if (!pinching) { Spring c = columns; on |= az_spring(&c, dt, .42f, .08f); if (c.at != columns.at) zoom_to(c.at); columns.speed = c.speed; }
  bool drag = f.down && f.pull; for (int i = 0; i < deep; i++) if (!(drag && i == deep - 1 && player.to == 0)) on |= az_spring(&pages[i].in, dt, .5f, pages[i].in.to > 0 ? .12f : 0); if (!(drag && player.to > 0)) on |= az_spring(&player, dt, .5f, player.to > 0 ? .12f : 0); while (deep && pages[deep - 1].in.to == 0 && pages[deep - 1].in.at < .003f) { page_free(pages + --deep); on = true; }
  on |= az_spring(&menu.in, dt, .36f, 0); if (!(f.down && side)) on |= az_spring(&flow, dt, .45f, .06f); on |= az_menu_step(dt); float to = 1; if (mode_in < to) { mode_in = fminf(1, mode_in + dt / .32f); on = true; }
  if (!f.down) { on |= glide(&scroll, &fling, wall_end(), dt); on |= glide(&list, &list_fling, searching() ? found_end() : wide ? flow_end() : 0, dt); Page *p = top_page(); if (p) on |= glide(&p->scroll, &p->fling, page_end(p), dt); on |= glide(&queue_scroll, &queue_fling, fmaxf(0, queue.n * 58 - H * .4f), dt); if (words.still > 0) words.still -= dt; }
  if (f.down && !f.moved && !f.long_) { if (now - f.t0 > HOLD / 1000.) { f.long_ = true; hold(); } on = true; } if (play.status == 1) { if (player.at > .5f) { spin -= dt * 3.4907f; on = true; } }
  return on || fading || pinching || f.scrub;
}
static void hold(void) { const AzHot h = f.on; const char *id = NULL; if (az_menu_is_open() || menu.in.to > 0) return; Page *p = top_page(); switch (h.what) { case H_ROW: { if (!p) p = middle(); if (p) ask(ST_HOLD_ROW, p->it.id, h.n, 0); break; } case H_ITEM: case H_FLOW: if (h.n < wall.n) id = wall.v[h.n].id; break; case H_FOUND: if (h.n < found.n) id = found.v[h.n].id; break; case H_MORE: if (p && h.n < p->more.n) id = p->more.v[h.n].id; break; case H_BAR: case H_COVER: ask(ST_HOLD_PLAYING, play.id, 0, 0); break; default: f.long_ = false; return; } if (id) ask(ST_HOLD_ITEM, id, 0, 0); ask(ST_FELT, "", 1, 0); }
static void to_mode(int m) { mode_in = 0; mode = mode == m ? 0 : m; if (mode) ask(mode == 1 ? ST_LYRICS : ST_QUEUE, play.id, 0, 0); queue_scroll = 0; }
static void act(AzHot h) {
  Page *p = top_page(); switch (h.what) {
    case H_SEARCH: if (!az_typing_is("search")) az_type("search", query, false); break; case H_CLEAR: az_type("search", "", false); typed("search", "", false); break; case H_ME: az_type_end(); ask(ST_SETTINGS, "", 0, 0); break;
    case H_ITEM: if (h.n < wall.n) { Cell c = cell_at(h.n); c.y -= scroll; open_item(wall.v + h.n, c, -(c.x - W / 2) / W * .5f, h.n); } break;
    case H_FLOW: if (h.n == (int)lroundf(flow.to)) { if (h.n < wall.n) ask(ST_PLAY_PAGE, wall.v[h.n].id, 0, 0); } else flow.to = h.n; break;
    case H_FOUND: case H_MORE: { const Items *v = h.what == H_FOUND ? &found : p ? &p->more : NULL; if (!v || h.n >= v->n) break; StItem it = v->v[h.n]; if (it.kind == ST_SONG) ask(ST_PLAY_ITEM, it.id, 0, 0); else { float y = h.what == H_FOUND ? TOP() - list + h.n * 76 + 38 : f.y; open_item(&it, (Cell){col_l + 48, y, 56}, .34f, -1); } break; }
    case H_BAR: if (play.status) { az_type_end(); mode = 0; player.to = 1; } break; case H_PLAY: ask(ST_TOGGLE, "", 0, 0); break; case H_NEXT: ask(ST_NEXT, "", 0, 0); break; case H_PREV: ask(ST_PREVIOUS, "", 0, 0); break;
    case H_ROW: if (!p) p = middle(); if (p) ask(ST_PLAY_ROW, p->it.id, h.n, 0); break; case H_P_PLAY: if (p) ask(ST_PLAY_PAGE, p->it.id, 0, 0); break; case H_P_SHUFFLE: if (p) ask(ST_PLAY_PAGE, p->it.id, 1, 0); break; case H_P_SAVE: if (p) ask(ST_SAVE, p->it.id, !p->head.saved, 0); break; case H_P_DOWN: if (p) ask(ST_DOWNLOAD, p->it.id, !(p->head.here || p->head.coming), 0); break; case H_P_PIN: if (p) ask(ST_PIN, p->it.id, !p->head.pinned, 0); break;
    case H_BACK: if (p) p->in.to = 0; break; case H_CLOSE: player.to = 0; break;
    case H_ADD: ask(ST_ADD, play.id, 0, 0); break; case H_LYRICS: case H_QUEUE: { int m = h.what == H_LYRICS ? 1 : 2; if (player.to > 0) to_mode(m); else if (play.status) { mode = 0; player.to = 1; to_mode(m); mode_in = 1; } break; } case H_WHO: case H_COVER: ask(ST_HOLD_PLAYING, play.id, h.what == H_WHO, 1); break; case H_LINE: if (h.n < words.n) { ask(ST_SEEK, "", (int)(words.v[h.n].at * 1000), 0); words.still = 0; } break; case H_JUMP: ask(ST_JUMP, "", h.n, 0); break; case H_OUT: ask(ST_TAKE_OUT, "", h.n, 0); break;
    case H_SHUFFLE: ask(ST_SHUFFLE, "", !play.shuffle, 0); break; case H_REPEAT: ask(ST_REPEAT, "", !play.repeat, 0); break; case H_CHOICE: if (h.n < menu.n) { char id[256]; snprintf(id, sizeof id, "%s", menu.v[h.n].id); menu.in.to = 0; ask(ST_CHOSE, id, 0, 0); } break; case H_AWAY: menu.in.to = 0; break; default: if (az_typing()) az_type_end(); else if (wide && player.to == 0 && p && h.what == H_NONE) {} break;
  }
}
void st_touch(int phase, float x, float y, double t) {
  if (az_menu_is_open() && menu.in.to == 0) { az_menu_touch(phase == 3 ? 2 : phase, x, y, t); return; }
  if (phase == 0) { const AzHot *h = az_hot_at(x, y); f = (typeof(f)){.down = true, .x0 = x, .y0 = y, .x = x, .y = y, .last = y, .t0 = t, .t1 = t, .on = h ? *h : (AzHot){}}; fling = list_fling = queue_fling = 0; if (top_page()) top_page()->fling = 0; side = 0; if (f.on.what == H_SCRUB) { f.scrub = true; f.scrub_at = cl((x - f.on.r.x) / f.on.r.w, 0, 1); } return; }
  if (!f.down) return; float d = y - f.last, dx = x - f.x, dt = fmaxf((float)(t - f.t1), .001f); if (hypotf(x - f.x0, y - f.y0) > 8 && !f.moved && !f.long_) { f.moved = true; if (wide && !searching() && player.to == 0 && fabsf(x - f.x0) > fabsf(y - f.y0) && f.y0 < H * .58f) side = 1; }
  Page *p = top_page(); bool in_player = player.to > 0;
  if (f.scrub) { f.scrub_at = cl((x - f.on.r.x) / f.on.r.w, 0, 1); if (phase >= 2) { if (phase == 2) { float s = f.scrub_at * play.total; play.seconds = s; play.at = now_; ask(ST_SEEK, "", (int)(s * 1000), 0); } f.scrub = f.down = false; } f.x = x; return; }
  if (phase == 1 && f.moved && wide && !side) { f.x = x; f.last = y; f.t1 = t; return; }   // a mouse scrolls with its wheel; only the flow is dragged
  if (phase == 1 && f.moved) {
    f.speed = f.speed * .4f + d / dt * .6f; if (menu.in.to > 0) menu.scroll = cl(menu.scroll - d, 0, fmaxf(0, menu.n * 52 + 52 - H * .7f)); else if (side) { flow.at = cl(flow.at - dx / 140, -.3f, wall.n - .7f); flow.speed = -dx / dt / 140; }
    else if (in_player) { bool over = mode && f.y0 > top_ + 90 && f.y0 < H - 280; if (over && mode == 1) { words.scroll -= d; words.still = 3; if (words.scroll < -30 && d > 0) f.pull = true; } else if (over) { if (queue_scroll > 0 || d < 0) { queue_scroll -= d; queue_fling = -f.speed; } else f.pull = true; } else f.pull = true; if (f.pull) { player.at = cl(player.at - d / 520, 0, 1); player.speed = 0; } }
    else if (p) { if (!f.pull && (d < 0 || p->scroll > 0)) { p->scroll = fminf(p->scroll - d, page_end(p) + 60); p->fling = -f.speed; if (p->scroll < 0) { f.pull = true; p->scroll = 0; } } else { f.pull = true; p->fling = 0; p->in.at = cl(p->in.at - d / 520, 0, 1); p->in.speed = 0; } }
    else { if (az_typing()) az_type_end(); float *at = searching() || wide ? &list : &scroll, *v = searching() || wide ? &list_fling : &fling, end = searching() ? found_end() : wide ? flow_end() : wall_end(); *at -= d * (*at < 0 || *at > end ? .4f : 1); *v = -f.speed; }
  }
  f.x = x; f.y = y; f.last = y; f.t1 = t; if (phase < 2) return; f.down = false;
  if (f.moved || f.long_ || phase == 3) { if (side) { flow.to = cl(roundf(flow.at + flow.speed * .22f), 0, fmaxf(0, wall.n - 1)); side = 0; } if (f.pull) { Spring *s = in_player ? &player : p ? &p->in : NULL; if (s && (s->at < .84f || f.speed > 500)) { s->to = 0; s->speed = -fminf(f.speed / 520, 4); } } f.pull = false; if (!in_player && !p && !wide && f.moved && scroll < -44 && !searching()) { az_type("search", query, false); fling = 0; } return; }
  const AzHot *h = az_hot_at(x, y); if (h && h->what == f.on.what && h->n == f.on.n) act(*h);
}
void st_pinch(int phase, float scale, float x, float y) {
  if (wide || deep || player.to > 0 || searching() || az_menu_is_open()) return; if (phase == 0) { began = columns.at; held = nearest(x, y); pinching = true; pinch_y = y; f.down = false; fling = 0; return; } if (!pinching) return;
  float c = began / fmaxf(scale, .05f); if (c < 1) c = 1 - (1 - c) * .2f; if (c > 6) c = 6 + (c - 6) * .2f; zoom_to(fmaxf(c, .9f)); scroll -= y - pinch_y; pinch_y = y; columns.speed = 0; if (phase == 2) { pinching = false; columns.to = cl(roundf(columns.at), 1, 6); }
}
void st_wheel(float dx, float dy, float x, float y) {
  (void)x; if (menu.in.to > 0) { menu.scroll = cl(menu.scroll + dy, 0, fmaxf(0, menu.n * 52 + 52 - H * .7f)); return; } if (az_menu_is_open()) { az_menu_scroll(dy); return; } if (player.to > 0) { if (mode == 1) { words.scroll += dy; words.still = 3; } else if (mode == 2) queue_scroll = cl(queue_scroll + dy, 0, fmaxf(0, queue.n * 58 - H * .4f)); return; }
  Page *p = top_page(); if (p) { p->scroll = cl(p->scroll + dy, 0, page_end(p)); return; } if (searching()) { list = cl(list + dy, 0, found_end()); return; } if (!wide) { scroll = cl(scroll + dy, 0, wall_end()); return; }
  float fh = cl(H * .58f, 380, 620), d = fabsf(dx) > fabsf(dy) ? dx : dy; if (y < fh) { static float left; left += d / 90; float to = cl(roundf(flow.to + left), 0, fmaxf(0, wall.n - 1)); if (to != flow.to) { left = 0; flow.to = to; } } else list = cl(list + dy, 0, flow_end());
}
void st_pointer(float x, float y) { px = x; py = y; }
void st_secondary(float x, float y) { const AzHot *h = az_hot_at(x, y); if (!h || az_menu_is_open() || menu.in.to > 0) return; f = (typeof(f)){.on = *h, .long_ = true}; hold(); f = (typeof(f)){}; }
void st_connect(void (*a)(int, const char *, int, float), void (*p)(const char *, int, int), void (*page)(const char *), void (*did)(const char *, const char *, bool, const char *)) { st_ask = a; st_picture = p; az_menu_ask = page; az_menu_did = did; }
bool st_key(int k) {
  if (k == 27) { if (menu.in.to > 0) menu.in.to = 0; else if (az_menu_is_open()) az_menu_close(); else if (player.to > 0) player.to = 0; else if (deep) pages[deep - 1].in.to = 0; else if (searching() || az_typing()) { typed("search", "", false); az_type("search", "", false); az_type_end(); } else return false; return true; } if (az_typing()) return false;
  if (k == 'l' || k == 'r') { if (wide && !deep && !searching() && player.to == 0) { flow.to = cl(roundf(flow.to) + (k == 'r' ? 1 : -1), 0, fmaxf(0, wall.n - 1)); return true; } return false; } if (k == '\n' && wide && wall.n && !deep && player.to == 0) { ask(ST_PLAY_PAGE, wall.v[(int)lroundf(flow.to)].id, 0, 0); return true; } return false;
}
