// The whole of it: which screen is on top, and what a finger, a wheel or a key does there.
#include "app.h"

Screen on = {.px = -1, .py = -1};
StreamCore *core;
UiHost host;

static void undone(void *context, const StreamAnswer *a);
void say(const char *text) { az_say(text, NULL, NULL); }
static void undo(void) { stream_undo(core, undone, NULL); }
void say_undo(const char *text) { az_say(text, "Undo", undo); }

// What is dragged in a window: songs, or all of a record. `own`: a song within its own list.
static struct { StreamId *ids; StreamList songs; char title[128], art[256]; bool on, own; float x, y; } load;
static void undone(void *context, const StreamAnswer *a) {
  (void)context;
  say(a->error == STREAM_OK ? a->text : a->message);
  host.wish(UI_FELT, a->error == STREAM_OK ? "done" : "no");
}
void answered(void *context, const StreamAnswer *a) {
  (void)context;
  if (a->error != STREAM_OK) say(a->message), host.wish(UI_FELT, "no");
}

void open_thing(const StreamItem *it) {
  if (!it) return;
  az_menu_close();
  az_choices_close();
  see_cover_end();
  player_close();
  if (it->kind == STREAM_TRACK) {
    stream_play_item(core, it->id, false, answered, NULL);
    return;
  }
  int place = shelf_place(it->id);
  page_open(it, place >= 0 && !pages_open() && !search_on() ? wall_spot(place) : (Spot){.x = on.w / 2, .y = on.h + 140, .size = 140});
}

// What a song says of its album or artist is enough to open them with: their pages know the rest, or ask for it.
void open_album_of(const StreamTrack *t) {
  if (t->album_id) open_thing(&(StreamItem){.id = t->album_id, .kind = STREAM_ALBUM, .source = stream_source_of(t->album_id), .title = t->album, .subtitle = t->artist, .art = t->art});
}
void open_artist(StreamId id, const char *name) {
  if (id) open_thing(&(StreamItem){.id = id, .kind = STREAM_ARTIST, .source = stream_source_of(id), .title = name ? name : "", .subtitle = "Artist"});
}

// ---- the clipboard

