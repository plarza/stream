// The bar along the whole foot: what plays, and its own top edge is how far it is.
#include "app.h"

static Spring here, grown;
// The song in the hand. It is heard as it is moved through: `hears` is where, which goes on from under a finger that rests.
static struct { bool on, lost; StreamGrip how; StreamId of; float to, hears; double moved; } hand;
static float seek_from = -1;
static double sought;

static float now_plays(StreamId *id) {                        // and how many seconds it has
  const StreamPlayer *p = stream_player(core);
  *id = p && p->track ? p->track->id : 0;
  float total = p && p->track ? p->track->duration_ms / 1000.f : 0;
  stream_release(p);
  return total;
}
static void take(StreamGrip how) {
  StreamId id;
  float total = now_plays(&id);
  if (total <= 0) return;
  hand.hears = song_at();
  hand = (typeof(hand)){.on = true, .how = how, .of = id, .to = hand.hears / total, .hears = hand.hears, .moved = on.now};
  stream_take(core, how);
  host.wish(UI_HELD, "1");
}
static void let_go(bool there) {
  if (!hand.on) return;
  hand.on = false;
  stream_let_go(core, there, (uint32_t)(hand.hears * 1000));
  host.wish(UI_HELD, "");
  if (there) seek_from = hand.hears, sought = on.now;
}
// Where the hand has it now is heard, and answers where that is.
static void hold(float total) {
  float to = hand.to * total, hears = stream_move(core, (uint32_t)(to * 1000)) / 1000.f;
  hand.hears = hand.how == STREAM_BY_LINE && on.now - hand.moved > .10 && hears >= to && hears < to + 60 ? fminf(hears, total) : to;
}
void dock_reset(void) {
  hand = (typeof(hand)){};
  seek_from = -1;
}

float dock_height(void) { return ((on.wide ? 76 : 70) + (on.wide ? 0 : fmaxf(on.foot - 6, 10))) * clampf(here.at, 0, 1); }
bool scrubbing(void) { return hand.on; }

float song_at(void) {
  if (hand.on) return hand.hears;
  // Where it was let go is where it is, until the core has got there.
  if (seek_from >= 0 && on.now - sought < .25) return seek_from;
  return stream_position_ms(core) / 1000.f;
}

// Another song plays: then the finger has nothing, until it comes down again.
static bool still_has(float *total) {
  StreamId id;
  *total = now_plays(&id);
  if (hand.on && hand.of != id) let_go(false), hand.lost = true;
  return !hand.lost && *total > 0;
}

void scrub(AzPhase phase, float x, AzHot h) {
  float total;
  if (phase == AZ_TOUCH) hand.lost = false, take(STREAM_BY_LINE);
  if (!still_has(&total) || !hand.on) return;
  float to = clampf((x - h.r.x) / fmaxf(h.r.w, 1), 0, 1);
  if (to != hand.to) hand.to = to, hand.moved = on.now;
  hold(total);
  if (phase >= AZ_UP) let_go(phase == AZ_UP);
}

static void move_by(AzPhase phase, float seconds, StreamGrip how) {
  float total;
  if (phase == AZ_TOUCH) return (void)(hand.lost = false);
  if (!still_has(&total)) return (void)(hand.lost = hand.lost && phase < AZ_UP);
  if (!hand.on && phase == AZ_MOVE) take(how);
  if (!hand.on) return;
  if (seconds != 0) hand.to = clampf(hand.hears / total + seconds / total, 0, 1), hand.moved = on.now;   // from where it has gone on to
  if (seconds != 0) hold(total);
  if (phase >= AZ_UP) let_go(phase == AZ_UP);
}
void scrub_part(AzPhase phase, float part) {
  StreamId id;
  move_by(phase, part * now_plays(&id), STREAM_BY_LINE);
}
void scrub_by(AzPhase phase, float seconds) { move_by(phase, seconds, STREAM_BY_LINE); }
void scrub_turn(AzPhase phase, float seconds) { move_by(phase, seconds, STREAM_BY_RECORD); }

// ---- how loud

static float volume = 1, before_mute = 1;
void ui_volume(float v) { volume = clampf(v, 0, 1); }
static void louder(float v, bool keep) {
  volume = clampf(v, 0, 1);
  stream_set_volume(core, volume);
  char text[16];
  snprintf(text, sizeof text, "%.4f", volume);
  if (keep) host.wish(UI_VOLUME, text);
}
void volume_set(float x, AzHot h) { louder((x - h.r.x - 10) / fmaxf(h.r.w - 20, 1), true); }
float volume_now(void) { return volume; }
void volume_nudge(float by) { louder(volume + by, true); }
void volume_mute(void) {
  if (volume > 0) before_mute = volume;
  louder(volume > 0 ? 0 : before_mute, true);
}
static void draw_volume(float x, float y, float w) {
  button(volume > 0 ? AZ_LOUD : AZ_MUTE, x - 26, y, 14, fade(WHITE, .8f), H_MUTE, volume > 0 ? "Mute" : "Unmute");
  az_slider((Rect){x - 10, y - 16, w + 20, 32}, volume, 1, H_VOLUME, "Volume");
}

