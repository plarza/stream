// How each record was pressed, and what is printed on its label. The table is made by tools/pressings.py from pictures of the real ones.
#include "app.h"

static const Pressing table[] = {
#include "pressings.h"
};
enum { ROOM = 2048 };

const Pressing *pressing_of(StreamId album) {
  static StreamId ids[ROOM];
  static const Pressing *known[ROOM];
  static bool made;
  if (!made) {
    made = true;
    for (size_t i = 0; i + 1 < sizeof table / sizeof *table; i++) {
      StreamId id = stream_id(table[i].album);
      size_t k = id * 0x9E3779B97F4A7C15 >> 53;
      while (ids[k] && ids[k] != id) k = (k + 1) & (ROOM - 1);
      ids[k] = id;
      known[k] = table + i;
    }
  }
  if (!album) return NULL;
  size_t k = album * 0x9E3779B97F4A7C15 >> 53;
  while (ids[k] && ids[k] != album) k = (k + 1) & (ROOM - 1);
  return ids[k] ? known[k] : NULL;
}

static float light_of(Color c) { return .2126f * c.r + .7152f * c.g + .0722f * c.b; }

// The label's paper. Where nobody knows it, it goes with the cover.
Color label_color(const Disc *d, const Pressing *made) {
  if (made && made->label && *made->label != '@') return RGB((uint32_t)strtoul(made->label, NULL, 16));
  Color c = cover(d->art, 0).color;
  float most = fmaxf(c.r, fmaxf(c.g, c.b)), least = fminf(c.r, fminf(c.g, c.b));
  if (most - least < .08f) return light_of(c) > .45f ? RGB(0xe9e5dc) : RGB(0x26262a);
  float k = clampf(.72f / fmaxf(most, .05f), .6f, 2.2f);      // neither mud nor neon
  return (Color){clampf(c.r * k, 0, 1), clampf(c.g * k, 0, 1), clampf(c.b * k, 0, 1), 1};
}

const char *label_of(const Disc *d, const Pressing *made) {
  static char name[8][768];
  static int at;
  char *n = name[at = (at + 1) % 8];
  if (made && made->label && *made->label == '@') {
    snprintf(n, sizeof *name, "press:%s", made->label + 1);
    return n;
  }
  if (!made || !made->label)
    if (cover(d->art, 0).layer < 0) return NULL;              // its colour isn't known yet
  Color c = label_color(d, made);
  uint32_t ink = light_of(c) > .42f ? 0x141414 : 0xf6f3ec;
  if (made && made->label && strlen(made->label) == 13) ink = (uint32_t)strtoul(made->label + 7, NULL, 16);
  snprintf(n, sizeof *name, "label:%02x%02x%02x:%06x:%s\t%s", (int)(c.r * 255 + .5f), (int)(c.g * 255 + .5f), (int)(c.b * 255 + .5f), ink, d->title ? d->title : "", d->by ? d->by : "");
  return n;
}
