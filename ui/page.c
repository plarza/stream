// A page: an album, a playlist, an artist, a podcast. It comes out of the cover that was touched, and goes back into it.
#include "app.h"

enum { DEEP = 16 };
typedef struct {
  StreamItem it;
  char *words;
  Feed *feed;
  Spot from;
  Spring in;
  Held held;
  AzScroll scroll;
  double chosen_at, found_at;
  float found_from;                                           // where it stood when a song was looked for
  int chosen;                                                 // of what is under its songs, by the arrow keys: and one more than it
} Page;
static Page pages[DEEP];
static int deep;

int pages_open(void) { return deep; }
static Page *staying(void) {                                  // the uppermost that isn't sliding away
  for (int i = deep; i--;)
    if (pages[i].in.to > 0) return pages + i;
  return NULL;
}
bool page_is_open(void) { return staying(); }
int pages_staying(void) {
  int n = 0;
  for (int i = 0; i < deep; i++) n += pages[i].in.to > 0;
  return n;
}
const char *page_name(int i) { return i < deep && pages[i].in.to > 0 ? *pages[i].it.title ? pages[i].it.title : " " : NULL; }
Feed *page_keyed(void) { return page_is_open() ? staying()->feed : NULL; }
float page_in(int i) { return i >= deep ? 0 : on.wide || held_far(&pages[i].held) < .001f ? pages[i].in.at : fminf(pages[i].in.at, .98f); }
static bool in_hand(const Page *p) { return held_far(&p->held) > .001f; }
float page_over(int i) { return i < deep && !(az_still && !in_hand(pages + i)) ? clampf(pages[i].in.at, 0, 1) * (1 - held_far(&pages[i].held)) : 0; }
bool page_is_out(StreamId id) {
  if (az_still) return false;
  for (int i = 0; i < deep; i++)
    if (pages[i].it.id == id && pages[i].in.at > .002f) return true;
  return false;
}
Feed *page_feed(void) { return page_is_open() ? staying()->feed : NULL; }
static bool pulled;                                           // the finger has the page, not what's on it
static void drop(Page *p);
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
  Page *t = staying();
  if (t && t->it.id == it->id) return;
  pulled = false;
  if (deep && top()->it.id == it->id) {                       // on its way back: it turns round
    top()->in.to = 1;
    return;
  }
  if (deep == DEEP) {                                         // the one opened first is let go of
    drop(pages);
    az_scroll_forget(pages, sizeof pages);
    memmove(pages, pages + 1, (DEEP - 1) * sizeof *pages);
    pages[--deep] = (Page){};
  }
  Page *p = pages + deep++;
  *p = (Page){.from = from, .in = {.to = 1}, .feed = feed(it->id)};
  p->it = copied(it, &p->words);
  feed_keep(p->feed);
}

static void find_end(void) {                                  // the keyboard goes with the page it was for
  if (az_typing_is("find")) az_type_end();
}
void pages_back(void) {
  pulled = false;
  find_end();
  for (int i = deep; i--;) pages[i].in.to = 0;
}
void page_back(void) {
  pulled = false;
  find_end();
  for (int i = deep; i--;)
    if (pages[i].in.to > 0) {
      pages[i].in.to = 0;
      return;
    }
}

void page_find_end(void) {
  Page *p = staying();
  if (!p) return;
  feed_find(p->feed, "");
  find_end();
  if (p->scroll.by_hand < p->found_at) az_scroll_to(&p->scroll, p->found_from);
}

static bool has_record(const Page *p) { return p->it.kind == STREAM_ALBUM || p->it.kind == STREAM_PLAYLIST; }

// ---- its measures

static const float SIDE = 22;
static bool of_artist(const Page *p) { return p->it.kind == STREAM_ARTIST; }
static bool is_uploads(const Page *p) { return p->it.id == stream_id(LIST_UPLOADS); }
static bool is_downloaded(const Page *p) { return p->it.id == stream_id(LIST_DOWNLOADED); }
static float cover_size(const Page *p) {
  if (on.wide) return clampf(fminf(on.page * .25f, on.h - dock_height() - 400), 180, 380);
  return has_record(p) ? on.w * .62f : on.w * .66f;
}
static float cover_top(const Page *p) { return on.wide ? 78 : on.top + (p->it.kind == STREAM_PLAYLIST ? 50 : 34); }   // under a stack's top
static const char *by_of(const Page *p) { return p->feed->page && p->feed->page->by.name && *p->feed->page->by.name && strcmp(p->feed->page->by.name, "Unknown Artist") ? p->feed->page->by.name : NULL; }
static float to_actions(const Page *p) { return by_of(p) ? 84 : 66; }   // from the foot of its name
static float column(void) { return on.wide ? 44 + cover_size(&(Page){}) * 1.46f + 20 : 0; }   // past the record
static float text_width(void) { return (on.wide ? column() - 44 : on.w) - SIDE * 2; }
static float left_edge(void) { return SIDE + (on.wide ? 22 : 0); }
static float title_size(const char *s) {   // a long name is set smaller, so that it still fits on two lines
  float size = on.wide ? 32 : 30;
  while (size > 21 && paragraph(0, 0, text_width(), s, display(size, 1), 1, false) > 2) size -= 1;
  return size;
}

// ---- under its buttons: how its downloads go, what they sound like, where else it is kept, what is said about it

static void time_left(char out[48], float seconds) {
  if (seconds < 60) snprintf(out, 48, "less than a minute left");
  else if (seconds < 3600) snprintf(out, 48, "about %d min left", (int)roundf(seconds / 60));
  else snprintf(out, 48, "about %d hr %d min left", (int)seconds / 3600, (int)seconds % 3600 / 60);
}

