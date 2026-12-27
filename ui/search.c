// Search: what is here at once, then all of Spotify and SoundCloud. With nothing typed it has the rest of the library.
#include "app.h"

typedef enum { RECENT, ARTISTS, PODCASTS, HISTORY, UPLOADS, DOWNLOADED, PLACES } Place;
static const char *places[] = {"Recent", "Artists", "Podcasts", "History", "Uploads", "Downloaded"};
static const char *filters[] = {"All", "Songs", "Albums", "Artists", "Playlists", "Podcasts"};

static Spring in_;
static char query[256];
static StreamSearch *search;
static StreamFilter filter;
static Place place;
static Scroll list, chips;
static bool pulled;
static int keyed = -1;                                        // the row the arrow keys are on

static const StreamItems *found, *shelf_items, *picked;
static bool finished;
static uint64_t found_at, asked, shelf_at, picked_at;
static StreamShelf *shelf_open;
static Place shelf_of;
static StreamHistoryFeed *history_feed;
static const StreamHistory *history;
static uint64_t history_at;

static const float ROW = 72;

bool search_on(void) { return in_.to > 0; }
float search_in(void) { return in_.at; }

static void ask(void) {
  if (!search) search = stream_search_open(core);
  asked = stream_search_for(search, query, filter);
}

void search_begin(const char *q) {
  bool was = search_on();
  in_.to = 1;
  if (!was) {
    list = (Scroll){};
    keyed = -1;
  }
  if (q) {
    snprintf(query, sizeof query, "%s", q);
    if (*query) ask();
  }
  az_type("search", query, false);
}
void search_end(void) {
  az_type_end();
  in_.to = 0;
  *query = 0;
  filter = STREAM_FIND_ALL;
}

void search_typed(const char *text) {
  if (!strcmp(text, query)) return;
  snprintf(query, sizeof query, "%s", text);
  size_t n = strlen(query);
  if (n == sizeof query - 1)
    while (n && (query[n - 1] & 0xc0) == 0x80) query[--n] = 0;
  list = (Scroll){};
  keyed = -1;
  if (*query) ask();
}

// ---- what is in the list

static void look(void) {
  if (search && *query) {
    uint64_t at = stream_search_generation(search);
    if (at != found_at) {
      found_at = at;
      const StreamResults *r = stream_search(search);
      if (r && r->asked == asked) {
        // Until anything answers, the last answer stays: no letter empties the list.
        stream_release(found);
        found = (const StreamItems *)stream_keep(r);
        finished = r->finished;
      }
      stream_release(r);
    }
  }
  if (place == ARTISTS || place == PODCASTS) {
    if (!shelf_open || shelf_of != place) {
      stream_shelf_close(shelf_open);
      stream_release(shelf_items);
      shelf_items = NULL;
      shelf_at = 0;
      shelf_of = place;
      shelf_open = stream_shelf_open(core, place == ARTISTS ? STREAM_ARTISTS : STREAM_PODCASTS, NULL);
    }
    uint64_t at = stream_shelf_generation(shelf_open);
    if (at != shelf_at || !shelf_items) {
      shelf_at = at;
      stream_release(shelf_items);
      shelf_items = stream_shelf(shelf_open);
    }
  }
  if (place == HISTORY) {
    if (!history_feed) history_feed = stream_history_open(core);
    uint64_t at = stream_history_generation(history_feed);
    if (at != history_at || !history) {
      history_at = at;
      stream_release(history);
      history = stream_history(history_feed);
    }
  }
}

static StreamItems items(void) {
  if (*query) {
    const StreamResults *r = (const StreamResults *)found;
    return r ? r->items : (StreamItems){};
  }
  if (place == RECENT) {
    uint64_t now = stream_generation(core, STREAM_PICKED);
    if (now != picked_at || !picked) {
      picked_at = now;
      stream_release(picked);
      picked = stream_picked(core);
    }
    return picked ? *picked : (StreamItems){};
  }
  return (place == ARTISTS || place == PODCASTS) && shelf_items ? *shelf_items : (StreamItems){};
}
static bool in_history(void) { return !*query && place == HISTORY; }
static int count(void) { return in_history() ? history ? (int)history->count : 0 : (int)items().count; }

const StreamItem *search_item(int n) {
  static StreamItem it;
  if (n < 0 || n >= count()) return NULL;
  it = in_history() ? stream_item_of(history->plays[n].track) : items().items[n];
  return &it;
}

// ---- drawing

static float column_left(void) { return on.wide ? on.w / 2 - 380 : 0; }
static float column_width(void) { return on.wide ? 760 : on.w; }
static float list_top(void) { return head_height() + 52; }
static float end(void) { return fmaxf(0, list_top() + count() * ROW + 20 + (dock_height() ? dock_height() : on.foot) - on.h); }

