// Search: what is here at once, then all of Spotify and SoundCloud. With nothing typed it has the rest of the library.
#include "app.h"

typedef enum { RECENT, PLAYLISTS, ALBUMS, ARTISTS, PODCASTS, UPLOADS, DOWNLOADED, HISTORY, MOST_PLAYED, PLACES } Place;
static const char *places[] = {"Recent", "Playlists", "Albums", "Artists", "Podcasts", "Uploads", "Downloaded", "History", "Most played"};
static const StreamShelfKind shelves[] = {[PLAYLISTS] = STREAM_PLAYLISTS, [ALBUMS] = STREAM_ALBUMS, [ARTISTS] = STREAM_ARTISTS, [PODCASTS] = STREAM_PODCASTS};
static const char *filters[] = {"All", "Songs", "Lyrics", "Albums", "Artists", "Playlists", "Podcasts"};
static const StreamFilter finds[] = {STREAM_FIND_ALL, STREAM_FIND_SONGS, STREAM_FIND_LYRICS, STREAM_FIND_ALBUMS, STREAM_FIND_ARTISTS, STREAM_FIND_PLAYLISTS, STREAM_FIND_PODCASTS};
enum { FILTERS = sizeof finds / sizeof *finds };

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
static bool on_shelf(void) { return place >= PLAYLISTS && place <= PODCASTS; }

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
    *query = 0;
    filter = STREAM_FIND_ALL;
    list = (Scroll){};
    keyed = -1;
  }
  if (q && (*q || !was)) {                                    // asked for again, it keeps what is in it
    copy_text(query, sizeof query, q);
    if (*query) ask();
  }
  az_type("search", query, false);
}
void search_end(void) {
  az_type_end();
  in_.to = 0;                                                 // what it has stays until it is out of sight
}

void search_typed(const char *text) {
  if (!strcmp(text, query)) return;
  copy_text(query, sizeof query, text);
  list = (Scroll){};
  keyed = -1;
  if (*query) ask();
}

// ---- what is in the list

// The albums that were played most, by how many of their songs were heard.
enum { RANKED = 64 };
static StreamItem ranked[RANKED];
static char ranked_by[RANKED][192];
static uint32_t ranked_n;
typedef struct { const StreamTrack *of; uint32_t plays, first; } Played;
static int by_plays(const void *a, const void *b) {
  const Played *p = a, *q = b;
  return p->plays != q->plays ? (p->plays < q->plays) - (p->plays > q->plays) : (p->first > q->first) - (p->first < q->first);   // of two, the one heard last
}
static void rank(void) {
  uint32_t n = 0, room = 1024;
  Played *all = calloc(room, sizeof *all);
  uint32_t *at = calloc(room * 2, sizeof *at);                // the place and one, by its album
  for (uint32_t i = 0; history && i < history->count; i++) {
    const StreamTrack *t = history->plays[i].track;
    if (!t->album_id) continue;
    if (n == room) {
      room *= 2;
      all = realloc(all, room * sizeof *all);
      free(at);
      at = calloc(room * 2, sizeof *at);
      for (uint32_t j = 0; j < n; j++) {
        uint32_t k = (uint32_t)(all[j].of->album_id * 0x9E3779B97F4A7C15 >> 32) & (room * 2 - 1);
        while (at[k]) k = (k + 1) & (room * 2 - 1);
        at[k] = j + 1;
      }
    }
    uint32_t k = (uint32_t)(t->album_id * 0x9E3779B97F4A7C15 >> 32) & (room * 2 - 1);
    while (at[k] && all[at[k] - 1].of->album_id != t->album_id) k = (k + 1) & (room * 2 - 1);
    if (!at[k]) all[n] = (Played){.of = t, .first = i}, at[k] = ++n;
    all[at[k] - 1].plays++;
  }
  qsort(all, n, sizeof *all, by_plays);
  ranked_n = n < RANKED ? n : RANKED;
  for (uint32_t i = 0; i < ranked_n; i++) {
    const StreamTrack *t = all[i].of;
    snprintf(ranked_by[i], sizeof *ranked_by, "%u play%s%s%s", all[i].plays, all[i].plays == 1 ? "" : "s", *who(t) ? "  ·  " : "", t->artist_count ? t->artists[0].name : who(t));
    ranked[i] = (StreamItem){.id = t->album_id, .kind = STREAM_ALBUM, .source = t->source, .title = t->album, .subtitle = ranked_by[i], .art = t->art};
  }
  free(all);
  free(at);
}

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
  if (on_shelf()) {
    if (!shelf_open || shelf_of != place) {
      stream_shelf_close(shelf_open);
      stream_release(shelf_items);
      shelf_items = NULL;
      shelf_at = 0;
      shelf_of = place;
      shelf_open = stream_shelf_open(core, shelves[place], NULL);
    }
    uint64_t at = stream_shelf_generation(shelf_open);
    if (at != shelf_at || !shelf_items) {
      shelf_at = at;
      stream_release(shelf_items);
      shelf_items = stream_shelf(shelf_open);
    }
  }
  static bool stale;
  if (place == HISTORY || place == MOST_PLAYED) {
    if (!history_feed) history_feed = stream_history_open(core);
    uint64_t at = stream_history_generation(history_feed);
    if (at != history_at || !history) {
      history_at = at;
      stream_release(history);
      history = stream_history(history_feed);
      stale = true;
      ranked_n = 0;                                           // their names went with the one before
    }
    if (stale && place == MOST_PLAYED) rank(), stale = false;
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
  if (place == MOST_PLAYED) return (StreamItems){.count = ranked_n, .items = ranked};
  return on_shelf() && shelf_items ? *shelf_items : (StreamItems){};
}
static bool in_recent(void) { return !*query && place == RECENT; }
static bool in_history(void) { return !*query && place == HISTORY; }
static int count(void) { return in_history() ? history ? (int)history->count : 0 : (int)items().count; }