static float notes(const Page *p, float x, float y, float alpha, bool draw) {
  const StreamPage *page = p->feed->page;
  if (!page) return 0;
  float at = y, w = text_width();
  TextStyle quiet = type(13, 460, .56f * alpha);
  if (page->coming && page->can_download) {
    const StreamDownloads *d = stream_downloads(core);
    char line[160], left[48] = "";
    float part = d && d->current && d->current == page->current ? d->progress : 0;
    if (d && d->seconds_left) {                               // the whole run's time, as much of it as these songs are
      float all = fmaxf((float)d->total - d->done - d->progress, .01f);
      time_left(left, d->seconds_left * clampf((page->coming - part) / all, 0, 1));
    }
    uint32_t now = page->downloaded + 1 > page->can_download ? page->can_download : page->downloaded + 1;
    snprintf(line, sizeof line, "Downloading %u of %u%s%s", now, page->can_download, *left ? ", " : "", left);
    if (draw) {
      az_text(x, at + 13, line, within(quiet, w));
      az_fill((Rect){x, at + 24, w, 3}, 1.5f, fade(WHITE, .14f * alpha));
      az_fill((Rect){x, at + 24, fmaxf(3, w * clampf((page->downloaded + part) / page->can_download, 0, 1)), 3}, 1.5f, fade(WHITE, .9f * alpha));
    }
    stream_release(d);
    at += 42;
  }
  char line[256] = "";
  const char *problem = NULL;
  if (page->quality && *page->quality && !of_artist(p)) snprintf(line, sizeof line, "%s", page->quality);
  for (uint32_t i = 0; page->yours && i < page->copy_count; i++) {
    const StreamCopy *c = page->copies + i;
    if (!c->on) continue;
    const char *name = c->service == STREAM_SPOTIFY ? "Spotify" : "SoundCloud";
    size_t n = strlen(line);
    if (c->found < c->total) snprintf(line + n, sizeof line - n, "%sOn %s, %u of %u", n ? "  ·  " : "", name, c->found, c->total);
    else snprintf(line + n, sizeof line - n, "%sOn %s", n ? "  ·  " : "", name);
    if (c->problem) problem = c->problem;
  }
  if (*line) {
    if (draw) az_text(x, at + 13, line, within(quiet, w));
    at += 26;
  }
  if (problem) {
    if (draw) az_text(x, at + 13, problem, within((TextStyle){.size = 13, .weight = 500, .color = fade(RED, alpha)}, w));
    at += 26;
  }
  if (page->description && *page->description && !of_artist(p)) {
    TextStyle t = type(13.5f, 430, .56f * alpha);
    float high = paragraph(0, 0, w, page->description, t, 19, false), most = p->feed->all ? high : fminf(high, 57);
    if (draw) {
      az_clip((Rect){x, at, w + 4, most + 4});
      paragraph(x, at + 14, w, page->description, t, 19, true);
      az_unclip();
      if (high > 57) az_text(x, at + most + 18, p->feed->all ? "Less" : "More", type(13.5f, 620, (az_under_mouse(H_BIO, 0) ? 1 : .8f - .4f * az_press(H_BIO, 0)) * alpha));
      if (high > 57 && alpha > .9f) az_hot((Rect){x, at, w, most + 24}, H_BIO, 0, p->feed->all ? "Less" : "More");
    }
    at += most + (high > most + 1 ? 30 : 12);
  }
  return at - y;
}

static const char *title_of(const Page *p) { return p->feed->page && *p->feed->page->item.title ? p->feed->page->item.title : p->it.title; }   // it may have another name by now
static float head_end(const Page *p) {
  float t = title_size(title_of(p));
  return cover_top(p) + cover_size(p) + 26 + paragraph(0, 0, text_width(), title_of(p), display(t, 1), t * 1.12f, false) + to_actions(p) + 46 + notes(p, 0, 0, 1, false);
}

// ---- above its songs: a field, or what kind of things to show, or what is on its way

static StreamShelf *upload_shelf;
static int upload_part;
static const StreamItems *upload_items;
static uint64_t upload_at;
static StreamItems uploads_of(int part) {
  if (upload_part != part) {
    stream_shelf_close(upload_shelf);
    stream_release(upload_items);
    upload_items = NULL;
    upload_shelf = stream_shelf_open(core, part == 1 ? STREAM_UPLOADED_ALBUMS : STREAM_UPLOADED_ARTISTS, NULL);
    upload_part = part;
  }
  uint64_t at = stream_shelf_generation(upload_shelf);
  if (at != upload_at || !upload_items) {
    upload_at = at;
    stream_release(upload_items);
    upload_items = stream_shelf(upload_shelf);
  }
  return upload_items ? *upload_items : (StreamItems){};
}

static StreamSongs *coming_songs;                             // the first few on their way, by name
static uint64_t coming_at;
enum { COMING = 8 };
static const StreamDownloads *coming(void) { return stream_downloads(core); }
static float coming_height(void) {
  const StreamDownloads *d = coming();
  int n = d && d->total ? (int)d->queued_count + (d->current != 0) : 0;
  stream_release(d);
  return n ? 72 + (n < COMING ? n : COMING) * 52 + (n > COMING ? 26 : 0) + 14 : 0;
}
static void draw_coming(float x, float w, float y, float alpha) {
  const StreamDownloads *d = coming();
  if (!d || !d->total) return stream_release(d);
  uint64_t at = stream_generation(core, STREAM_DOWNLOADS);
  if (at != coming_at || !coming_songs) {
    static StreamId ids[COMING], was[COMING];
    int n = 0;
    memset(ids, 0, sizeof ids);
    if (d->current) ids[n++] = d->current;
    for (uint32_t i = 0; i < d->queued_count && n < COMING; i++) ids[n++] = d->queued[i];
    if (memcmp(ids, was, sizeof ids) || !coming_songs) {
      stream_songs_close(coming_songs);
      coming_songs = stream_songs_open(core, stream_these(ids, n), (StreamOrder){});
      memcpy(was, ids, sizeof ids);
    }
    coming_at = at;
  }
  char line[160], left[48] = "";
  snprintf(line, sizeof line, "Downloading %u of %u", d->done + 1 > d->total ? d->total : d->done + 1, d->total);
  az_text(x, y + 20, line, display(17, alpha));
  if (d->seconds_left) time_left(left, d->seconds_left);
  az_text(x + w - 60, y + 20, left, at_right(type(13, 450, .5f * alpha)));
  Rect stop = {x + w - 48, y + 2, 48, 28};
  az_text(x + w, y + 20, "Stop", at_right(type(14, 600, (az_over(stop) ? 1 : .8f) * alpha)));
  if (alpha > .9f) az_hot(stop, H_STOP_DOWNLOADS, 0, "Stop");
  az_fill((Rect){x, y + 36, w, 4}, 2, fade(WHITE, .14f * alpha));
  az_fill((Rect){x, y + 36, fmaxf(4, w * clampf((d->done + d->progress) / d->total, 0, 1)), 4}, 2, fade(WHITE, .92f * alpha));
  const StreamRows *rows = stream_songs(coming_songs);
  for (uint32_t i = 0; rows && i < rows->count && i < COMING; i++) {
    const StreamTrack *t = rows->rows[i].track;
    float m = y + 72 + i * 52, a = t->id == d->current ? alpha : .5f * alpha;
    cover_flat((Rect){x, m - 20, 40, 40}, 4, art_of_song(t), a, AZ_NOTE);
    az_text(x + 54, m - 2, t->title, within(type(15, 520, a), w - 120));
    az_text(x + 54, m + 15, who(t), within(type(13, 430, .6f * a), w - 120));
  }
  int more = (int)d->queued_count + (d->current != 0) - COMING;
  if (more > 0) {
    snprintf(line, sizeof line, "and %d more", more);
    az_text(x, y + 72 + COMING * 52 - 6, line, type(13.5f, 450, .5f * alpha));
  }
  stream_release(rows);
  stream_release(d);
}

static const char *const PARTS[] = {"Songs", "Albums", "Artists"}, *const RELEASES[] = {"All", "Albums", "Singles", "EPs"};
static int pill_of(StreamReleaseKind k) { return k == STREAM_RELEASE_SINGLE ? 2 : k == STREAM_RELEASE_EP ? 3 : 1; }

