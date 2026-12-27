// The bar along the whole foot: what plays, and its own top edge is how far it is.
#include "app.h"

static Spring here, grown;
static bool scrubs;
static float scrub_to, seek_from = -1;
static double sought;

float dock_height(void) { return ((on.wide ? 76 : 70) + (on.wide ? 0 : fmaxf(on.foot - 6, 10))) * clampf(here.at, 0, 1); }
bool scrubbing(void) { return scrubs; }

float song_at(void) {
  const StreamPlayer *p = stream_player(core);
  float total = p && p->track ? p->track->duration_ms / 1000.f : 0;
  stream_release(p);
  if (scrubs) return scrub_to * total;
  // Where it was let go is where it is, until the core has got there.
  if (seek_from >= 0 && on.now - sought < .25) return seek_from;
  return stream_position_ms(core) / 1000.f;
}

void scrub(AzPhase phase, float x, AzHot h) {
  const StreamPlayer *p = stream_player(core);
  float total = p && p->track ? p->track->duration_ms / 1000.f : 0;
  stream_release(p);
  scrub_to = clampf((x - h.r.x) / fmaxf(h.r.w, 1), 0, 1);
  scrubs = phase < AZ_UP;
  if (phase != AZ_UP || total <= 0) return;
  seek_from = scrub_to * total;
  sought = on.now;
  stream_seek(core, (uint32_t)(seek_from * 1000));
}

bool dock_step(float dt) {
  const StreamPlayer *p = stream_player(core);
  here.to = p && p->track;
  bool playing = p && p->status == STREAM_PLAYING;
  stream_release(p);
  grown.to = scrubs && !player_is_open();
  if (on.wide && dock_height() > 0) grown.to = grown.to || (on.py > on.h - dock_height() - 10 && on.py < on.h - dock_height() + 12);
  bool moving = az_spring(&here, dt, .45f, .05f);
  moving |= az_spring(&grown, dt, .24f, 0);
  // The line moves by half a pixel at most between two of these; nothing else wakes the screen for it.
  static double drawn;
  if (playing && !player_is_open() && on.now - drawn > .25) {
    drawn = on.now;
    on.moving = true;
  }
  return moving || scrubs;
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
  az_behind(all);
  az_glass((Rect){-80, y, on.w + 160, h + 120}, 0, (Glass){.kind = GLASS_DARK});
  az_fill(all, 0, fade(RGB(0x060607), .62f));
  if (away < .05f) az_hot((Rect){0, y, on.w, h}, H_BAR, 0, "Now playing");
  Color ink = ink_of(cover(t->art, 0).color);
  bool playing = p->status == STREAM_PLAYING;

  // The edge.
  float total = fmaxf(t->duration_ms / 1000.f, 1), at = clampf(song_at() / total, 0, 1), thick = mix(2, 5, grown.at);
  az_fill((Rect){0, y - thick / 2, on.w, thick}, 0, fade(WHITE, .14f));
  az_fill((Rect){0, y - thick / 2, on.w * at, thick}, 0, ink);
  if (away < .05f) az_hot((Rect){0, y - 12, on.w, 26}, H_SCRUB, 0, "Position");
  if (grown.at > .02f) {
    char text[16];
    float to = scrubs ? at : clampf(on.px / on.w, 0, 1), x = clampf(on.w * to, 40, on.w - 40);
    clock_text(text, to * total);
    az_fill((Rect){x - 30, y - 44, 60, 28}, 14, fade(RGB(0x202023), grown.at));
    az_text(x, y - 25, text, in_middle(numbers(type(13, 600, grown.at))));
  }

  float s = on.wide ? 50 : 48, left = on.wide ? 20 : 14;
  cover_flat((Rect){left, m - s / 2, s, s}, 5, t->art, 1, AZ_NOTE);
  float x = left + s + 14, w = on.wide ? fminf(on.w * .26f, 380) : on.w - x - 118;
  az_text(x, m - 2, t->title, within(type(on.wide ? 15 : 16, 640, 1), w));
  az_text(x, m + 16, t->artist, within(type(13.5f, 430, .56f), w));

  if (!on.wide) {
    button(playing ? AZ_PAUSE : AZ_PLAY, on.w - 84, m, 25, WHITE, H_TOGGLE, playing ? "Pause" : "Play");
    button(AZ_NEXT, on.w - 34, m, 21, WHITE, H_NEXT, "Next");
    stream_release(p);
    return;
  }
  float c = on.w / 2;
  button(AZ_SHUFFLE, c - 116, m, 15, p->shuffle ? ink : fade(WHITE, .55f), H_SHUFFLE, "Shuffle");
  button(AZ_PREV, c - 62, m, 20, WHITE, H_PREVIOUS, "Previous");
  button(playing ? AZ_PAUSE : AZ_PLAY, c, m, 28, WHITE, H_TOGGLE, playing ? "Pause" : "Play");
  button(AZ_NEXT, c + 62, m, 20, WHITE, H_NEXT, "Next");
  button(AZ_REPEAT, c + 116, m, 15, p->repeat ? ink : fade(WHITE, .55f), H_REPEAT, "Repeat");
  char now[16], whole[16], both[40];
  clock_text(now, song_at());
  clock_text(whole, total);
  snprintf(both, sizeof both, "%s / %s", now, whole);
  if (on.w > 1000) az_text(on.w - 172, m + 5, both, at_right(numbers(type(13, 450, .46f))));
  button(AZ_PLUS, on.w - 136, m, 17, fade(WHITE, .8f), H_ADD, "Add to playlist");
  button(AZ_LYRICS, on.w - 86, m, 17, fade(WHITE, .8f), H_LYRICS, "Lyrics");
  button(AZ_QUEUE, on.w - 38, m, 17, fade(WHITE, .8f), H_QUEUE, "Queue");
  stream_release(p);
}