const StreamItem *search_item(int n) {
  static StreamItem it;
  if (n < 0 || n >= count()) return NULL;
  it = in_history() ? stream_item_of(history->plays[n].track) : items().items[n];
  return &it;
}

// ---- drawing

static float column_left(void) { return on.wide ? fmaxf(on.page / 2 - 380, 20) : 0; }
static float column_width(void) { return on.wide ? fminf(760, on.page - 40) : on.w; }
static float list_top(void) { return head_height() + 52; }
// History has a heading for each day.
static const float DAY = 44;
static int day_of(int i) {
  int a = 0, z = history ? (int)history->day_count - 1 : -1;
  while (a < z) {
    int m = (a + z + 1) / 2;
    if ((int)history->days[m].first <= i) a = m;
    else z = m - 1;
  }
  return a;
}
static float row_y(int i) { return i * ROW + (in_history() && history && history->day_count ? (day_of(i) + 1) * DAY : in_recent() ? 36 : 0); }
static int row_at(float y) {
  int n = count(), a = 0, z = n - 1;
  while (a < z) {
    int m = (a + z + 1) / 2;
    if (row_y(m) <= y) a = m;
    else z = m - 1;
  }
  return a;
}
static float end(void) { return fmaxf(0, list_top() + (count() ? row_y(count() - 1) + ROW : 0) + 70 + (dock_height() ? dock_height() : on.foot) - on.h); }

static float chips_end;
void search_chips_pull(float dx) { chips.at = clampf(chips.at - dx, 0, chips_end); }
bool search_on_chips(float y) { return search_on() && y > head_height() && y < list_top(); }
static void draw_chips(float alpha) {
  const char **names = *query ? filters : places;
  float y = head_height() + 4, x = column_left() + 16 - chips.at;
  int now = (int)place, n = *query ? FILTERS : PLACES;
  for (int i = 0; *query && i < FILTERS; i++)
    if (finds[i] == filter) now = i;
  for (int i = 0; i < n; i++) {
    TextStyle t = type(14, 560, (i == now ? 1 : .55f) * alpha);
    float w = az_text_width(names[i], t) + 26;
    Rect r = {x, y, w, 32};
    if (i == now) az_fill(r, 16, fade(WHITE, .16f * alpha));
    float in = hand(H_SHORTCUT, i);
    if (i != now && (over(r) || in > 0)) az_fill(r, 16, fade(WHITE, fmaxf(over(r) ? .07f : 0, .13f * in) * alpha));
    az_text(x + 13, y + 21, names[i], t);
    if (alpha > .9f) az_hot((Rect){r.x - 2, r.y - 5, r.w + 4, 42}, H_SHORTCUT, i, names[i]);
    x += w + 4;
  }
  chips_end = fmaxf(0, x + chips.at + 12 - column_left() - column_width());
  chips.at = clampf(chips.at, 0, chips_end);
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
  if (!strcmp(who, "Unknown Artist")) who = "";
  if (it->kind == STREAM_TRACK) snprintf(out, 256, "%s", who);
  else if (*who && it->kind != STREAM_ARTIST) snprintf(out, 256, "%s · %s", kind_name(it->kind), who);
  else snprintf(out, 256, "%s", kind_name(it->kind));
}