static float pills(const char *const *names, int n, unsigned has, int now, float x, float y, float alpha) {
  for (int i = 0; i < n; i++) {
    if (!(has >> i & 1)) continue;
    TextStyle t = type(14, 560, (i == now ? 1 : .55f) * alpha);
    float w = az_text_width(names[i], t) + 26;
    Rect r = {x, y, w, 32};
    float in = fmaxf(az_over(r) ? .07f : 0, .10f * az_press(H_PILL, i));
    if (i == now || in > 0) az_fill(r, 16, fade(WHITE, ((i == now ? .16f : 0) + in) * alpha));
    az_text(x + 13, y + 21, names[i], t);
    if (alpha > .9f) az_hot(r, H_PILL, i, names[i]);
    x += w + 4;
  }
  return x;
}

static bool finding(const Page *p) { return *p->feed->find || (p == staying() && az_typing_is("find")); }
// What an artist brought out in the last weeks stands over their songs.
static const float NEWEST = 84;
static const StreamRelease *newest(const Page *p) {
  const StreamPage *page = p->feed->page;
  if (!of_artist(p) || !page || !page->release_count) return NULL;
  char since[16];
  time_t then = time(NULL) - 32 * 86400;
  struct tm day;
  strftime(since, sizeof since, "%Y-%m-%d", localtime_r(&then, &day));
  return page->releases[0].date && strcmp(page->releases[0].date, since) >= 0 ? page->releases : NULL;
}
static bool grid_only(const Page *p) { return is_uploads(p) && p->feed->part; }
static float band_height(const Page *p) {
  return (is_uploads(p) || finding(p) ? 48 : 0) + (is_downloaded(p) && !finding(p) ? coming_height() : 0) + (newest(p) ? NEWEST : 0) + (of_artist(p) && feed_count(p->feed) ? 40 : 0);
}
static void draw_band(const Page *p, float x, float w, float y, float alpha) {
  if (is_uploads(p)) {
    pills(PARTS, 3, 7, p->feed->part, x - 6, y + 4, alpha);
    if (finding(p)) x += 250, w -= 250;
  }
  if (finding(p) && w > 60) {
    bool typing = az_typing_is("find");
    Rect r = {x, y + 3, fminf(w, 420), 36};
    az_fill(r, 18, fade(WHITE, .10f * alpha));
    az_icon(AZ_SEARCH, x + 19, y + 21, 13, fade(WHITE, .6f * alpha));
    if (!typing || !*p->feed->find) az_text(x + 35, y + 26.5f, *p->feed->find ? p->feed->find : "Find", within(type(15, 480, (*p->feed->find ? 1 : .45f) * alpha), r.w - 76));
    if (typing) az_field(x + 35, y + 26.5f, p->feed->find, within(type(15, 480, alpha), r.w - 76));
    az_icon(AZ_CLEAR, r.x + r.w - 19, y + 21, 11 * (1 - .2f * az_press(H_FIND_END, 0)), fade(WHITE, (az_under_mouse(H_FIND_END, 0) ? 1 : .6f) * alpha));
    az_hot(r, H_FIND, 0, "Find");
    az_hot((Rect){r.x + r.w - 44, r.y - 4, 44, 44}, H_FIND_END, 0, "Close");
  } else if (is_downloaded(p)) draw_coming(x, w, y + 4, alpha);
  const StreamRelease *new_ = newest(p);
  if (new_) {
    static const char *const kinds_[] = {"Album", "Single", "EP", "Compilation"};
    char when[32], line[64];
    Rect r = {x - 10, y + 2, w + 20, NEWEST - 14};
    float in = az_press(H_NEWEST, 0);
    if (in > 0 || az_over(r)) az_fill(r, 14, fade(WHITE, fmaxf(az_over(r) ? .06f : 0, .11f * in) * alpha));
    cover_flat((Rect){x, y + 9, 56, 56}, 4, art_of(&new_->item), alpha, AZ_DISC);
    day_text(when, new_->date);
    snprintf(line, sizeof line, "%s  ·  %s", when, kinds_[new_->kind]);
    az_text(x + 70, y + 34, new_->item.title, within(type(16.5f, 600, alpha), w - 110));
    az_text(x + 70, y + 53, line, within(type(13.5f, 430, .56f * alpha), w - 110));
    az_icon(AZ_RIGHT, x + w - 6, y + 37, 11, fade(WHITE, .3f * alpha));
    if (alpha > .9f) az_hot(r, H_NEWEST, 0, kept(new_->item.title));
    y += NEWEST;
  }
  if (of_artist(p) && feed_count(p->feed)) az_text(x, y + 24, "Popular", display(19, alpha));
}

// ---- covers under its songs: an artist's records, the albums your files make up

static int release_columns(void) { return on.wide ? (int)clampf((on.page - column()) / 190, 2, 8) : 2; }
static float release_size(void) {
  float w = on.wide ? on.page - column() - 48 : on.w - SIDE * 2, gap = 16;
  int n = release_columns();
  return (w - gap * (n - 1)) / n;
}
static int releases(const Page *p) {
  const StreamPage *page = p->feed->page;
  if (grid_only(p)) return (int)uploads_of(p->feed->part).count;
  int n = 0;
  for (uint32_t i = 0; page && i < page->release_count; i++) n += !p->feed->part || pill_of(page->releases[i].kind) == p->feed->part;
  return n;
}
static const StreamItem *release(const Page *p, int n) {
  if (n < 0) return NULL;
  if (grid_only(p)) return n < (int)uploads_of(p->feed->part).count ? uploads_of(p->feed->part).items + n : NULL;
  const StreamPage *page = p->feed->page;
  for (uint32_t i = 0; page && i < page->release_count; i++)
    if (!p->feed->part || pill_of(page->releases[i].kind) == p->feed->part)
      if (!n--) return &page->releases[i].item;
  return NULL;
}
static unsigned kinds(const Page *p) {
  unsigned has = 1;
  const StreamPage *page = p->feed->page;
  for (uint32_t i = 0; page && i < page->release_count; i++) has |= 1u << pill_of(page->releases[i].kind);
  return has;
}
static float releases_top(const Page *p) { return grid_only(p) ? 8 : __builtin_popcount(kinds(p)) > 2 ? 94 : 54; }
static float releases_height(const Page *p) {
  int n = releases(p), c = release_columns();
  bool any = grid_only(p) ? n : p->feed->page && p->feed->page->release_count;
  return any ? releases_top(p) + (n + c - 1) / c * (release_size() + 58) : 0;
}

static float songs_width(void) { return on.wide ? on.page - column() - 24 : on.w; }
static float songs_height(const Page *p) { return grid_only(p) ? 0 : feed_count(p->feed) * row_height(row_look(p->feed, songs_width())); }
static float list_top(const Page *p) { return (on.wide ? 64 : head_end(p)) + band_height(p) + (on.wide && !grid_only(p) && row_look(p->feed, songs_width()) == ROW_TABLE ? 28 : on.wide ? 8 : 0); }

// ---- about an artist: what is said, and Spotify's numbers