bool dock_step(float dt) {
  const StreamPlayer *p = stream_player(core);
  here.to = p && p->track;
  bool playing = p && p->status == STREAM_PLAYING;
  stream_release(p);
  float total;
  if (hand.on && still_has(&total)) hold(total);
  grown.to = hand.on && !player_is_open();
  if (on.wide && dock_height() > 0) grown.to = grown.to || (on.py > on.h - dock_height() - 10 && on.py < on.h - dock_height() + 12);
  bool moving = az_moves(&here, dt, AZ_FEEL_SHEET);
  moving |= az_moves(&grown, dt, AZ_FEEL_QUICK);
  // The line moves by half a pixel at most between two of these; nothing else wakes the screen for it.
  if (playing && !player_is_open()) az_wake_in(.25f);
  return moving || hand.on;
}

void dock_draw(float away) {
  const StreamPlayer *p = stream_player(core);
  const StreamTrack *t = p ? p->track : NULL;
  float h = dock_height();
  if (!t || h < 1) {
    stream_release(p);
    return;
  }
  float y = on.h - h + (h + 40) * away, row = on.wide ? 76 : 70, m = y + row / 2 + 1;
  Rect all = {0, y, on.w, h + 40};
  if (on.wide) az_at_once = away < .05f ? (Rect){0, y, on.w, h} : (Rect){};
  az_behind(all);
  az_glass((Rect){-80, y, on.w + 160, h + 120}, 0, (Glass){.kind = GLASS_DARK});
  az_fill(all, 0, fade(RGB(0x060607), .74f));
  float in = on.wide ? 0 : az_press(H_BAR, 0);
  if (on.wide && az_under_mouse(H_BAR, 0)) in = .5f;
  if (in > 0) az_fill((Rect){0, y, on.w, h}, 0, fade(WHITE, .06f * in));
  if (away < .05f) az_hot((Rect){0, y, on.w, h}, H_BAR, 0, "Now playing");
  bool playing = p->status == STREAM_PLAYING;

  // The edge.
  float total = fmaxf(t->duration_ms / 1000.f, 1), at = clampf(song_at() / total, 0, 1), thick = mixf(2, 5, grown.at);
  float come = 0;
  int strip = grown.at > .01f ? strip_of(t, &come) : -1;      // under the mouse the song stands up on it
  if (strip >= 0 && come > 0) {
    float up = grown.at * come, high = mixf(thick, 44, up);
    az_gradient((Rect){0, y - 46, on.w, 46}, 0, fade(BLACK, 0), fade(BLACK, .82f * up), 0, 1);
    az_wave((Rect){0, y - high / 2, on.w, high}, strip, at, up, 2, hand.on ? 1 : 0, WHITE, fade(WHITE, .30f));
  } else {
    az_fill((Rect){0, y - thick / 2, on.w, thick}, 0, fade(WHITE, .14f));
    az_fill((Rect){0, y - thick / 2, on.w * at, thick}, 0, WHITE);
  }
  if (on.wide && away < .05f) az_hot((Rect){0, y - 12, on.w, 26}, H_SCRUB, 0, "Position");   // a finger moves through the song in the player
  if (grown.at > .02f) {
    char text[16];
    float to = hand.on ? at : clampf(on.px / on.w, 0, 1), x = clampf(on.w * to, 40, on.w - 40);
    clock_text(text, to * total);
    az_fill((Rect){x - 30, y - 62, 60, 28}, 14, fade(RGB(0x202023), grown.at));
    az_text(x, y - 43, text, in_middle(numbers(type(13, 600, grown.at))));
  }

  float s = on.wide ? 50 : 48, left = on.wide ? 20 : 14;
  float x = left + s + 14, w = on.wide ? fminf(fminf(on.w * .26f, 380), on.w / 2 - 116 - 22 - 46 - x) : on.w - x - 118;
  // On a phone the song can be pulled aside, and the next one or the one before comes along.
  float pulled = on.wide ? 0 : player_pulled(), go = on.w - 118;
  if (!on.wide) az_clip((Rect){0, y, go, h});
  for (int k = -1; k <= 1; k++) {
    const StreamTrack *u = k < 0 ? p->before : k > 0 ? p->after : t;
    float dx = (pulled + k) * go;
    if (!u || (k && fabsf(pulled) < .001f) || fabsf(dx) >= go) continue;
    static AzChanging picture;
    float come = k || on.wide || fabsf(pulled) > .02f ? 1 : az_changes(&picture, art_of_song(u));
    if (come < 1 && (az_still || player_in() < .002f)) cover_flat((Rect){left + dx, m - s / 2, s, s}, 5, picture.was, 1, AZ_NOTE);
    if (on.wide || k || (az_still || player_in() < .002f)) cover_flat((Rect){left + dx, m - s / 2, s, s}, 5, art_of_song(u), come, AZ_NOTE);   // or it is on its way to the player
    if (!k && !on.wide) {                                     // another song takes this one's place
      static AzTurning name;
      float now = az_turns(&name, u->id, u->title, who(u)), gone = 1 - ease(now, 0, .5f), come = ease(now, .3f, 1);
      if (fabsf(pulled) > .02f) gone = 0, come = 1;
      if (gone > .004f) {
        az_text(x + dx, *name.was[1] ? m - 2 : m + 5, name.was[0], within(type(16, 640, gone), w));
        az_text(x + dx, m + 16, name.was[1], within(type(13.5f, 430, .56f * gone), w));
      }
      az_crawl(x + dx, *who(u) ? m - 2 : m + 5, w, u->title, type(16, 640, come));
      az_text(x + dx, m + 16, who(u), within(type(13.5f, 430, .56f * come), w));
      continue;
    }
    az_crawl(x + dx, *who(u) ? m - 2 : m + 5, w, u->title, type(on.wide ? 15 : 16, 640, 1));
    if (on.wide && away < .05f) names(u, x, m + 16, w, type(13.5f, 430, .56f));
    else az_text(x + dx, m + 16, who(u), within(type(13.5f, 430, .56f), w));
  }
  if (!on.wide) az_unclip();
  if (on.wide && away < .05f) {                               // under the mouse its cover says that it opens
    Rect art = {left, m - s / 2, s, s};
    if (az_over(art)) {
      az_fill(art, 5, fade(BLACK, .45f));
      az_icon(AZ_RISE, left + s / 2, m, 18, WHITE);
    }
    button(AZ_PLUS, x + fminf(w, fmaxf(az_text_width(t->title, type(15, 640, 1)), az_text_width(who(t), type(13.5f, 430, 1)))) + 22, m, 15, fade(WHITE, .8f), H_ADD, "Add to playlist");
  }

  if (!on.wide) {
    button(playing ? AZ_PAUSE : AZ_PLAY, on.w - 84, m, 25, WHITE, H_TOGGLE, playing ? "Pause" : "Play");
    button(AZ_NEXT, on.w - 34, m, 21, WHITE, H_NEXT, "Next");
    stream_release(p);
    return;
  }
  float c = on.w / 2;
  button(AZ_SHUFFLE, c - 116, m, 15, p->shuffle ? WHITE : fade(WHITE, .42f), H_SHUFFLE, "Shuffle");
  button(AZ_PREV, c - 62, m, 20, WHITE, H_PREVIOUS, "Previous");
  button(playing ? AZ_PAUSE : AZ_PLAY, c, m, 28, WHITE, H_TOGGLE, playing ? "Pause" : "Play");
  button(AZ_NEXT, c + 62, m, 20, WHITE, H_NEXT, "Next");
  button(AZ_REPEAT, c + 116, m, 15, p->repeat ? WHITE : fade(WHITE, .42f), H_REPEAT, "Repeat");
  char now[16], whole[16], both[40];
  clock_text(now, song_at());
  clock_text(whole, total);
  snprintf(both, sizeof both, "%s / %s", now, whole);
  bool room_ = on.w > 1100;
  float r = on.w - 30, lift = away < .05f ? 1 : 0, wide = room_ ? 92 : 64;
  if (lift) draw_volume(r - wide, m, wide);
  r -= wide + 66;
  button(AZ_AIRPLAY, r, m, 17, fade(WHITE, .8f), H_ROUTE, "Play on");
  button(AZ_QUEUE, r - 44, m, 17, beside_open() && beside_mode() == PLAYER_QUEUE ? WHITE : fade(WHITE, .55f), H_QUEUE, "Queue");
  button(AZ_LYRICS, r - 88, m, 17, beside_open() && beside_mode() == PLAYER_LYRICS ? WHITE : fade(WHITE, .55f), H_LYRICS, "Lyrics");
  if (on.w > 1180) az_text(r - 120, m + 5, both, at_right(numbers(type(13, 450, .46f))));
  stream_release(p);
}