static void day_name(char out[64], const char *day) {          // "Today", "Yesterday", "Monday 3 November", with the year once it is another
  struct tm t = {}, now, before;
  time_t n = time(NULL), y = n - 86400;
  localtime_r(&n, &now);
  localtime_r(&y, &before);
  if (sscanf(day, "%d-%d-%d", &t.tm_year, &t.tm_mon, &t.tm_mday) != 3) return (void)snprintf(out, 64, "%s", day);
  t.tm_year -= 1900;
  t.tm_mon -= 1;
  t.tm_hour = 12;
  mktime(&t);
  if (t.tm_year == now.tm_year && t.tm_yday == now.tm_yday) snprintf(out, 64, "Today");
  else if (t.tm_year == before.tm_year && t.tm_yday == before.tm_yday) snprintf(out, 64, "Yesterday");
  else strftime(out, 64, t.tm_year == now.tm_year ? "%A %-d %B" : "%A %-d %B %Y", &t);
}

// The line a song was found by, what was looked for in it bright; begun a little before that where it would be out of sight.
static void draw_line(const StreamFoundLine *l, float x, float y, float room_, float alpha) {
  TextStyle dim = type(14, 450, .50f * alpha), lit = type(14, 450, alpha);
  const char *s = l->text;
  int from = 0, n = (int)strlen(s);
  float part[2] = {};
  if (l->mark_count) az_text_part(s, l->marks[0][0], l->marks[l->mark_count - 1][1], dim, part);
  if (part[1] > room_ - 24 && !az_text_from_right(s)) {
    from = l->marks[0][0];
    for (int words = 0; from > 0 && words < 2;) words += s[--from] == ' ';
    if (from) from++;
  }
  char text[512];
  snprintf(text, sizeof text, "%s%s", from ? "… " : "", s + from);
  int by = (from ? (int)strlen("… ") : 0) - from;
  az_text(x, y, text, within(dim, room_));
  bool cut = az_text_width(text, dim) > room_;
  for (uint32_t i = 0; i < l->mark_count; i++) {
    int a = l->marks[i][0] + by, b = l->marks[i][1] + by;
    if (a < 0 || b > n + by || b >= (int)sizeof text) continue;
    az_text_part(text, a, b, dim, part);
    if (cut && part[1] > room_ - 14) break;                   // under the …
    az_clip((Rect){x + part[0], y - 16, part[1] - part[0], 24});
    az_text(x, y, text, within(lit, room_));
    az_unclip();
  }
}

// They come up from below, one a little behind the other, and go down with the finger that takes them away.
static float below(int k) { return on.wide || (az_still && !pulled) ? 0 : (1 - clampf(in_.at, 0, 1)) * (on.h * .16f + 9 * fminf(k, 12)); }