static void number_text(char out[32], uint64_t n) {
  char plain[24];
  int len = snprintf(plain, sizeof plain, "%llu", (unsigned long long)n), at = 0;
  for (int i = 0; i < len; i++) {
    if (i && (len - i) % 3 == 0) out[at++] = ',';
    out[at++] = plain[i];
  }
  out[at] = 0;
}
static float about(const Page *p, float x, float w, float y, float alpha, bool draw) {
  const StreamArtist *a = p->feed->page ? p->feed->page->artist : NULL;
  if (!a || (!a->biography && !a->monthly_listeners && !a->city_count)) return 0;
  float at = y + 18;
  w = fminf(w, 720);
  if (draw) az_text(x, at + 20, "About", display(19, alpha));
  at += 36;
  if (a->biography && *a->biography) {
    TextStyle t = type(15, 430, .66f * alpha);
    float high = paragraph(0, 0, w, a->biography, t, 22, false), most = p->feed->all ? high : fminf(high, 88);
    if (draw) {
      az_clip((Rect){x, at, w + 4, most + 4});
      paragraph(x, at + 16, w, a->biography, t, 22, true);
      az_unclip();
      if (high > 88) az_text(x, at + most + 20, p->feed->all ? "Less" : "More", type(14, 620, (az_under_mouse(H_BIO, 0) ? 1 : .8f - .4f * az_press(H_BIO, 0)) * alpha));
      if (high > 88 && alpha > .9f) az_hot((Rect){x, at, w, most + 28}, H_BIO, 0, p->feed->all ? "Less" : "More");
    }
    at += most + (high > most + 1 ? 40 : 18);
  }
  struct { const char *name; uint64_t n; } said_[] = {{"Monthly listeners", a->monthly_listeners}, {"Followers", a->followers}, {"In the world", a->world_rank}};
  float sx = x;
  bool any = false;
  for (int i = 0; i < 3; i++) {
    if (!said_[i].n) continue;
    any = true;
    char n[32], text[34];
    number_text(n, said_[i].n);
    snprintf(text, sizeof text, "%s%s", i == 2 ? "#" : "", n);
    float wide = az_text_width(text, numbers(type(19, 640, 1)));
    if (draw) {
      az_text(sx, at + 20, text, numbers(type(19, 640, alpha)));
      az_text(sx, at + 38, said_[i].name, type(12.5f, 450, .5f * alpha));
    }
    sx += fmaxf(wide, az_text_width(said_[i].name, type(12.5f, 450, 1))) + 32;
  }
  if (any) at += 56;
  if (a->city_count) {
    if (draw) az_text(x, at + 18, "Top cities", type(14.5f, 620, .95f * alpha));
    at += 28;
    for (uint32_t i = 0; i < a->city_count && i < 5; i++, at += 26) {
      if (!draw) continue;
      char place[160], n[32];
      snprintf(place, sizeof place, *a->cities[i].country ? "%s, %s" : "%s", a->cities[i].city, a->cities[i].country);
      number_text(n, a->cities[i].listeners);
      az_text(x, at + 16, place, within(type(14.5f, 450, .85f * alpha), w - 120));
      az_text(x + w, at + 16, n, at_right(numbers(type(14, 430, .5f * alpha))));
    }
  }
  return at - y + 12;
}

static float end(const Page *p) {
  float foot = dock_height() ? dock_height() : on.foot;
  float least = finding(p) && !on.wide ? head_end(p) - on.top - 70 : 0;   // the field stays above the keyboard, however little is found
  return fmaxf(least, list_top(p) + songs_height(p) + releases_height(p) + about(p, 0, songs_width() - 40, 0, 1, false) + 28 + foot - on.h);
}

// ---- drawing

bool plays_from(StreamId id, bool *now) {
  const StreamPlayer *p = stream_player(core);
  bool yes = p && p->track && (p->context_id == id || p->track->id == id || (!p->context_id && p->track->album_id == id));
  if (now) *now = yes && p->status == STREAM_PLAYING;
  stream_release(p);
  return yes;
}

void head_actions(Feed *f, float x, float y, float alpha) {
  bool playing;
  plays_from(f->id, &playing);
  Rect play = {x, y - 22, 104, 44};
  if (f->editing) {
    az_fill(play, 22, fade(WHITE, (.94f - .24f * az_press(H_DONE, 0) + (az_over(play) ? .06f : 0)) * alpha));
    az_text(x + 52, y + 5.5f, "Done", in_middle((TextStyle){.size = 15.5f, .weight = 640, .color = fade(BLACK, alpha)}));
    if (alpha > .5f) az_hot(play, H_DONE, 0, "Done");
    return;
  }
  az_fill(play, 22, fade(WHITE, (.94f - .24f * az_press(H_PLAY, 0) + (az_over(play) ? .06f : 0)) * alpha));
  az_icon(playing ? AZ_PAUSE : AZ_PLAY, x + 28, y, 15, fade(BLACK, alpha));
  az_text(x + 43, y + 5.5f, playing ? "Pause" : "Play", (TextStyle){.size = 15.5f, .weight = 640, .color = fade(BLACK, alpha)});
  if (alpha > .5f) az_hot(play, H_PLAY, 0, playing ? "Pause" : "Play");
  const StreamPage *p = f->page;
  struct { AzIcon icon; int what; const char *name; bool lit; } all[8];
  int n = 0;
  bool show = p && p->item.kind == STREAM_SHOW, artist = p && p->item.kind == STREAM_ARTIST, album = p && p->item.kind == STREAM_ALBUM;
#define PUT(...) all[n++] = (typeof(*all)){__VA_ARGS__}
  if (!show) PUT(AZ_SHUFFLE, H_PLAY_SHUFFLED, "Shuffle", false);
  if (p && p->can_download && !artist && !show) {
    bool here = p->downloaded >= p->can_download;
    PUT(p->coming ? AZ_STOP : here ? AZ_SAVED : AZ_SAVE, H_DOWNLOAD, p->coming ? "Stop downloading" : here ? "Remove download" : "Download", here || p->coming);
  }
  bool saves = p && !p->yours && p->item.source != STREAM_LOCAL && !(artist && p->item.source != STREAM_SPOTIFY);
  if (saves && !artist) PUT(p->saved ? AZ_CHECK : AZ_PLUS, H_SAVE, p->saved ? "In your library" : "Add to library", p->saved);
  bool finds = !album && !artist && !show;
  if (finds) PUT(AZ_SEARCH, H_FIND, "Find", *f->find != 0);
  if (p && (on.wide ? n < 5 || text_width() > 330 : !finds || !saves)) {   // it is in the menu too, where there is no room
    bool pinned = stream_is_pinned(core, f->id);
    PUT(pinned ? AZ_PIN : AZ_PINS, H_PIN, pinned ? "Unpin" : "Pin", pinned);
  }
  PUT(p ? AZ_MORE : AZ_SORT, H_MORE, p ? "More" : "Sort", false);
#undef PUT
  float room_ = text_width() - 104 - 10;
  x += 104;
  if (saves && artist) {                                      // a word: what it does isn't to be guessed
    const char *name = p->saved ? "Following" : "Follow";
    float wide = az_text_width(name, type(15.5f, 620, 1)) + 40;
    Rect r = {x + 10, y - 22, wide, 44};
    az_fill(r, 22, fade(WHITE, (p->saved ? .10f + .08f * az_over(r) : .18f + .08f * az_over(r) + .10f * az_press(H_SAVE, 0)) * alpha));
    az_text(r.x + wide / 2, y + 5.5f, name, in_middle(type(15.5f, 620, (p->saved ? .72f : 1) * alpha)));
    if (alpha > .5f) az_hot(r, H_SAVE, 0, name);
    x += wide + 10;
    room_ -= wide + 10;
  }
  float step = fminf(46, (room_ - 14) / fmaxf(n - 1, 1) - 1);
  while (n > 1 && step < 30) {                                // what there is no room for is in the menu
    all[n - 2] = all[n - 1];
    n--;
    step = fminf(46, (room_ - 14) / fmaxf(n - 1, 1) - 1);
  }
  x += 30;
  for (int i = 0; i < n; i++) button_in(clampf(step, 36, 44), all[i].icon, x + i * step, y, 17, fade(WHITE, (all[i].lit ? 1 : .66f) * alpha), all[i].what, all[i].name);
}