static char *copied;
static StreamId *copied_ids;
static uint32_t copied_n;
StreamId pasting;
void copied_songs(const char *text, StreamList songs) {
  free(copied);
  copied = strdup(text);
  copied_n = songs.count;
  copied_ids = realloc(copied_ids, (copied_n + 1) * sizeof *copied_ids);
  memcpy(copied_ids, songs.ids, copied_n * sizeof *copied_ids);
}
void ui_pasted(const char *text) {
  if (!core || !text) return;
  if (!pasting) return settings_link(text);
  StreamId to = pasting;
  pasting = 0;
  if (!copied || strcmp(copied, text)) {                      // not ours: links to songs on Spotify are songs too
    copied_n = 0;
    copied_ids = realloc(copied_ids, (strlen(text) / 5 + 1) * sizeof *copied_ids);
    for (const char *at = text; (at = strstr(at, "track"));) {
      char id[40] = "spotify:track:";
      at += 5;
      if (*at) at++;                                          // the ":" or "/"
      size_t n = strspn(at, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz");
      if (n != 22) continue;
      memcpy(id + 14, at, n);
      copied_ids[copied_n++] = stream_id(id);
    }
    free(copied);
    copied = strdup(text);
  }
  if (!copied_n) return say("Copy songs to paste them here");
  stream_add_songs(core, to, stream_these(copied_ids, copied_n), answered, NULL);
  char what[48];
  snprintf(what, sizeof what, copied_n == 1 ? "Added 1 song" : "Added %u songs", copied_n);
  say(what);
}

// ---- a frame

// Nothing yet: where music can come from.
static void draw_empty(float a) {
  az_pill((Rect){on.page / 2 - 96, on.h / 2 - 54, 192, 48}, "Connect Spotify", true, a, H_CONNECT, 0);
  if (on.wide) az_pill((Rect){on.page / 2 - 104, on.h / 2 + 8, 208, 48}, "Add a music folder", false, a, H_FOLDERS, 0);
}

// With the mouse, what it carries: one cover, and how many there are.
static void draw_load(void) {
  if (!load.on || (load.own && load.x <= on.page)) return;
  float x = load.x + 10, y = load.y + 8;
  TextStyle t = {.size = 13.5f, .weight = 600, .color = WHITE, .max = 200};
  float wide = fminf(az_text_width(load.title, (TextStyle){.size = 13.5f, .weight = 600}), 200) + 58;
  if (x + wide > on.w - 8) x = load.x - wide - 6;
  az_shadow((Rect){x, y + 6, wide, 44}, 12, 20, fade(BLACK, .6f));
  az_fill((Rect){x, y, wide, 44}, 12, RGB(0x242428));
  cover_flat((Rect){x + 6, y + 6, 32, 32}, 4, load.art, 1, AZ_NOTE);
  az_text(x + 46, y + 27, load.title, t);
}

static void draw(float w, float h, float scale, double now, Rect safe) {
  if (!core) return;
  on.scale = scale;
  on.w = w;
  on.h = h;
  on.top = on.wide ? 0 : safe.y;
  on.foot = on.wide ? 0 : h - safe.y - safe.h;
  on.now = now;
  on.page = w - beside_width();
  covers_frame();
  kept_frame();
  feeds_frame();
  on.px = az_mouse().x, on.py = az_mouse().y;
  az_at_once = (Rect){};

  float player = clampf(player_in(), 0, 1), opened = pages_open() ? clampf(page_in(0), 0, 1) : 0;
  bool player_covers = player >= .985f;
  int all = on.wide ? 0 : az_card_begin(), lowest = on.wide ? 0 : az_card_begin();
  int from = 0;                                               // the first page that isn't wholly under another
  for (int i = 0; i < pages_open(); i++)
    if (page_in(i) >= .985f) from = i;
  bool covered = player_covers || (pages_open() && page_in(from) >= .985f);
  float away = on.wide ? fmaxf(opened, player * .9f) : 0;
  library_frame(covered || search_on());
  int things;
  shelf(&things);

  if (!covered) {
    // One of the two is under the other: only what can be seen is drawn.
    if (search_in() < .985f) {
      wall_draw(fmaxf(away, search_in()));
    } else az_scene_skip();
    if (search_in() > .003f) search_draw(away);
    else az_scene_skip();
    float a = 1 - ease(away, 0, .35f), solid = search_on() ? head_height() + 34 : head_height() * .0f;   // nothing is read through the filters
    if (!things && library_known() && !search_on()) draw_empty(a);
    if (a > 0) {
      Rect strip = {0, 0, w, head_height() + (search_on() ? 38 : 0) + (16)};
      {
        az_behind(strip);
        az_edge(strip, 14, fade(BLACK, .95f * a), 0, -1);
        if (solid > 0) az_fill((Rect){0, 0, w, solid}, 0, fade(BLACK, a * ease(search_in(), .5f, 1)));
        az_gradient((Rect){0, solid, w, solid > 0 ? 18 : head_height()}, 0, fade(BLACK, (solid > 0 ? ease(search_in(), .5f, 1) : .8f) * a), fade(BLACK, 0), 0, 1);
      }
      if (search_in() > .3f) search_chips_draw(away);
      az_behind((Rect){0, 0, w, head_height()});
      head_draw(a);
    }
  } else {
    az_scene_skip();
    az_scene_skip();
  }

  float over_all = 0;                                         // one may be on its way back while the next one comes
  for (int i = 0; i < pages_open(); i++) over_all = fmaxf(over_all, page_over(i));
  if (!on.wide) steps_back(lowest, covered ? 0 : over_all);

  int drawn = 0;
  if (!player_covers)
    for (int i = from; i < pages_open() && drawn < 2; i++, drawn++) {
      int under = on.wide ? 0 : az_card_begin();
      page_draw(i);
      if (!on.wide) steps_back(under, page_over(i + 1));
    }
  for (; drawn < 2; drawn++) {
    az_scene_skip();
    az_scene_skip();
  }
  if (!player_covers) {
    if (beside_width() > 0) beside_draw();
    dock_draw(on.wide ? ease(player, 0, .3f) : 0);
  }
  if (!on.wide) steps_back(all, player_covers || player <= .002f ? 0 : player_over());
  if (player > .002f) player_draw();
  seen_cover_draw();
  draw_load();
  // Over what plays it is at the top: its buttons are at the foot. Over the keyboard, where there is one.
  if (player_in() > .5f) az_say_over(on.page / 2, on.top + 18, true);
  else az_say_over(on.page / 2, az_typing() && !on.wide ? on.h * .5f : on.h - dock_height() - (dock_height() ? 0 : on.foot) - 18, false);
}

static bool step(float dt, double now) {
  if (!core) return false;
  on.now = now;
  bool was = on.moving, slow = on.slow;
  on.moving = on.slow = false;
  library_frame(false);
  settings_frame();
  bool moving = was;
  on.px = az_mouse().x, on.py = az_mouse().y;
  moving |= beside_step(dt);
  on.page = on.w - beside_width();
  moving |= wall_step(dt);
  moving |= search_step(dt);
  moving |= page_step(dt);
  moving |= dock_step(dt);
  moving |= player_step(dt);
  moving |= seen_cover_step(dt);
  moving |= swipe_step(dt);
  const StreamPlayer *p = stream_player(core);
  hear_step(dt, p && p->status == STREAM_PLAYING);
  stream_release(p);
  moving = moving || on.moving || scrubbing();
  static double lively;                                       // between two pushes of a wheel nothing moves, and it isn't over
  if (moving || az_hand_down() || now < lively) lively = now;
  az_calm = now - lively > .25;
  return moving || slow || on.slow;
}

// ---- a finger

static Feed *open_feed(void) { return page_feed(); }

static bool hold(AzHot h) {
  int n;
  const StreamItem *all = shelf(&n);
  const StreamItem *it = NULL;
  Feed *f = open_feed();
  const StreamPlayer *p = stream_player(core);
  switch (h.what) {
  case H_ROW:
  case H_ROW_MORE:
    if (f && f->picked_n > 1 && row_picked(f, h.n)) choices_for_picked(f, picked_songs(f, h.n));
    else if (f && feed_track(f, h.n)) choices_for_track(feed_track(f, h.n), f, f->rows && h.n < (int)f->rows->count ? f->rows->rows[h.n].key : 0);
    break;
  case H_ITEM:
  case H_ITEM_PLAY: it = h.n < n ? all + h.n : NULL; break;
  case H_FOUND: it = search_item(h.n); break;
  case H_RELEASE: it = page_release_item(h.n); break;
  case H_SEE_COVER: it = f && f->page ? &f->page->item : NULL; break;
  case H_BAR:
  case H_COVER:
  case H_PLAYER_MORE:
    if (p && p->track) choices_for_track(p->track, NULL, 0);
    break;
  default: stream_release(p); return false;
  }
  if (it) choices_for_item(it);
  host.wish(UI_FELT, "grab");
  stream_release(p);
  return true;
}

static void toggle_download(Feed *f) {
  if (!f || !f->page) return;
  if (f->page->coming) stream_stop_download(core, feed_list(f));   // what is here already stays
  else if (f->page->downloaded >= f->page->can_download) {
    stream_remove_download(core, feed_list(f));
    say("Download removed");
  }
  else stream_download(core, feed_list(f), answered, NULL);
}

static void play_feed(Feed *f, bool shuffled) {
  if (!f) return;
  bool now;
  if (!shuffled && plays_from(f->id, &now)) stream_toggle(core);
  else if (f->page && f->page->item.kind == STREAM_SHOW) stream_play_item(core, f->id, shuffled, answered, NULL);
  else stream_play(core, feed_list(f), feed_order(f), 0, f->page ? &f->page->item : NULL, shuffled, answered, NULL);
}


static void act(AzHot h, float x, float y) {
  (void)x;
  if (!core) return;
  Feed *f = open_feed();
  const StreamPlayer *p = stream_player(core);
  const StreamTrack *t = p ? p->track : NULL;
  int n;
  const StreamItem *all = shelf(&n);
  switch (h.what) {
  case H_SEARCH: search_begin(NULL); break;
  case H_CLEAR: search_end(); break;
  case H_ME: settings_open(""); break;
  case H_SHORTCUT: search_shortcut(h.n); break;
  case H_ITEM:
    if (h.n >= n) break;
    if (all[h.n].kind == STREAM_TRACK) stream_play_item(core, all[h.n].id, false, answered, NULL);
    else page_open(all + h.n, wall_spot(h.n));
    break;
  case H_ITEM_PLAY:
    if (h.n >= n) break;
    if (plays_from(all[h.n].id, NULL)) stream_toggle(core);
    else stream_play_item(core, all[h.n].id, false, answered, NULL);
    break;
  case H_FOUND: search_open(h.n); break;
  case H_RELEASE: page_release(h.n); break;
  case H_NEWEST: page_newest(h.r.y + h.r.h / 2); break;
  case H_ROW:
    if (f) press_row(f, h.n);
    break;
  case H_ROW_MORE:
  case H_PLAYER_MORE: hold(h); break;
  case H_ROW_NEXT:
    if (!f) break;
    stream_play_next(core, picked_songs(f, h.n), answered, NULL);
    say("Plays next");
    host.wish(UI_FELT, "done");
    break;
  case H_SEE_COVER:
    if (f) see_cover(page_art(), page_cover_spot());
    break;
  case H_PILL: page_pill(h.n); break;
  case H_FIND: page_find(); break;
  case H_FIND_END:
    page_find_end();
    break;
  case H_BIO:
    if (f) f->all = !f->all;
    break;
  case H_AGAIN:
    if (f) feed_again(f);
    break;
  case H_PIN:
    if (f && f->page) stream_set_pinned(core, &f->page->item, !stream_is_pinned(core, f->id));
    break;
  case H_STOP_DOWNLOADS: stream_stop_downloads(core); break;
  case H_FORGET: search_forget(h.n); break;
  case H_FORGET_ALL: search_forget(-1); break;
  case H_PROBLEM: settings_open("Spotify"); break;
  case H_QUEUE_CLEAR: stream_queue_clear(core); break;
  case H_ROUTE: {
    char where[64];
    snprintf(where, sizeof where, "%.0f %.0f %.0f %.0f", h.r.x, h.r.y, h.r.w, h.r.h);
    host.wish(UI_ROUTE, where);
    break;
  }
  case H_COLOURS: {
    const char *key = on.wide ? "visualizerMac" : "visualizer";
    stream_set_app_preference(core, key, preference_on(key, !on.wide) ? "false" : "true");
    break;
  }
  case H_MUTE: volume_mute(); break;
  case H_BESIDE_AWAY: beside_close(); break;
  case H_SCRUB:                                               // the top edge of the bar on a phone: touched, not moved
    if (on.wide || player_is_open()) break;
    [[fallthrough]];
  case H_BAR: player_open(PLAYER_COVER); break;
  case H_TOGGLE: stream_toggle(core); break;
  case H_NEXT: stream_next(core); break;
  case H_PREVIOUS: stream_previous(core); break;
  case H_SHUFFLE: stream_set_shuffle(core, !(p && p->shuffle)); break;
  case H_REPEAT: stream_set_repeat(core, !(p && p->repeat)); break;
  case H_LYRICS: beside_choose(PLAYER_LYRICS); break;
  case H_QUEUE: beside_choose(PLAYER_QUEUE); break;
  case H_ADD:
    if (t) choose_playlist(stream_these(&t->id, 1));
    break;
  case H_DISC:
  case H_COVER:
    if (t) open_album_of(t);
    break;
  case H_WHO_ELSE:
    if (t && h.n < (int)t->artist_count) open_artist(t->artists[h.n].id, t->artists[h.n].name);
    break;
  case H_WHO: {
    if (player_is_open() || y > on.h - dock_height()) {
      if (t) open_artist(t->artist_id, t->artist_count ? t->artists[0].name : t->artist);
    } else if (f && f->page) open_artist(f->page->by.id, f->page->by.name);
    break;
  }
  case H_SLEEVE: player_mode(PLAYER_COVER); break;
  case H_LINE: player_line(h.n); break;
  case H_JUMP: queue_jump(h.n); break;
  case H_TAKE_OUT: queue_take_out(h.n); break;
  case H_PLAY: play_feed(f, false); break;
  case H_PLAY_SHUFFLED: play_feed(f, true); break;
  case H_DOWNLOAD: toggle_download(f); break;
  case H_SAVE:
    if (f && f->page) stream_set_saved(core, f->id, !f->page->saved, answered, NULL);
    break;
  case H_MORE:
    if (f && f->page) choices_for_item(&f->page->item);
    else if (f) choose_sort(f);
    break;
  case H_SORT:
    if (f) sort_feed(f, (StreamSort)h.n);
    break;
  case H_CONNECT: settings_open("Spotify"); break;
  case H_FOLDERS: settings_open("Music folders"); break;
  case H_SONG_OUT:
    if (f && f->rows && h.n < (int)f->rows->count) take_out(f->id, &f->rows->rows[h.n].key, 1);
    break;
  case H_DONE:
    if (f) f->editing = false;
    break;
  case H_TOP: page_top(); break;
  case H_CLOSE: player_close(); break;
  default: az_type_end();
  }
  static const bool felt[] = {[H_ROW] = 1, [H_TOGGLE] = 1, [H_NEXT] = 1, [H_PREVIOUS] = 1, [H_PLAY] = 1, [H_PLAY_SHUFFLED] = 1, [H_SHUFFLE] = 1, [H_REPEAT] = 1, [H_SAVE] = 1};
  if (h.what < (int)sizeof felt && felt[h.what]) host.wish(UI_FELT, NULL);
  stream_release(p);
}

void swiped(int what, int n, bool right) {
  Feed *f = page_feed();
  const StreamItem *it = what == H_FOUND ? search_item(n) : NULL;
  if (what == H_JUMP) {
    if (!right) return queue_take_out(n);
    const StreamQueue *q = stream_queue(core);
    const StreamTrack *t = queue_track(n);
    if (t) stream_play_next(core, stream_these(&t->id, 1), answered, NULL);
    stream_release(q);
  } else if (what == H_ROW && f && !right) return take_out_picked(f, n);
  else if (what == H_ROW && f) stream_play_next(core, picked_songs(f, n), answered, NULL);
  else if (it && it->kind == STREAM_TRACK) stream_play_next(core, stream_these(&it->id, 1), answered, NULL);
  say("Plays next");
  host.wish(UI_FELT, "done");
}

// ---- what follows the hand, where that isn't a list

// Something in a window is taken along: a song within its own list, or whatever can be put into another.
static bool can_drop(StreamId playlist) { return !strncmp(stream_text(playlist), "stream:playlist:", 16); }
static bool lift_load(const AzHand *hand) {
  AzHot h = hand->on;
  if (thing_key(h.what, h.n) != hand->which) return false;
  Feed *f = page_feed();
  int n;
  const StreamItem *all = shelf(&n), *it = h.what == H_ITEM && h.n < n ? all + h.n : h.what == H_FOUND ? search_item(h.n) : h.what == H_RELEASE ? page_release_item(h.n) : NULL;
  const StreamTrack *t = h.what == H_ROW && f ? feed_track(f, h.n) : NULL;
  if (!t && (!it || it->kind == STREAM_ARTIST || it->kind == STREAM_SHOW)) return false;
  load.songs = t ? picked_songs(f, h.n) : it->kind == STREAM_TRACK ? stream_these(&it->id, 1) : stream_songs_of(it->id);
  if (load.songs.kind == STREAM_THESE) {
    load.ids = realloc(load.ids, (load.songs.count + 1) * sizeof *load.ids);
    memcpy(load.ids, load.songs.ids, load.songs.count * sizeof *load.ids);
    load.songs.ids = load.ids;
  }
  if (load.songs.kind == STREAM_THESE && load.songs.count > 1) snprintf(load.title, sizeof load.title, "%u songs", load.songs.count);
  else copy_text(load.title, sizeof load.title, t ? t->title : it->title);
  copy_text(load.art, sizeof load.art, t ? art_of_song(t) : art_of(it));
  load.own = t && load.songs.count == 1 && song_can_move(f);
  if (load.own) song_grip(f, AZ_TOUCH, h.n, hand->y0, h.r.h);
  return true;
}
static void drop_load(const AzHand *hand) {
  if (beside_open() && beside_mode() == PLAYER_QUEUE && hand->x > on.page) {
    stream_play_later(core, load.songs, answered, NULL);
    return say("Added to the queue");
  }
  const AzHot *h = az_hot_at(hand->x, hand->y);
  int n;
  const StreamItem *all = shelf(&n);
  if (!h || h->what != H_ITEM || h->n >= n || !can_drop(all[h->n].id)) {
    if (h && h->what == hand->on.what && h->n == hand->on.n && !(load.own && song_goes_to() >= 0)) act(*h, hand->x, hand->y);   // a long and shaky click is a click
    return;
  }
  if (load.songs.kind == STREAM_SONGS_OF && load.songs.of == all[h->n].id) return;
  char what[256];
  snprintf(what, sizeof what, "Added to “%.200s”", all[h->n].title);
  stream_add_songs(core, all[h->n].id, load.songs, answered, NULL);
  say_undo(what);
}
static void carry(const AzHand *h) {
  if (h->phase == AZ_TOUCH) return (void)(load.on = lift_load(h), load.x = h->x, load.y = h->y);
  if (!load.on) {                                             // it can't be carried: then it was a click, and a long one
    const AzHot *there = az_hot_at(h->x, h->y);
    if (h->phase == AZ_UP && there && there->what == h->on.what && there->n == h->on.n) act(*there, h->x, h->y);
    return;
  }
  load.on = h->phase < AZ_UP;
  load.x = h->x;
  load.y = h->y;
  bool out = h->x > on.page;
  if (load.own && !out) song_grip(open_feed(), AZ_MOVE, h->on.n, h->y, h->on.r.h);
  bool moved = load.own && song_goes_to() >= 0 && song_goes_to() != h->on.n;
  if (load.own) song_grip(open_feed(), h->phase == AZ_UP && out ? AZ_GONE : h->phase, h->on.n, out ? h->y0 : h->y, h->on.r.h);
  if (h->phase == AZ_UP && !(moved && !out)) drop_load(h);
}

static void take_scrub(const AzHand *h) { scrub(h->phase, h->x, h->on); }
static void take_scrub_across(const AzHand *h) { h->phase == AZ_TOUCH ? scrub_by(AZ_TOUCH, 0) : scrub_part(h->phase, h->phase == AZ_MOVE ? h->dx / fmaxf(h->on.r.w, 1) : 0); }
static void take_volume(const AzHand *h) {
  if (h->phase != AZ_GONE) volume_set(h->x, h->on);
}
static void take_disc(const AzHand *h) {
  bool moved = disc_touch(h->phase, h->x, h->y);
  if (h->phase == AZ_UP && !moved) act(h->on, h->x, h->y);
}
static void take_queued(const AzHand *h) { queue_grip(h->phase, h->on.n, h->y); }
static void take_song(const AzHand *h) { song_grip(open_feed(), h->phase, h->on.n, h->y, h->on.r.h); }
static void take_page(const AzHand *h) {
  if (h->phase < AZ_UP) page_pull(h->dx, h->dy, h->x0, h->y0);
  else page_drop(h->speed.x, h->speed.y, h->phase == AZ_GONE);
}
static void take_player(const AzHand *h) { player_hand(h->phase, h->dy, h->speed.y); }
static void take_bar(const AzHand *h) { player_lift(h->phase, h->dy, h->speed.y); }
static void take_playing(const AzHand *h) {
  if (h->phase != AZ_TOUCH) player_pull(h->phase, h->dx, h->speed.x);
}
static void take_search(const AzHand *h) { search_hand(h->phase, h->dy, h->speed.y); }
static void take_cover(const AzHand *h) {
  if (h->phase == AZ_MOVE) seen_cover_turn(h->dx, h->dy);
}
static void take_row(const AzHand *h) {
  int what = h->on.what;
  if (h->phase == AZ_MOVE) swipe_drag(h->on, h->dx, what == H_JUMP || (what == H_ROW && page_feed() && page_feed()->page && page_feed()->page->yours), h->which);
  if (h->phase >= AZ_UP) swipe_drop(h->phase == AZ_GONE);
}

static AzGrab grab(const AzHand *h) {
  int what = h->on.what;
  if (!core) return NULL;
  if (h->way == AZ_AT_ONCE) {
    if (what == H_DISC) return take_disc;
    if (what == H_GRIP) return take_queued;
    if (what == H_SONG_GRIP) return take_song;
    if (what == H_VOLUME) return take_volume;
    return what == H_SCRUB && on.wide ? take_scrub : NULL;
  }
  if (seeing_cover()) return take_cover;
  if (h->way == AZ_CARRIED) return what == H_ROW || what == H_ITEM || what == H_FOUND || what == H_RELEASE ? carry : NULL;
  bool player = player_is_open(), page = page_is_open();
  if (h->way == AZ_RIGHTWARD && h->x0 < 24 && page && !player) return take_page;   // in from the side: back
  if (h->way == AZ_LEFTWARD || h->way == AZ_RIGHTWARD) {
    if ((what == H_ROW && page && !player) || what == H_JUMP) return take_row;
    if (what == H_FOUND && search_item(h->on.n) && search_item(h->on.n)->kind == STREAM_TRACK) return take_row;
    if (what == H_SCRUB && player) return take_scrub_across;
    return what == H_COVER || what == H_BAR || what == H_SCRUB ? take_playing : NULL;
  }
  if (h->way == AZ_UPWARD && !player && (what == H_BAR || what == H_SCRUB)) return take_bar;
  if (h->way != AZ_PULLED) return NULL;
  return player ? take_player : what == H_BAR || what == H_SCRUB ? NULL : page ? take_page : search_on() ? take_search : NULL;
}

static bool wheel(const AzHot *h, AzWheel how, float dx, float dy) {
  (void)dx;
  if (!core || (h->what != H_VOLUME && h->what != H_MUTE)) return false;
  volume_nudge(-dy * (how == AZ_NOTCH ? 1 / 32.f : 1 / 256.f));
  return true;
}
static void pinch(AzPhase phase, float scale, float x, float y) {
  if (!core) return;
  if (phase >= AZ_UP || (!page_is_open() && !player_is_open() && !search_on() && !az_menu_is_open() && !az_choices_are_open() && !seeing_cover())) wall_pinch(phase, scale, x, y);
}
static void pointer(float x, float y) {
  if (x >= 0) wall_pointed();
  if (x >= 0 && on.w > 0) on.sway = (Vec2){(x / on.w - .5f) * .5f, (.5f - y / on.h) * .3f};   // the light leans after the pointer
}
static void sway(float x, float y) {
  if (az_still) return;
  Vec2 to = {clampf(x * 1.6f, -.5f, .5f), clampf(y * 1.2f, -.4f, .4f)};
  if (hypotf(to.x - on.sway.x, to.y - on.sway.y) < .02f || az_menu_is_open()) return;   // a hand is never quite still
  on.sway = (Vec2){mix(on.sway.x, to.x, .35f), mix(on.sway.y, to.y, .35f)};
  if (!player_is_open() || player_in() < .98f) az_wake();
}

// ---- what is open, from the bottom up, and how each is left

static void edit_end(void) { page_keyed()->editing = false; }
static void pick_end(void) { picked_clear(page_keyed()); }
static int layers(AzLayer *out, int most) {
  int n = 0;
  if (!core) return 0;
#define OPEN(so, ...) if ((so) && n < most) out[n++] = (AzLayer){__VA_ARGS__, NULL, false}
  int over = 0;                                               // what was opened last goes first
  if (search_on() && over++ == beside_over()) OPEN(beside_open(), "Beside", beside_close);
  OPEN(search_on(), "Search", search_end);
  for (int i = 0; i < pages_open(); i++) {
    if (!page_name(i)) continue;
    if (over++ == beside_over()) OPEN(beside_open(), "Beside", beside_close);
    OPEN(true, page_name(i), page_back);
  }
  if (over <= beside_over()) OPEN(beside_open(), "Beside", beside_close);
  Feed *f = page_keyed();
  OPEN(f && f->editing, "Editing", edit_end);
  OPEN(f && f->picked_n, "Picked", pick_end);
  OPEN(f && (az_typing_is("find") || *f->find), "Find", page_find_end);
  OPEN(player_is_open(), "Now playing", player_close);
  OPEN(seeing_cover(), "Cover", see_cover_end);
#undef OPEN
  return n;
}

// ---- keys, but for the ways back

static bool key(int k, bool command) {
  if (!core) return false;
  if (command && k == 'z') return undo(), true;
  if (command) return !player_is_open() && edit_key(page_keyed(), k);
  if (k == 127) return player_is_open() ? on.wide && player_key(k) : !az_typing() && page_is_open() && edit_key(page_keyed(), k);
  if (k == '?') {                                             // a letter typed with no field open
    if (player_is_open()) player_close();
    see_cover_end();
    pages_back();                                             // the search is under them
    search_begin(search_on() ? NULL : "");
    return true;
  }
  if (k == '\t' || k == 25 || seeing_cover()) return false;
  if (player_is_open()) {                                     // five seconds on or back
    if (on.wide && player_key(k)) return true;
    if (!on.wide || (k != 'l' && k != 'r')) return false;
    float to = song_at() + (k == 'r' ? 5 : -5);
    stream_seek(core, (uint32_t)(fmaxf(to, 0) * 1000));
    return true;
  }
  if (search_on() && !page_is_open()) return search_key(k);
  if (az_typing() || !on.wide) return false;
  return page_is_open() ? page_key(k) : wall_key(k);
}
// Two clicks on these are one: what the first opened is not to be touched by the second.
static bool once(int what) { return what == H_ITEM || what == H_ROW || what == H_RELEASE || what == H_NEWEST || what == H_FOUND || what == H_JUMP || what == H_COVER || what == H_DISC; }
static void felt(void) { host.wish(UI_FELT, NULL); }

static void typed(const char *id, const char *text, bool done) {
  if (!core) return;
  if (!strcmp(id, "search")) search_typed(text);
  else if (!strcmp(id, "find")) {
    if (page_feed()) feed_find(page_feed(), text);
  }
  else settings_typed(id, text, done);
}

// ---- for a screen reader

static AzValue value(int what, int n) {
  (void)n;
  AzValue v = {};
  if (!core) return v;
  const StreamPlayer *p = stream_player(core);
  Feed *f = page_feed();
  bool shuffle = p && p->shuffle, repeat = p && p->repeat;
  float total = p && p->track ? p->track->duration_ms / 1000.f : 0;
  stream_release(p);
  switch (what) {
  case H_SCRUB: {
    char at[16], all[16];
    clock_text(at, song_at());
    clock_text(all, total);
    v.kind = AZ_SLIDER;
    snprintf(v.text, sizeof v.text, "%s of %s", at, all);
    break;
  }
  case H_VOLUME:
    v.kind = AZ_SLIDER;
    snprintf(v.text, sizeof v.text, "%d%%", (int)lroundf(volume_now() * 100));
    break;
  case H_SHUFFLE: v = (AzValue){.kind = AZ_SWITCH, .on = shuffle}; break;
  case H_REPEAT: v = (AzValue){.kind = AZ_SWITCH, .on = repeat}; break;
  case H_LYRICS: v = (AzValue){.kind = AZ_SWITCH, .on = beside_open() && beside_mode() == PLAYER_LYRICS}; break;
  case H_QUEUE: v = (AzValue){.kind = AZ_SWITCH, .on = beside_open() && beside_mode() == PLAYER_QUEUE}; break;
  case H_SAVE: v = (AzValue){.kind = AZ_SWITCH, .on = f && f->page && f->page->saved}; break;
  }
  return v;
}
static void nudge(int what, int n, int by) {
  (void)n;
  if (!core) return;
  if (what == H_VOLUME) volume_nudge(by / 16.f);
  if (what == H_SCRUB) stream_seek(core, (uint32_t)(fmaxf(song_at() + by * 15, 0) * 1000));
}

// ---- from outside

AzApp ui_open(StreamCore *c, UiHost h, bool wide) {
  core = c;
  host = h;
  on.wide = wide;
  az_on_text = typed;
  return az_stage((AzStage){.wide = wide, .step = step, .draw = draw, .layers = layers, .act = act, .hold = hold, .grab = grab, .wheel = wheel, .which = thing_key, .once = once, .key = key, .pinch = pinch, .pointer = pointer, .felt = felt, .forgot = covers_forget, .sway = sway, .value = value, .nudge = nudge});
}
// The library is closed: nothing of it is held or shown any more, and nothing is drawn until there is another.
void ui_close(void) {
  if (!core) return;
  az_menu_close();
  while (az_menu_step(1)) {}
  az_choices_reset();
  pages_close();
  search_close();
  library_close();
  wall_close();
  feeds_close();
  player_reset();
  dock_reset();
  az_stage_reset();
  load.on = false;
  swipe = (struct Swipe){.n = -1};
  core = NULL;
}
void ui_say(const char *text) { say(text); }
void ui_show(const StreamItem *item) {
  if (!core) return;
 open_thing(item); }
void ui_search(const char *q) {
  if (!core) return;
  player_close();
  az_choices_close();
  az_menu_close();
  see_cover_end();
  pages_back();
  search_begin(q);
}
void ui_settings(const char *page) {
  if (!core) return;
 settings_open(page); }
void ui_player(int mode) {
  if (!core) return;
  if (mode < 0) player_close();
  else player_open((PlayerMode)mode);
}
bool ui_back(void) {
  if (!core) return false;
  return az_back();
}
int ui_is_beside(void) { return beside_open() ? beside_mode() == PLAYER_LYRICS ? 1 : 2 : 0; }
void ui_beside(int mode) {
  if (core) beside_choose((PlayerMode)mode);
}
void ui_refresh(void) {
  if (core) wall_refresh();
}
void ui_new_playlist(bool import) {
  if (!core) return;
 name_playlist(0, NULL, import); }
bool ui_cover_at(int i, char art[512]) {
  int n = 0;
  const StreamItem *all = core ? shelf(&n) : NULL;
  if (i >= n) return false;
  snprintf(art, 512, "%s", all[i].kind == STREAM_ARTIST ? all[i].art : art_of(all + i));
  return true;
}
void ui_forget_pictures(void) { covers_forget(); }