static void draw_chips(float alpha) {
  const char **names = *query ? filters : places;
  float y = head_height() + 4, x = column_left() + 16 - chips.at;
  int now = *query ? (int)filter : (int)place;
  for (int i = 0; i < 6; i++) {
    TextStyle t = type(14, 560, (i == now ? 1 : .55f) * alpha);
    float w = az_text_width(names[i], t) + 26;
    Rect r = {x, y, w, 32};
    if (i == now) az_fill(r, 16, fade(WHITE, .16f * alpha));
    else if (over(r)) az_fill(r, 16, fade(WHITE, .07f * alpha));
    az_text(x + 13, y + 21, names[i], t);
    if (alpha > .9f) az_hot(r, H_SHORTCUT, i, names[i]);
    x += w + 4;
  }
}

static const char *kind_name(StreamKind k) {
  static const char *names[] = {"Song", "Album", "Artist", "Playlist", "Podcast"};
  return names[k];
}

// "Song · Someone" is only "Someone" beside a cover: what is neither said nor shown is said.
static void under(char out[256], const StreamItem *it) {
  const char *who = it->subtitle ? it->subtitle : "";
  for (int k = 0; k < 5; k++) {
    size_t n = strlen(kind_name(k));
    if (!strncmp(who, kind_name(k), n) && (!who[n] || !strncmp(who + n, " · ", 4))) {
      who += n;
      if (*who) who += 4;
      break;
    }
  }
  if (it->kind == STREAM_TRACK) snprintf(out, 256, "%s", who);
  else if (*who && it->kind != STREAM_ARTIST) snprintf(out, 256, "%s · %s", kind_name(it->kind), who);
  else snprintf(out, 256, "%s", kind_name(it->kind));
}

static void draw_rows(float alpha) {
  float left = column_left(), w = column_width(), y0 = list_top() - list.at, h = ROW;
  int n = count(), first = (int)fmaxf(0, list.at / h - 1), last = (int)fminf(n, (on.h - y0) / h + 1);
  const StreamPlayer *p = stream_player(core);
  int scene = az_scene_begin(on.w, on.h, room(1300));
  for (int i = first; i < last; i++) {
    StreamItem it = *search_item(i);
    if (it.kind == STREAM_ARTIST) continue;
    float y = y0 + i * h + h / 2, size = 54;
    stand(&it, (Pose){.at = {left + 16 + size / 2 - on.w / 2, on.h / 2 - y, 0}, .yaw = .30f}, size, 4, 1);
  }
  az_scene_end();
  for (int i = first; i < last; i++) {
    StreamItem it = *search_item(i);
    float y = y0 + i * h, m = y + h / 2, x = left + 88, right = left + w - 20;
    Rect r = {left + (on.wide ? 0 : 6), y + 2, w - (on.wide ? 0 : 12), h - 4};
    if (pressed(H_FOUND, i) || i == keyed) az_fill(r, 14, fade(WHITE, .11f * alpha));
    else if (over(r)) az_fill(r, 14, fade(WHITE, .06f * alpha));
    if (it.kind == STREAM_ARTIST) cover_flat((Rect){left + 16, m - 27, 54, 54}, 27, it.art, alpha, AZ_PERSON);
    bool heard = p && p->track && p->track->id == it.id;
    TextStyle name = type(16.5f, 560, alpha);
    if (heard) name.color = fade(ink_of(cover(it.art, 0).color), alpha);
    char text[256];
    under(text, &it);
    if (in_history()) {
      const StreamPlay *play = history->plays + i;
      time_t at = play->played_at;
      struct tm day;
      char when[32];
      localtime_r(&at, &day);
      strftime(when, sizeof when, on.now && at > time(NULL) - 72000 ? "%H:%M" : "%d %b", &day);
      right -= az_text(right, m + 5, when, at_right(numbers(type(13, 430, .42f * alpha)))) + 12;
    } else if (it.kind != STREAM_TRACK) {
      az_icon(AZ_RIGHT, right - 4, m, 11, fade(WHITE, .30f * alpha));
      right -= 24;
    }
    az_text(x, m - 2, it.title, within(name, right - x));
    az_text(x, m + 17, text, within(type(13.5f, 430, .52f * alpha), right - x));
    if (alpha > .9f) az_hot((Rect){left, y, w, h}, H_FOUND, i, kept(it.title));
  }
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, alpha);
  stream_release(p);
  if (!n && *query && finished) az_text(on.w / 2, list_top() + 90, "Nothing found", in_middle(type(17, 520, .5f * alpha)));
}

void search_draw(float leaving) {
  float a = clampf(in_.at, 0, 1) * (1 - ease(leaving, 0, .5f));
  look();
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, ease(in_.at, 0, .6f)));
  az_hot((Rect){0, 0, on.w, on.h}, H_AWAY, 0, NULL);
  draw_rows(ease(a, .2f, 1));
}

void search_chips_draw(float leaving) { draw_chips(ease(clampf(in_.at, 0, 1) * (1 - leaving), .3f, 1)); }

// ---- the head of the first screen

float head_height(void) { return on.wide ? 62 : on.top + 58; }