void table_head(const Feed *f, float x, float y, float w, float alpha) {
  static const char *names[] = {"", "Title", "Artist", "Album", "Time"};
  float left = x + 20 + 46, right = x + w - 20 - 52, room_ = right - left;
  float at[] = {0, left, left + room_ * .42f, left + room_ * .70f, x + w - 20};
  for (int s = STREAM_BY_TITLE; s <= STREAM_BY_LENGTH; s++) {
    bool on_ = f->sort == s;
    TextStyle t = type(12.5f, on_ ? 620 : 480, (on_ ? .9f : az_under_mouse(H_SORT, s) ? .85f : .46f) * alpha);
    if (on_ && az_under_mouse(H_SORT, s)) t.color.a = alpha;
    if (s == STREAM_BY_LENGTH) t = at_right(t);
    float wide = az_text(at[s], y, names[s], t), from = s == STREAM_BY_LENGTH ? at[s] - wide : at[s];
    if (on_) az_icon(f->reversed ? AZ_RISE : AZ_DOWN, s == STREAM_BY_LENGTH ? from - 12 : from + wide + 11, y - 4, 9, fade(WHITE, .7f * alpha));
    if (alpha > .5f) az_hot((Rect){from - 8, y - 16, wide + 28, 24}, H_SORT, s, names[s]);
  }
}

static void draw_cover(const Page *p, const StreamItem *it, float in, float up) {
  float size = cover_size(p), q = clampf(in, 0, 1);
  Spot from = p->from;
  int place = shelf_place(p->it.id);
  if (place >= 0 && !search_on() && p == pages) from = wall_spot(place);
  if (!on.wide) {                                             // the card it is on brings it here
    from.x = left_edge() + size / 2;
    from.y = cover_top(p) + size / 2 + up;
    from.size = size;
  }
  float shown = from.size;
  float x = mix(from.x, left_edge() + size / 2, in), y = mix(from.y, cover_top(p) + size / 2 + up, in), s = mix(shown, size, in);
  if (y + s < -40) {
    az_scene_skip();
    return;
  }
  if (of_artist(p)) {
    az_scene_skip();
    float in_hand_ = az_press(H_SEE_COVER, 0);
    cover_round(it->art, x, y, s * (1 - .03f * in_hand_), 1);
    if (in > .98f && az_under_mouse(H_SEE_COVER, 0)) az_stroke((Rect){x - s / 2, y - s / 2, s, s}, s / 2, 1.5f, fade(WHITE, .5f));
    if (in > .98f) az_hot((Rect){x - s / 2, y - s / 2, s, s}, H_SEE_COVER, 0, "See the picture");
    return;
  }
  // The camera comes to stand in front of the two of them, so that they turn as one thing does.
  Room r = room(mix(on.wide ? fmaxf(on.w, on.h) * 1.05f : size * 3.4f, size * 3.4f, q));
  r.before = (Vec2){(x + s * .16f - on.w / 2) * (on.wide ? q : 1), (on.h / 2 - y) * (on.wide ? q : 1)};
  int scene = az_scene_begin(on.w, on.h, r);
  Rect here_ = {x - s / 2, y - s / 2, s, s};
  float turned = has_record(p) ? .46f * q : 0;
  x -= s * (1 - cosf(turned)) * .62f;                         // turned, its left edge still stands where the words begin
  Pose pose = {.at = {x - on.w / 2, on.h / 2 - y, (on.wide ? 90 * sinf(q * PI) : 0) - s * .12f * az_press(H_SEE_COVER, 0)}, .yaw = mix(from.yaw, has_record(p) ? -.46f : -.10f, in), .pitch = mix(from.pitch, 0, in)};
  if (on.wide && in > .98f && az_over(here_)) {                  // it leans after the mouse here too
    pose.yaw += clampf((on.px - x) / s, -.6f, .6f) * .22f;
    pose.pitch += clampf((on.py - y) / s, -.6f, .6f) * .22f;
  }
  Stood front = stand(it, pose, s, 1);
  float out = has_record(p) ? ease(in, .62f, 1.02f) : 0;
  if (out > .01f) {
    bool now;
    bool here = plays_from(p->it.id, &now);
    Disc d = {p->it.kind == STREAM_ALBUM ? p->it.id : 0, art_of(it), it->title, p->feed->page && p->feed->page->by.name ? p->feed->page->by.name : it->subtitle, feed_count(p->feed)};
    record(front.front, &d, .47f * out, here ? record_turn() : -1.1f * out);
    if (now) on.slow = true;
  }
  az_scene_end();
  float k = ease(in, .3f, 1);
  float seen_ = s * cosf(turned), disc = s * .957f * out;
  az_shadow((Rect){x - seen_ / 2 + 8, y - s / 2 + 24, seen_ - 8, s * .94f}, 8, 34, fade(BLACK, .42f * k));
  if (disc > 1) az_shadow((Rect){x + seen_ * .47f - disc / 2 + 6, y - disc / 2 + 16, disc, disc}, disc / 2, 30, fade(BLACK, .34f * k));
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, 1);
  if (in > .98f) az_hot(here_, H_SEE_COVER, 0, "See the cover");
}