static void draw_rows(float alpha) {
  float left = column_left(), w = column_width(), y0 = list_top() - list.at, h = ROW;
  int n = count(), first = n ? row_at(fmaxf(0, list.at - h)) : 0, last = n ? (int)fminf(n, row_at(on.h - y0) + 1) : 0;
  const StreamPlayer *p = stream_player(core);
  int scene = az_scene_begin(on.w, on.h, room(1300));
  for (int i = first; i < last; i++) {
    StreamItem it = *search_item(i);
    if (it.kind == STREAM_ARTIST) continue;
    float y = y0 + row_y(i) + h / 2 + below(i - first), size = 54;
    stand(&it, (Pose){.at = {left + 16 + size / 2 - on.w / 2 + (swipe.what == H_FOUND && swipe.n == i ? swipe.at : 0), on.h / 2 - y, 0}, .yaw = .30f}, size, 1);
  }
  az_scene_end();
  for (int i = first; i < last; i++) {
    StreamItem it = *search_item(i);
    float y = y0 + row_y(i) + below(i - first), m = y + h / 2, x = left + 88, right = left + w - 20;
    Rect r = {left + (on.wide ? -10 : 3), y + 2, w - (on.wide ? -20 : 6), h - 4};
    float in = i == keyed ? 1 : hand(H_FOUND, i);
    if (in > 0) az_fill(r, 14, fade(WHITE, .11f * alpha * in));
    else if (over(r)) az_fill(r, 14, fade(WHITE, .06f * alpha));
    if (it.kind == STREAM_TRACK) x += swipe_draw(H_FOUND, i, r);
    if (it.kind == STREAM_TRACK && ((on.wide && over(r)) || i == keyed || pressed(H_FOUND, i))) about_to(it.id, pressed(H_FOUND, i));
    if (it.kind == STREAM_ARTIST) cover_flat((Rect){left + 16, m - 27, 54, 54}, 27, it.art, alpha, AZ_PERSON);
    bool heard = p && p->track && p->track->id == it.id;
    TextStyle name = type(16.5f, heard ? 680 : 560, alpha);
    char text[256];
    if (!*query && place == MOST_PLAYED) snprintf(text, sizeof text, "%s", it.subtitle);
    else under(text, &it);
    if (in_history()) {
      const StreamPlay *play = history->plays + i;
      time_t at = play->played_at;
      struct tm day;
      char when[32];
      localtime_r(&at, &day);
      strftime(when, sizeof when, "%H:%M", &day);
      snprintf(text + strlen(text), sizeof text - strlen(text), "%s%s", *text ? "  ·  " : "", play->device);
      right -= az_text(right, m + 5, when, at_right(numbers(type(13, 430, .42f * alpha)))) + 12;
    } else if (in_recent()) {
      Rect away = {right - 26, m - 18, 40, 36};
      az_icon(AZ_CLEAR, right - 6, m, 11 * (1 - .2f * hand(H_FORGET, i)), fade(WHITE, (over(away) || pressed(H_FORGET, i) ? .9f : .40f) * alpha));
      right -= 34;
    } else if (it.kind != STREAM_TRACK) {
      az_icon(AZ_RIGHT, right - 4, m, 11, fade(WHITE, .30f * alpha));
      right -= 24;
    }
    const StreamResults *its = *query ? (const StreamResults *)found : NULL;
    const StreamFoundLine *line = its && its->lines ? its->lines[i] : NULL;
    if (line) {                                               // who sings it stands beside its name then
      float room_ = right - x, wide = az_text(x, m - 2, it.title, within(name, room_ * .68f));
      if (*text) az_text(x + wide + 8, m - 2, text, within(type(14, 430, .52f * alpha), room_ - wide - 8));
      draw_line(line, x, m + 18, room_, alpha);
    } else {
      az_text(x, m - 2, it.title, within(name, right - x));
      az_text(x, m + 17, text, within(type(13.5f, 430, .52f * alpha), right - x));
    }
    if (heard) dancing(right - 8, m, fade(name.color, alpha), p->status == STREAM_PLAYING);
    if (alpha <= .9f) continue;
    az_hot((Rect){left, y, w, h}, H_FOUND, i, kept(it.title));
    if (in_recent()) az_hot((Rect){left + w - 50, m - 22, 48, 44}, H_FORGET, i, "Forget");
  }
  az_scene_image((Rect){0, 0, on.w, on.h}, scene, alpha);
  stream_release(p);
  if (in_history() && history)
    for (uint32_t d = 0; d < history->day_count; d++) {
      float y = y0 + row_y((int)history->days[d].first) - DAY + below((int)history->days[d].first - first);
      if (y < -DAY || y > on.h) continue;
      char name[64];
      day_name(name, history->days[d].day);
      az_text(left + 16, y + 30, name, display(16, alpha));
    }
  if (in_recent() && n) {
    Rect all = {left + w - 74, y0 + below(0), 60, 32};
    az_text(left + 16, all.y + 22, "Recent searches", type(14, 600, .55f * alpha));
    az_text(left + w - 20, all.y + 22, "Clear", at_right(type(14, 600, mix(over(all) ? 1 : .7f, .4f, hand(H_FORGET_ALL, 0)) * alpha)));
    if (alpha > .9f) az_hot((Rect){all.x - 10, all.y - 6, all.w + 20, 44}, H_FORGET_ALL, 0, "Clear");
  }
  const StreamResults *r = *query ? (const StreamResults *)found : NULL;
  if (r && r->problem_count) {                                // a service that couldn't answer says why, rather than seeming to have nothing
    float y = y0 + n * h + (n ? 0 : 60);
    const StreamProblem *why = r->problems;
    const StreamAccount *a = stream_account(core);
    bool out = why->service == STREAM_SPOTIFY && a && !a->spotify_web;
    stream_release(a);
    az_icon(AZ_WARN, left + 28, y + 26, 15, fade(WHITE, .6f * alpha));
    az_text(left + 50, y + 31, why->message, within(type(14.5f, 450, .66f * alpha), w - 160));
    Rect go = {left + w - 96, y + 10, 84, 32};
    if (out) az_text(left + w - 20, y + 31, "Connect", at_right(type(14.5f, 640, alpha)));
    if (out && alpha > .9f) az_hot(go, H_PROBLEM, 0, "Connect");
    return;
  }
  const char *none = *query ? finished ? "Nothing found" : NULL : on_shelf() && shelf_items ? "Nothing here yet" : (in_history() || place == MOST_PLAYED) && history ? "Nothing played yet" : NULL;
  if (!n && none && !*query) az_text(left + w / 2, list_top() + 90, none, in_middle(type(17, 520, .5f * alpha)));
  if (!n && *query && finished) az_text(left + w / 2, list_top() + 90, "Nothing found", in_middle(type(17, 520, .5f * alpha)));
}