void head_draw(float alpha) {
  if (alpha <= 0) return;
  float h = on.wide ? 34 : 44, y = on.wide ? 12 : on.top + 4, open = clampf(in_.at, 0, 1);
  float w = on.wide ? mix(300, 520, open) : on.w - 32 - h - 10;
  Rect r = {on.wide ? on.w / 2 - w / 2 : 16, y, w, h};
  bool typing = az_typing_is("search");
  az_glass(r, h / 2, (Glass){.kind = GLASS_DARK});
  az_fill(r, h / 2, fade(BLACK, .30f * alpha));
  float m = y + h / 2, x = r.x + h * .5f;
  az_icon(AZ_SEARCH, x + 2, m, on.wide ? 13 : 16, fade(WHITE, (typing ? .95f : .60f) * alpha));
  TextStyle t = type(on.wide ? 14.5f : 16.5f, 480, (*query ? 1 : .46f) * alpha);
  float tx = x + (on.wide ? 18 : 21), wide = az_text(tx, m + (on.wide ? 5 : 5.8f), *query ? query : "Search", within(t, r.w - 80));
  if (typing && fmod(on.now, 1.06) < .6) az_fill((Rect){tx + (*query ? wide + 1.5f : -2), m - h * .24f, 2, h * .48f}, 1, fade(WHITE, alpha));
  if (typing) on.moving = true;
  if (alpha > .5f) az_hot(r, H_SEARCH, 0, "Search");
  if (search_on()) {
    az_icon(AZ_CLEAR, r.x + r.w - h / 2, m, 12, fade(WHITE, .62f * alpha));
    if (alpha > .5f) az_hot((Rect){r.x + r.w - h, r.y, h, h}, H_CLEAR, 0, "Close search");
  }
  Rect me = {on.w - 16 - h, y, h, h};
  Cover c = cover("me", h);
  if (c.layer >= 0) az_image(me, h / 2, c.layer, alpha * c.in);
  else {
    az_glass(me, h / 2, (Glass){.kind = GLASS_DARK});
    az_icon(AZ_PERSON, me.x + h / 2, m, h * .40f, fade(WHITE, .8f * alpha));
  }
  az_stroke(me, h / 2, over(me) ? 1.5f : .5f, fade(WHITE, (over(me) ? .5f : .18f) * alpha));
  if (alpha > .5f) az_hot(me, H_ME, 0, "Settings");
}

// ---- moving it

bool search_step(float dt) {
  bool moving = false;
  if (!pulled) moving |= az_spring(&in_, dt, .34f, 0);
  moving |= scroll_step(&list, end(), dt);
  list.held = false;
  return moving;
}
void search_drag(float dy, float speed) {
  if (!pulled && (dy < 0 || list.at > 0)) {
    list.held = true;
    scroll_drag(&list, dy, speed, end(), on.h);
    if (list.at >= 0) return;
    list = (Scroll){};
  }
  pulled = true;
  in_.at = clampf(in_.at - dy / (on.h * .5f), 0, 1);
  in_.speed = 0;
}
void search_drop(float speed) {
  if (pulled && (in_.at < .80f || speed > 500)) search_end();
  pulled = false;
}
void search_wheel(AzWheel how, float dy) { scroll_wheel(&list, how, dy, end()); }

void search_open(int n) {
  const StreamItem *it = search_item(n);
  if (!it) return;
  stream_pick(core, it);
  if (it->kind == STREAM_TRACK) {
    stream_play_item(core, it->id, false, answered, NULL);
    return;
  }
  az_type_end();
  page_open(it, (Spot){.x = column_left() + 43, .y = list_top() - list.at + n * ROW + ROW / 2, .size = 54, .yaw = .30f});
}
bool search_key(int key) {
  int n = count();
  if (key == 'd' || key == 'u') {
    keyed = (int)clampf(keyed + (key == 'd' ? 1 : -1), -1, n - 1);
    float y = keyed * ROW, view = on.h - list_top() - dock_height() - ROW;
    if (keyed >= 0) list.at = clampf(list.at, fmaxf(0, y - view), fmaxf(0, y));
    list.speed = 0;
    return true;
  }
  if (key != '\n' || !n) return false;
  search_open(keyed < 0 ? 0 : keyed);
  return true;
}

void search_shortcut(int n) {
  list = (Scroll){};
  keyed = -1;
  if (*query) {
    filter = (StreamFilter)n;
    ask();
    return;
  }
  if (n == UPLOADS || n == DOWNLOADED) {
    StreamItem it = {.id = stream_id(n == UPLOADS ? LIST_UPLOADS : LIST_DOWNLOADED), .kind = STREAM_PLAYLIST, .title = places[n], .subtitle = "", .art = ""};
    az_type_end();
    page_open(&it, (Spot){.x = on.w / 2, .y = on.h + 120, .size = 120});
    return;
  }
  place = (Place)n;
  az_type_end();
}

void search_close(void) {
  stream_release(found);
  stream_release(shelf_items);
  stream_release(picked);
  stream_release(history);
  stream_search_close(search);
  stream_shelf_close(shelf_open);
  stream_history_close(history_feed);
  found = shelf_items = picked = NULL;
  found_at = asked = shelf_at = history_at = 0;
  finished = false;
  *query = 0;
  in_ = (Spring){};
  history = NULL;
  search = NULL;
  shelf_open = NULL;
  history_feed = NULL;
}