static void draw_releases(const Page *p, float x, float y0, float alpha) {
  int n = releases(p), c = release_columns();
  if (!releases_height(p) || y0 > on.h) {
    az_scene_skip();
    return;
  }
  float size = release_size(), step = size + 58, top_ = releases_top(p);
  int scene = az_scene_begin(on.w, on.h, room(on.wide ? on.w * 1.05f : 1300));
  int first = (int)clampf((-y0 - top_) / step, 0, n) * c;
  for (int i = first; i < n; i++) {
    float cx = x + size / 2 + i % c * (size + 16), cy = y0 + top_ + i / c * step + size / 2;
    if (cy - size / 2 > on.h) break;
    bool lit = az_over((Rect){cx - size / 2, cy - size / 2, size, size}) || i == p->chosen - 1;
    float back = az_press(H_RELEASE, i) * (on.wide ? 30 : 84) + (lit && on.wide ? -20 : 0);
    Pose q = {.at = {cx - on.w / 2, on.h / 2 - cy, -back}, .yaw = lit && on.px >= 0 ? clampf((on.px - cx) / size, -.5f, .5f) * .4f : 0, .pitch = lit && on.px >= 0 ? clampf((on.py - cy) / size, -.5f, .5f) * .4f : 0};
    if (release(p, i)->kind != STREAM_ARTIST) stand(release(p, i), q, size, 1);
  }
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, alpha);
  for (int i = first; i < n; i++) {
    float cy = y0 + top_ + i / c * step + size / 2;
    if (cy - size / 2 > on.h) break;
    if (release(p, i)->kind == STREAM_ARTIST) cover_round(release(p, i)->art, x + size / 2 + i % c * (size + 16), cy, size, alpha);
  }
  if (!grid_only(p)) az_text(x, y0 + 36, "Albums", display(19, alpha));
  if (top_ > 90) pills(RELEASES, 4, kinds(p), p->feed->part, x - 6, y0 + 50, alpha);
  for (int i = first; i < n; i++) {
    float left = x + i % c * (size + 16), y = y0 + top_ + i / c * step + size;
    if (y - size > on.h) break;
    const StreamItem *it = release(p, i);
    az_text(left, y + 22, it->title, within(type(15, i == p->chosen - 1 ? 720 : 560, .95f * alpha), size));
    az_text(left, y + 39, it->subtitle, within(type(13, 430, .48f * alpha), size));
    if (alpha > .9f) az_hot((Rect){left, y - size, size, step - 10}, H_RELEASE, i, kept(it->title));
  }
}

static void draw_songs(const Page *p, float x, float w, float y0, float from, float foot, float alpha) {
  if (grid_only(p)) return;
  RowLook look = row_look(p->feed, w);
  float h = row_height(look);
  int n = feed_count(p->feed);
  int hand = song_in_hand(p->feed), way = hand >= 0;          // the others stand up to a row aside for it
  for (int i = (int)fmaxf(0, (from - y0) / h - way); i < n; i++) {
    float mid = y0 + i * h + h / 2;
    if (mid - h / 2 > foot + way * h) break;
    if (i != hand) song_row(p->feed, i, x, w, mid, alpha, look);
  }
  if (hand >= 0) song_row(p->feed, hand, x, w, y0 + hand * h + h / 2, alpha, look);   // wherever its own place is, and over them
}

// Nothing here: why, and what to do about it.
static void draw_nothing(const Page *p, float x, float w, float y, float alpha) {
  Feed *f = p->feed;
  bool list = !f->head_feed, lost = *f->problem;
  if (songs_height(p) || releases(p) || (!lost && !f->rows) || (is_downloaded(p) && coming_height()) || (grid_only(p) && !upload_items)) return;
  if (!lost && !list && !(f->page && (f->page->yours || *f->find))) return;
  const char *what = lost ? f->problem : *f->find ? "Nothing found" : is_downloaded(p) ? "Nothing downloaded" : is_uploads(p) ? "None of your files are here yet" : "No songs yet";
  float m = x + w / 2;
  az_text(m, y + 60, what, within(in_middle(type(16.5f, 500, .55f * alpha)), w - 40));
  if (!lost) return;
  const char *name = f->no_spotify ? "Connect Spotify" : "Try again";
  float wide = az_text_width(name, type(15.5f, 620, 1)) + 44;
  Rect r = {m - wide / 2, y + 84, wide, 42};
  az_fill(r, 21, fade(WHITE, (az_over(r) ? .22f : .14f) * alpha));
  az_text(m, y + 110.5f, name, in_middle(type(15.5f, 620, alpha)));
  if (alpha > .9f) az_hot(r, f->no_spotify ? H_CONNECT : H_AGAIN, 0, name);
}

// An artist's wide photo is the better one. Without any: the first song's.
static const char *picture_of(const Page *p) {
  const StreamPage *page = p->feed->page;
  if (page && page->artist && page->artist->header && *page->artist->header) return page->artist->header;
  if (page && page->item.art && *page->item.art) return page->item.art;
  if (p->it.art && *p->it.art) return p->it.art;
  const StreamTrack *t = feed_track(p->feed, 0);
  return t ? t->art : NULL;
}