void search_draw(float leaving) {
  float a = clampf(in_.at, 0, 1) * (1 - ease(leaving, 0, .5f));
  look();
  az_fill((Rect){0, 0, on.w, on.h}, 0, fade(BLACK, ease(in_.at, 0, .6f)));
  az_hot((Rect){0, 0, on.w, on.h}, H_AWAY, 0, NULL);
  draw_rows(ease(a, .2f, 1));
  if (search_on()) scroll_bar(2, &list, on.page, list_top() + 4, on.h - dock_height() - 4, end());
}

void search_chips_draw(float leaving) { draw_chips(ease(clampf(in_.at, 0, 1) * (1 - leaving), .3f, 1)); }

// ---- the head of the first screen

float head_height(void) { return on.wide ? 62 : on.top + 58; }

void head_draw(float alpha) {
  if (alpha <= 0) return;
  float h = on.wide ? 34 : 44, y = on.wide ? 12 : on.top + 4, open = clampf(in_.at, 0, 1);
  float w = on.wide ? fminf(mix(300, 520, open), on.page - 188) : on.w - 32 - h - 10;
  Rect r = {on.wide ? on.page / 2 - w / 2 : 16, y, w, h};
  bool typing = az_typing_is("search");
  az_panel(r, h / 2, alpha);
  float in = typing ? 0 : hand(H_SEARCH, 0);
  if (in > 0) az_fill(r, h / 2, fade(WHITE, .07f * in * alpha));
  float m = y + h / 2, x = r.x + h * .5f;
  az_icon(AZ_SEARCH, x + 2, m, on.wide ? 13 : 16, fade(WHITE, (typing ? .95f : .60f) * alpha));
  TextStyle t = type(on.wide ? 14.5f : 16.5f, 480, (*query ? 1 : .46f) * alpha);
  float tx = x + (on.wide ? 18 : 21), foot = m + (on.wide ? 5 : 5.8f);
  if (!typing || !*query) az_text(tx, foot, *query ? query : "Search", within(t, r.w - 80));
  t.color.a = alpha;
  if (typing) az_field(tx, foot, query, within(t, r.w - 80));
  if (alpha > .5f) az_hot(r, H_SEARCH, 0, "Search");
  if (search_on()) {
    az_icon(AZ_CLEAR, r.x + r.w - h / 2, m, 12 * (1 - .16f * hand(H_CLEAR, 0)), fade(WHITE, .62f * alpha));
    if (alpha > .5f) az_hot((Rect){r.x + r.w - h, r.y, h, h}, H_CLEAR, 0, "Close search");
  }
  float small = 2.5f * hand(H_ME, 0);
  Rect me = {on.page - 16 - h + small, y + small, h - 2 * small, h - 2 * small};
  Cover c = cover("me", h);
  if (c.layer >= 0) az_image(me, me.h / 2, c.layer, alpha * c.in);
  else {
    az_panel(me, h / 2, alpha);
    az_icon(AZ_PERSON, me.x + h / 2, m, h * .40f, fade(WHITE, .8f * alpha));
  }
  az_stroke(me, me.h / 2, over(me) ? 1.5f : .5f, fade(WHITE, (over(me) ? .5f : .18f) * alpha));
  if (alpha > .5f) az_hot(me, H_ME, 0, "Settings");
}