static void page_draw_there(int i);
void page_draw(int i) {
  Page *p = pages + i;
  float in = p->in.at;
  if (!az_still || in > .998f || in_hand(p)) return page_draw_there(i);
  if (in < .5f) {
    az_scene_skip();
    az_scene_skip();
    fades(in);
    if (p->in.to > 0) az_cover(false);
    return;
  }
  p->in.at = 1;
  page_draw_there(i);
  p->in.at = in;
  fades(in);
}
static void page_draw_there(int i) {
  Page *p = pages + i;
  feed(p->it.id);                                             // looks whether anything changed
  const StreamPage *page = p->feed->page;
  StreamItem it = p->it;
  it.title = title_of(p);
  it.art = picture_of(p);
  // Out of its cover, wherever that is, and back into it.
  Card way = {};
  if (!on.wide) {
    Spot from = p->from;
    int place = shelf_place(p->it.id);
    if (place >= 0 && !search_on() && p == pages) from = wall_spot(place);
    float big = cover_size(p), small = from.size * .94f;
    Rect cut = {from.x - small / 2, from.y - small / 2, small, small};
    way = card_of(&p->held, cut, of_artist(p) ? small / 2 : 3, (Vec2){left_edge() + big / 2, cover_top(p) + big / 2 - p->scroll.at}, (Vec2){from.x, from.y}, from.size / big, p->in.at);
    card_shade(&way, ease(p->in.at, 0, .2f));
  }
  int card = on.wide ? 0 : az_card_begin();
  AzMark before = az_mark();
  float in = p->in.at, dark = on.wide ? ease(in, .04f, .80f) : 1, v = on.wide ? ease(in, .42f, 1) : 1, up = -p->scroll.at, slide = 44 * (1 - v);
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, dark));
  az_cover(false);
  Cover c = cover(it.art, 0);
  float deep_ = on.wide ? on.h : cover_top(p) + cover_size(p) * 1.75f;
  // The lighter the cover the darker its colours are laid, for the words on them.
  float bright = .2126f * c.color.r + .7152f * c.color.g + .0722f * c.color.b, tone = .47f - .24f * ease(bright, .35f, .95f);
  Color tint = {tone, tone, tone, dark * c.in};
  if (c.layer >= 0 && up > -deep_) az_wash((Rect){0, on.wide ? 0 : fminf(up, 0), on.w, deep_ + (on.wide ? 0 : fmaxf(up, 0))}, c.layer, c.color, .5f, tint, 1, NULL);

  float foot = on.h - dock_height(), size = title_size(it.title), left = left_edge();
  float text_w = text_width(), y = cover_top(p) + cover_size(p) + 26 + size + (on.wide ? 0 : up) + slide;
  draw_cover(p, &it, in, on.wide ? 0 : up);
  if (on.wide) az_clip((Rect){0, 0, column(), foot});
  if (y > -260) {
    y += paragraph(left, y, text_w, it.title, display(size, v), size * 1.12f, true) - size * 1.12f;
    const char *by = by_of(p);
    if (by) {
      TextStyle s = within(type(16.5f, 560, .92f * v), text_w);
      if (page->by.id && v > .9f) az_link(left, y + 26, by, s, H_WHO, 0);
      else az_text(left, y + 26, by, s);
    }
    const char *detail = page ? page->detail : it.subtitle;
    if (detail) az_text(left, y + (by ? 46 : 26), detail, within(type(14, 430, .52f * v), text_w));
    if (feed_count(p->feed) || *p->feed->find || (page && page->yours)) head_actions(p->feed, left, y + to_actions(p), v);
    notes(p, left, y + to_actions(p) + 36, v, true);
  }
  if (on.wide) az_unclip();

  float x = on.wide ? column() : 0, w = songs_width(), y0 = list_top(p) + up + (on.wide ? 0 : slide);
  float side = on.wide ? 20 : SIDE, below = y0 + songs_height(p);
  RowLook look = row_look(p->feed, w);
  bool table = on.wide && look == ROW_TABLE && !grid_only(p);
  if (on.wide) {                                              // what is above the songs stays while they go by under it
    bool stays = !of_artist(p) && !is_downloaded(p);
    float head = stays ? 60 + band_height(p) + (table ? 26 : 0) : 60;
    if (stays) draw_band(p, x + side, w - side * 2, 60, v);
    az_clip((Rect){x, head, w + 24, foot - head});
    if (!stays) draw_band(p, x + side, w - side * 2, 60 + up, v);
    draw_songs(p, x, w, y0, head, foot, v);
    draw_releases(p, x + side, below, v);
    about(p, x + side, w - side * 2, below + releases_height(p), v, true);
    draw_nothing(p, x, w, y0, v);
    az_unclip();
    if (table && feed_count(p->feed)) {
      float ty = (stays ? 60 : fmaxf(60 + up, 34)) + band_height(p) + 16;
      if (stays || ty > 60) table_head(p->feed, x, ty, w, v);
    }
  } else {
    draw_band(p, side, w - side * 2, y0 - band_height(p), v);
    draw_songs(p, 0, on.w, y0, 0, foot, v);
    draw_releases(p, SIDE, below, v);
    about(p, SIDE, on.w - SIDE * 2, below + releases_height(p), v, true);
    draw_nothing(p, 0, on.w, y0, v);
    // Its name goes with you once it has left the screen.
    float gone = ease(p->scroll.at, cover_top(p) + cover_size(p) - on.top - 30, cover_top(p) + cover_size(p) + 40 - on.top) * v;
    if (p->scroll.at > 4) {
      Rect strip = {0, 0, on.w, on.top + 58};
      az_behind(strip);
      az_edge(strip, 14, fade(BLACK, .5f * v), 0, -1);
      az_fill((Rect){0, 0, on.w, on.top + 30}, 0, fade(BLACK, gone));
      az_gradient((Rect){0, on.top + 30, on.w, 28}, 0, fade(BLACK, gone), fade(BLACK, 0), 0, 1);
      az_text(on.w / 2, on.top + 22, it.title, within(in_middle(type(16, 650, gone * (1 - .5f * az_press(H_TOP, 0)))), on.w - 80));
      if (gone > .5f) az_hot((Rect){0, 0, on.w, on.top + 40}, H_TOP, 0, "Back to the top");   // and nothing under it is touched
    }
    az_fill((Rect){on.w / 2 - 18, on.top + 4, 36, 5}, 2.5f, fade(WHITE, .34f * v * (1 - ease(p->scroll.at, 0, 24))));
    card_end(card, &way, ease(p->in.at, 0, .2f));
  }
  p->scroll.head = on.wide ? 60 : on.top + 60;
  if (p->in.to <= 0) az_unmark(before);                       // on its way back nothing on it is touched any more
  else az_scroll_area(&p->scroll, (Rect){0, 0, on.page, on.h - dock_height()}, end(p));
}

void page_pill(int n) {
  Page *p = staying();
  if (!p) return;
  p->feed->part = n;
  if (is_uploads(p)) az_scroll_reset(&p->scroll);
}
void page_find(void) {
  Page *p = staying();
  if (!p || !p->feed->songs_feed) return;
  if (grid_only(p)) p->feed->part = 0;
  p->found_from = p->scroll.at, p->found_at = on.now;
  az_type("find", p->feed->find, false);
  if (!on.wide && p->scroll.at < head_end(p) - on.top - 70) az_scroll_to(&p->scroll, head_end(p) - on.top - 70);
}

// ---- one cover, as large as it goes. It turns under a finger.

static struct { char art[512]; Spot from; Spring in, yaw, pitch; } seen;
void see_cover(const char *art, Spot from) {
  if (!art || !*art) return;
  snprintf(seen.art, sizeof seen.art, "%s", art);
  seen.from = from;
  seen.in = (Spring){0, 1, 0};
  seen.yaw = seen.pitch = (Spring){};
}
void see_cover_end(void) { seen.in.to = 0; }
bool seeing_cover(void) { return seen.in.to > 0; }
void seen_cover_turn(float dx, float dy) {
  seen.yaw.at = clampf(seen.yaw.at + dx * .005f, -1.3f, 1.3f);
  seen.pitch.at = clampf(seen.pitch.at + dy * .005f, -1.3f, 1.3f);
  seen.yaw.speed = seen.pitch.speed = 0;
}
bool seen_cover_step(float dt) {
  if (seen.in.at < .002f && !seen.in.to) return false;
  bool moving = az_spring(&seen.in, dt, seen.in.to > 0 ? .46f : .36f, seen.in.to > 0 ? .08f : 0);
  moving |= az_spring(&seen.yaw, dt, .55f, .25f);
  moving |= az_spring(&seen.pitch, dt, .55f, .25f);
  return moving;
}
void seen_cover_draw(void) {
  float in = seen.in.at, q = clampf(in, 0, 1), there = az_still ? q : 1;
  if (in < .002f) return;
  if (az_still) in = 1;
  float size = fminf(on.w * (on.wide ? .8f : .90f), on.h * .86f), s = mix(seen.from.size, size, in), lean_x = 0, lean_y = 0;
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, .96f * ease(q, 0, .8f)));
  if (seen.in.to > 0) az_cover(true);
  if (on.wide && on.px >= 0) lean_x = (on.px / on.w - .5f) * .5f * q, lean_y = (on.py / on.h - .5f) * .4f * q;
  int scene = az_scene_begin(on.w, on.h, room(fmaxf(on.w, on.h) * 1.3f));
  sleeve(seen.art, (Pose){.at = {mix(seen.from.x, on.w / 2, in) - on.w / 2, on.h / 2 - mix(seen.from.y, on.h / 2, in), 0}, .yaw = seen.yaw.at + lean_x, .pitch = seen.pitch.at + lean_y}, s, 1);
  az_scene_end();
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, there);
}

// ---- moving

static void drop(Page *p) {
  if (*p->feed->find) feed_find(p->feed, "");
  p->feed->editing = false;
  picked_clear(p->feed);
  feed_let_go(p->feed);
  free(p->words);
  az_scroll_forget(p, sizeof *p);
  *p = (Page){};
}

bool page_step(float dt) {
  bool moving = false;
  for (int i = 0; i < deep; i++) {
    bool finger = pulled && pages + i == staying();
    moving |= az_spring(&pages[i].in, dt, pages[i].in.to > 0 ? .44f : .38f, pages[i].in.to > 0 ? on.wide ? .08f : .10f : on.wide ? 0 : .06f);
    if (pages[i].in.to > 0) moving |= held_step(&pages[i].held, dt, finger);
    else held_drift(&pages[i].held, dt);                      // going back it goes on as it was thrown
  }
  while (deep && pages[deep - 1].in.to == 0 && pages[deep - 1].in.at < .004f) {
    drop(pages + --deep);
    moving = true;
  }
  return moving;
}

void pages_close(void) {
  stream_shelf_close(upload_shelf);
  stream_release(upload_items);
  stream_songs_close(coming_songs);
  upload_shelf = NULL;
  upload_items = NULL;
  coming_songs = NULL;
  pulled = false;
  upload_part = 0;
  upload_at = coming_at = 0;
  seen.in = (Spring){};
  while (deep) drop(pages + --deep);
}

void page_pull(float dx, float dy, float x0, float y0) {
  Page *p = staying();
  if (!p) return;
  pulled = true;
  if (held_far(&p->held) < .0001f) p->held.fx = x0, p->held.fy = y0;
  held_drag(&p->held, dx, dy);
}
void page_drop(float across, float v, bool gone) {
  Page *p = staying();
  if (p && pulled) {
    float x = p->held.x.at, sideways = x < 0 ? -across : across;   // away, whichever way it was pulled
    bool goes = v > 420 || (sideways > 420 && fabsf(x) > 24) || (v > -200 && p->held.y.at > 110) || (sideways > -200 && fabsf(x) > 110);
    p->held.x.speed = across;
    p->held.y.speed = v;
    if (goes && !gone) {
      p->in.to = 0;
      p->in.speed = -clampf(fmaxf(v, fabsf(across)) / on.h, 0, 5);
      find_end();
    }
  }
  pulled = false;
}
void page_top(void) {
  if (staying()) az_scroll_to(&staying()->scroll, 0);
}
AzScroll *page_scroll(void) { return staying() ? &staying()->scroll : NULL; }
void page_gone(StreamId id) {
  for (int i = 0; i < deep; i++)
    if (pages[i].it.id == id) pages[i].in.to = 0, pulled = false;
  find_end();
}
// The song that return plays is the one that is picked; up and down pick the one beside it, and bring it into sight.
bool page_key(int k) {
  Page *p = staying();
  int n = p ? feed_count(p->feed) : 0;
  if (p && p->scroll.by_hand > p->chosen_at) p->chosen = 0;
  if (p) p->chosen_at = on.now;
  if (!p || (k != 'u' && k != 'd' && k != 'l' && k != 'r' && k != '\n')) return false;
  int records = on.wide ? releases(p) : 0, c = release_columns();
  if (p->chosen > records) p->chosen = 0;
  if (records && (p->chosen || !n || grid_only(p) || (k == 'd' && p->feed->picked_n && p->feed->anchor == n - 1))) {   // the records under the songs
    int now = p->chosen - 1;
    if (k == '\n') {
      if (now >= 0) return page_release(now), true;
      if (!n || grid_only(p)) return false;
    } else {
      int to = now < 0 ? k == 'd' || k == 'r' ? 0 : -1 : now + (k == 'd' ? c : k == 'u' ? -c : k == 'r' ? 1 : -1);
      if (k == 'd' && now >= 0 && to >= records && now / c < (records - 1) / c) to = records - 1;
      if (now >= 0 && to < 0 && n && !grid_only(p)) {
        p->chosen = 0;
        pick_only(p->feed, n - 1);
        return true;
      }
      if (to < 0 || to >= records) return true;
      p->chosen = to + 1;
      picked_clear(p->feed);
      float size = release_size(), y = list_top(p) + songs_height(p) + releases_top(p) + to / c * (size + 58);
      az_scroll_show(&p->scroll, y - 20, y + size + 60);
      az_mouse_away();
      return true;
    }
  }
  if (!n || grid_only(p) || k == 'l' || k == 'r') return false;
  Feed *f = p->feed;
  bool any = f->picked_n && f->anchor >= 0 && f->anchor < n;
  if (k == '\n') {
    play_row(f, any ? f->reach : 0);                          // of a page that was just opened: from the top
    return true;
  }
  float h = row_height(row_look(f, songs_width())), over_ = list_top(p);
  int i = any ? f->reach + (k == 'd' ? 1 : -1) : (int)clampf(ceilf(p->scroll.at / h), 0, n - 1);
  if (i < 0 || i >= n) return true;
  if (az_shift && any) pick_to(f, i);
  else pick_only(f, i);
  az_scroll_show(&p->scroll, over_ + i * h - (on.wide ? list_top(p) - p->scroll.head - 8 : 0), over_ + (i + 1) * h + 24);
  az_mouse_away();
  return true;
}

void page_newest(float y) {
  Page *p = staying();
  const StreamRelease *r = p ? newest(p) : NULL;
  if (r) page_open(&r->item, (Spot){.x = (on.wide ? column() + 20 : SIDE) + 28, .y = y, .size = 56});
}
const StreamItem *page_release_item(int n) { return staying() ? release(staying(), n) : NULL; }
Spot page_cover_spot(void) {
  const Page *p = staying() ? staying() : top();
  float s = cover_size(p);
  return (Spot){.x = left_edge() + s / 2, .y = cover_top(p) + s / 2 - (on.wide ? 0 : p->scroll.at), .size = s};
}
const char *page_art(void) {
  Page *p = staying();
  if (!p) return NULL;
  StreamItem it = p->feed->page ? p->feed->page->item : p->it;
  it.art = picture_of(p);
  return art_of(&it);
}
void page_release(int n) {
  Page *p = staying();
  const StreamItem *it = p ? release(p, n) : NULL;
  if (!it) return;
  float size = release_size();
  int c = release_columns();
  float x = (on.wide ? column() + 20 : SIDE) + size / 2 + n % c * (size + 16), y0 = list_top(p) - p->scroll.at + songs_height(p);
  page_open(it, (Spot){.x = x, .y = y0 + releases_top(p) + n / c * (size + 58) + size / 2, .size = size});
}