// ---- moving it

bool search_step(float dt) {
  bool moving = false;
  if (!pulled) moving |= az_spring(&in_, dt, .34f, 0);
  if (in_.to <= 0 && in_.at < .004f && *query) {
    *query = 0;
    filter = STREAM_FIND_ALL;
  }
  moving |= scroll_step(&list, end(), dt);
  return moving;
}
void search_drag(float dy, float speed) {
  if (!pulled && (dy < 0 || list.at > 0)) {
    scroll_catch(&list);
    scroll_drag(&list, dy, speed, end(), on.h);
    if (list.at >= 0) return;
    list = (Scroll){};
  }
  pulled = true;
  in_.at = clampf(in_.at - dy / (on.h * .5f), 0, 1);
  in_.speed = 0;
}
Scroll *search_scroll(void) { return &list; }
void search_drop(float speed, bool gone) {
  if (!gone && pulled && (in_.at < .80f || speed > 500)) search_end();
  pulled = false;
}
void search_wheel(AzWheel how, float dy) { scroll_wheel(&list, how, dy, end()); }

void search_open(int n) {
  const StreamItem *it = search_item(n);
  if (!it) return;
  StreamItem picks = *it;
  const char *by = !*query && place == MOST_PLAYED ? strstr(it->subtitle, "  ·  ") : NULL;   // how often it was played is of today
  if (!*query && place == MOST_PLAYED) picks.subtitle = by ? by + strlen("  ·  ") : "";
  stream_pick(core, &picks);
  if (it->kind == STREAM_TRACK) {
    if (!on.wide) az_type_end();                              // what plays shows where the keyboard was
    stream_play_item(core, it->id, false, answered, NULL);
    return;
  }
  az_type_end();
  page_open(it, (Spot){.x = column_left() + 43, .y = list_top() - list.at + row_y(n) + ROW / 2, .size = 54, .yaw = .30f});
}
void search_forget(int n) {
  const StreamItem *it = n < 0 ? NULL : search_item(n);
  stream_forget_picked(core, it ? it->id : 0);
}
bool search_key(int key) {
  int n = count();
  if (scroll_page(&list, key, on.h - list_top() - dock_height() - ROW, end())) return true;
  if (key == 'd' || key == 'u') {
    keyed = (int)clampf(keyed + (key == 'd' ? 1 : -1), -1, n - 1);
    float y = keyed < 0 ? 0 : row_y(keyed), view = on.h - list_top() - dock_height() - ROW;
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
    filter = finds[n < FILTERS ? n : 0];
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
  finished = pulled = false;
  *query = 0;
  in_ = (Spring){};
  history = NULL;
  ranked_n = 0;
  search = NULL;
  shelf_open = NULL;
  history_feed = NULL;
}
