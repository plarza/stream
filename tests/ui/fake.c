// Stream's core for the interface's tests: a made-up library, and a player that only keeps time.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "fake.h"
char fake_did[256];
uint64_t fake_moved, fake_before;
const char **fake_words;
uint32_t fake_removed;
int fake_lines = 40;
static void fake_note(const char *what) {
  size_t n = strlen(fake_did);
  if (n + strlen(what) + 2 < sizeof fake_did) snprintf(fake_did + n, sizeof fake_did - n, "%s ", what);
}
#include "library.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { ALBUMS = 29, PLAYLISTS = 12, SONGS = 512 };
double fake_now = 1000;
long fake_held;
int fake_playlists = PLAYLISTS;
static uint64_t gen = 1;
static char *texts[1 << 16];

StreamId stream_id(const char *s) {
  if (!s || !*s) return 0;
  uint32_t h = 2166136261u;
  for (const char *p = s; *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  uint32_t i = h & 65535;
  while (texts[i] && strcmp(texts[i], s)) i = (i + 1) & 65535;
  if (!texts[i]) texts[i] = strdup(s);
  return i + 1;
}
const char *stream_text(StreamId id) { return id ? texts[id - 1] : ""; }
const void *stream_keep(const void *p) {
  fake_held += p != NULL;
  return p;
}
void stream_release(const void *p) { fake_held -= p != NULL; }
#define SNAP(p) (fake_held++, (p))

static StreamTrack tracks[SONGS];
static StreamCredit credits[ALBUMS];
static int track_n, first_of[ALBUMS + 1];
static StreamItem album_items[ALBUMS], playlist_items[PLAYLISTS], artist_items[ALBUMS];
static StreamPlayer now_playing;
static double played_at;
static StreamRows rows_of[ALBUMS + PLAYLISTS + 2];
static const char *names[PLAYLISTS] = {"late nights", "2026", "running", "for the train", "Sunday", "loud", "quiet", "with friends", "夜に駆ける 🌙", "The one with a name that goes on for longer than anybody would want", "b sides", "Everything"};

static char *text(const char *format, ...) {
  char *s;
  va_list a;
  va_start(a, format);
  vasprintf(&s, format, a);
  va_end(a);
  return s;
}

static void fill(StreamRows *r, int n, int seed, bool in_order) {
  StreamRow *v = calloc(n, sizeof *v);
  for (int i = 0; i < n; i++) v[i] = (StreamRow){stream_id(text("k%d.%d", seed, i % 8192)), tracks + (in_order ? seed + i : (i * 37 + seed * 11) % track_n)};
  *r = (StreamRows){(uint32_t)n, v};
}

// Some go by their real names, for how their records were pressed.
static const char *pressed[ALBUMS] = {"1ezs1QD5SYQ6LtxpC9y5I2", "3STQHyw2nOlIbb1FSgPse8", "51WLEfPEEkzAWurvuY6Gco", [11] = "0U28P0QVB1QRxpqp5IHOlH", "79ONNoS4M9tfIA1mYLBYVX", [15] = "4inXqcdjG79gV4m2mU8dQh", "4jI9SU1GmpIVhHMuYZuvX7", "45ba6QAtNrdv6Ke4MFOKk9", [20] = "5siV9C6eK0NpAqER2FfCVA", [22] = "4HTy9WFTYooRjE9giTmzAF", [25] = "21xp7NdU1ajmO1CX0w2Egd", [27] = "4hP6GKbrQjCCeJ8B0MfBXQ"};
void fake_open(void) {
  for (int a = 0; a < ALBUMS; a++) {
    const Album *al = albums + a;
    char *art = text("%d.jpg", a);
    StreamId artist = stream_id(text("spotify:artist:%s", al->artist)), id = stream_id(pressed[a] ? text("spotify:album:%s", pressed[a]) : text("spotify:album:%d", a));
    credits[a] = (StreamCredit){artist, al->artist};
    first_of[a] = track_n;
    for (int s = 0; s < al->songs && s < 32; s++) {
      int m = 0, sec = 0;
      sscanf(al->song[s].length, "%d:%d", &m, &sec);
      tracks[track_n++] = (StreamTrack){.id = stream_id(text("spotify:track:%d.%d", a, s)), .source = STREAM_SPOTIFY, .downloaded = s % 5 == 2, .track_number = s + 1, .duration_ms = (m * 60 + sec) * 1000, .title = al->song[s].title, .artist = s == 3 ? text("%s, Someone Else", al->artist) : al->artist, .artist_id = artist, .artists = credits + a, .artist_count = 1, .album = al->title, .album_id = id, .art = art, .quality = ""};
    }
    album_items[a] = (StreamItem){id, STREAM_ALBUM, STREAM_SPOTIFY, false, al->title, al->artist, art};
    artist_items[a] = (StreamItem){artist, STREAM_ARTIST, STREAM_SPOTIFY, false, al->artist, "Artist", art};
  }
  first_of[ALBUMS] = track_n;
  for (int a = 0; a < ALBUMS; a++) fill(rows_of + a, first_of[a + 1] - first_of[a], first_of[a], true);
  for (int p = 0; p < PLAYLISTS; p++) {
    playlist_items[p] = (StreamItem){stream_id(text("stream:playlist:%d", p)), STREAM_PLAYLIST, STREAM_LOCAL, false, names[p], "aiden", p % 3 ? text("%d.jpg", (p * 5 + 3) % ALBUMS) : NULL};
    fill(rows_of + ALBUMS + p, p == 11 ? 4193 : 12 + p * 41, p + 1, false);
  }
  fill(rows_of + ALBUMS + PLAYLISTS, 300, 5, false);
}

static int index_of(StreamId id) {
  for (int i = 0; i < ALBUMS; i++)
    if (album_items[i].id == id) return i;
  for (int i = 0; i < PLAYLISTS; i++)
    if (playlist_items[i].id == id) return ALBUMS + i;
  return ALBUMS + PLAYLISTS;
}

// ---- topics

uint64_t stream_generation(const StreamCore *c, StreamTopic t) { return (void)c, (void)t, gen * 64 + fake_playlists; }
static StreamItem home_items[40];
const StreamHome *stream_home(const StreamCore *c) {
  static StreamHome h;
  (void)c;
  static StreamItem fresh[2];
  fresh[0] = album_items[5], fresh[1] = album_items[1];
  int n = 0;
  if (fake_playlists < 0) return h = (StreamHome){}, SNAP(&h);
  home_items[n++] = playlist_items[1];
  home_items[n++] = album_items[9];
  for (int i = 0; i < 12; i++) home_items[n++] = i % 3 == 2 && i / 3 < fake_playlists ? playlist_items[i / 3] : album_items[(i * 7 + 2) % ALBUMS];
  h = (StreamHome){.pins = {2, home_items}, .recents = {12, home_items + 2}, .fresh = {2, fresh}};
  return SNAP(&h);
}
void stream_set_pinned(StreamCore *c, const StreamItem *i, bool on) { (void)c, (void)i, (void)on, gen++; }
bool stream_is_pinned(const StreamCore *c, StreamId id) { return (void)c, id == playlist_items[1].id; }
const StreamAccount *stream_account(const StreamCore *c) {
  static StreamAccount a = {.spotify_web = true, .spotify_playback = true, .spotify_premium = true, .spotify_user = "aiden"};
  return (void)c, SNAP(&a);
}
static StreamPreferences prefs = {.normalization = true, .autoplay = true, .scrobbling = true, .mixing = true};
const StreamPreferences *stream_preferences(const StreamCore *c) { return (void)c, SNAP(&prefs); }
void stream_set_preferences(StreamCore *c, const StreamPreferences *p) {
  (void)c;
  prefs = *p;
  gen++;
}
const StreamFiles *stream_files(const StreamCore *c) {
  static StreamFiles f = {.to_send = 12, .bytes_to_send = 2000000000, .used = 1200000000, .songs = 341};
  return (void)c, SNAP(&f);
}
const StreamFolders *stream_folders(const StreamCore *c) {
  static const char *music[] = {"/Users/someone/Music/Library", "/Volumes/Archive/FLAC"};
  static StreamFolders f = {"/tmp", "/Users/someone/Music/Stream", music, 2};
  return (void)c, SNAP(&f);
}
void stream_set_music_folders(StreamCore *c, const char *const *f, uint32_t n) { (void)c, (void)f, (void)n; }

// ---- playing

bool fake_silent;
const StreamPlayer *stream_player(const StreamCore *c) {
  if (fake_silent) now_playing.status = STREAM_PAUSED;
  return (void)c, SNAP(&now_playing);
}
uint32_t stream_position_ms(const StreamCore *c) {
  (void)c;
  if (!now_playing.track) return 0;
  double ms = now_playing.position_ms + (now_playing.status == STREAM_PLAYING ? (fake_now - played_at) * 1000 : 0);
  return ms > now_playing.track->duration_ms ? now_playing.track->duration_ms : (uint32_t)ms;
}
static void start(const StreamTrack *t, StreamId from, const char *title, uint32_t ms) {
  now_playing = (StreamPlayer){.status = STREAM_PLAYING, .track = t, .before = tracks, .after = tracks + 1, .position_ms = ms, .context_id = from, .context_title = title, .shuffle = now_playing.shuffle};
  played_at = fake_now;
  gen++;
}
void fake_play(int album, int song, uint32_t ms) { start(tracks + first_of[album] + song, album_items[album].id, album_items[album].title, ms); }
void stream_toggle(StreamCore *c) {
  now_playing.position_ms = stream_position_ms(c);
  played_at = fake_now;
  if (now_playing.track) now_playing.status = now_playing.status == STREAM_PLAYING ? STREAM_PAUSED : STREAM_PLAYING;
  gen++;
}
static void skip(int by) {
  if (now_playing.track) start(tracks + ((now_playing.track - tracks) + by + track_n) % track_n, now_playing.context_id, now_playing.context_title, 0);
}
void stream_next(StreamCore *c) { (void)c, skip(1); }
void stream_previous(StreamCore *c) { (void)c, skip(-1); }
void stream_seek(StreamCore *c, uint32_t ms) {fake_note("seek"); 
  (void)c;
  now_playing.position_ms = ms;
  played_at = fake_now;
}
static uint32_t in_hand;
void stream_take(StreamCore *c, StreamGrip how) { (void)how, in_hand = stream_position_ms(c); }
uint32_t stream_move(StreamCore *c, uint32_t ms) { return (void)c, in_hand = ms; }
void stream_let_go(StreamCore *c, bool there, uint32_t ms) {
  if (there) stream_seek(c, ms);
}
// Verses and choruses, a break, and an end that dies away: another song for each.
const StreamShape *stream_shape(StreamCore *c, const StreamTrack *t) {
  (void)c;
  static StreamShape shapes[8];
  static StreamId of[8];
  fake_held++;
  int k = (int)(t->id % 8);
  StreamShape *s = shapes + k;
  if (of[k] == t->id) return s;
  of[k] = t->id;
  uint32_t seed = (uint32_t)t->id | 1;
  float part = .5f, to = .5f, low = .5f;
  for (int i = 0; i < STREAM_SHAPE; i++) {
    seed = seed * 1664525 + 1013904223;
    if (i % 96 == 0) to = i < 96 ? .28f : (seed >> 20) % 5 == 0 ? .22f : .5f + ((seed >> 16) % 100) / 220.f, low = ((seed >> 9) % 100) / 100.f;
    part += (to - part) * .12f;
    float end = i > 940 ? (STREAM_SHAPE - i) / 84.f : i < 16 ? i / 16.f : 1, beat = .72f + .28f * ((seed >> 24) / 255.f);
    s->loud[i] = (uint8_t)(255 * fminf(1, part * beat * end * 1.1f));
    s->deep[i] = (uint8_t)(255 * low);
    s->high[i] = (uint8_t)(255 * (1 - low) * .6f);
  }
  return s;
}
void stream_set_shuffle(StreamCore *c, bool on) { (void)c, now_playing.shuffle = on; }
void stream_set_repeat(StreamCore *c, bool on) { (void)c, now_playing.repeat = on; }
static StreamQueued queued[40];
static int queued_n = 40;
const StreamQueue *stream_queue(const StreamCore *c) {
  static StreamQueue q;
  (void)c;
  if (!queued[0].track)
    for (int i = 0; i < 40; i++) queued[i] = (StreamQueued){i + 1, tracks + (i * 53 + 9) % track_n};
  int a = queued_n < 3 ? queued_n : 3;
  q = (StreamQueue){.up_next = queued, .up_next_count = a, .context = queued + a, .context_count = queued_n - a};
  return SNAP(&q);
}
void stream_queue_remove(StreamCore *c, const uint64_t *k, uint32_t n) {
  (void)c, (void)n;
  for (int i = 0; i < queued_n; i++)
    if (queued[i].key == *k) {
      memmove(queued + i, queued + i + 1, (queued_n - i - 1) * sizeof *queued);
      queued_n--;
      return;
    }
}
void stream_queue_move(StreamCore *c, uint64_t k, uint64_t before) { fake_moved = k;
  StreamQueued q = {};
  for (int i = 0; i < queued_n; i++)
    if (queued[i].key == k) q = queued[i];
  if (!q.track) return;
  stream_queue_remove(c, &k, 1);
  int at = queued_n;
  for (int i = 0; i < queued_n; i++)
    if (queued[i].key == before) at = i;
  memmove(queued + at + 1, queued + at, (queued_n - at) * sizeof *queued);
  queued[at] = q;
  queued_n++;
}
void stream_queue_jump(StreamCore *c, uint64_t k) {
  fake_note("jump");
  (void)c;
  for (int i = 0; i < queued_n; i++)
    if (queued[i].key == k) start(queued[i].track, now_playing.context_id, now_playing.context_title, 0);
}

// ---- lists

struct StreamSongs { int of; StreamOrder order; };
StreamSongs *stream_songs_open(StreamCore *c, StreamList l, StreamOrder o) {
  (void)c;
  StreamSongs *s = calloc(1, sizeof *s);
  s->of = l.kind == STREAM_SONGS_OF ? index_of(l.of) : ALBUMS + PLAYLISTS;
  s->order = o;
  return s;
}
void stream_songs_reorder(StreamSongs *s, StreamOrder o) { s->order = o; }
static StreamRows *later[ALBUMS + PLAYLISTS + 2];
static int lost;
StreamItem fake_playlist(int p) { return playlist_items[p]; }
void fake_lose(int p) {
  StreamRows *was = later[ALBUMS + p] ? later[ALBUMS + p] : rows_of + ALBUMS + p, *r = malloc(sizeof *r);
  *r = (StreamRows){was->count - 1, was->rows + 1};
  later[ALBUMS + p] = r;
  lost++;
}
uint64_t stream_songs_generation(const StreamSongs *s) { return s->of < ALBUMS ? 1 : 1 + s->order.sort + lost * 16; }
const StreamRows *stream_songs(const StreamSongs *s) { return SNAP(later[s->of] ? later[s->of] : rows_of + s->of); }
void stream_songs_close(StreamSongs *s) { free(s); }

struct StreamShelf { StreamShelfKind kind; };
StreamShelf *stream_shelf_open(StreamCore *c, StreamShelfKind k, const char *find) {
  (void)c, (void)find;
  StreamShelf *s = malloc(sizeof *s);
  s->kind = k;
  return s;
}
uint64_t stream_shelf_generation(const StreamShelf *s) { return (void)s, 1 + fake_playlists; }
const StreamItems *stream_shelf(const StreamShelf *s) {
  static StreamItems v[STREAM_SHELVES];
  v[STREAM_PLAYLISTS] = (StreamItems){fake_playlists < 0 ? 0 : fake_playlists, playlist_items};
  v[STREAM_ALBUMS] = (StreamItems){fake_playlists < 0 ? 0 : ALBUMS, album_items};
  v[STREAM_ARTISTS] = v[STREAM_UPLOADED_ARTISTS] = (StreamItems){ALBUMS, artist_items};
  v[STREAM_UPLOADED_ALBUMS] = (StreamItems){9, album_items};
  return SNAP(v + s->kind);
}
void stream_shelf_close(StreamShelf *s) { free(s); }

struct StreamHistoryFeed { int none; };
StreamHistoryFeed *stream_history_open(StreamCore *c) { return (void)c, calloc(1, sizeof(StreamHistoryFeed)); }
uint64_t stream_history_generation(const StreamHistoryFeed *h) { return (void)h, 1; }
const StreamHistory *stream_history(const StreamHistoryFeed *f) {
  static StreamPlay p[200];
  static StreamDay days[3] = {{"2026-12-28", 0, 30}, {"2026-12-27", 30, 100}, {"2026-11-03", 130, 70}};
  static StreamHistory h = {200, p, 3, days};
  (void)f;
  for (int i = 0; i < 200; i++) p[i] = (StreamPlay){i + 1, tracks + (i * 71) % track_n, time(NULL) - i * 3000, "Mac", true};
  return SNAP(&h);
}
void stream_history_close(StreamHistoryFeed *h) { free(h); }

// ---- pages

static const StreamCopy copies[] = {{.service = STREAM_SPOTIFY, .on = true, .found = 12, .total = 14}, {.service = STREAM_SOUNDCLOUD}};
struct StreamPageFeed { StreamId id; StreamPage page; StreamRelease *releases; char *detail; };
StreamPageFeed *stream_page_open(StreamCore *c, StreamId id) {
  (void)c;
  StreamPageFeed *f = calloc(1, sizeof *f);
  int i = index_of(id);
  f->id = id;
  if (i < ALBUMS) {
    asprintf(&f->detail, "%d · %u songs · %u min", albums[i].year, rows_of[i].count, rows_of[i].count * 3);
    f->page = (StreamPage){.item = album_items[i], .detail = f->detail, .songs = rows_of[i].count, .can_download = rows_of[i].count, .by = credits[i], .saved = true};
  } else if (i < ALBUMS + PLAYLISTS) {
    asprintf(&f->detail, "%u songs · 47 hr 34 min", rows_of[i].count);
    f->page = (StreamPage){.item = playlist_items[i - ALBUMS], .detail = f->detail, .songs = rows_of[i].count, .can_download = 9, .downloaded = 9, .by = {0, ""}, .yours = true, .copies = copies, .copy_count = 2, .quality = "OGG 320"};
  } else {
    int a = 0;
    while (a < ALBUMS - 1 && artist_items[a].id != id) a++;
    f->releases = calloc(9, sizeof *f->releases);
    for (int k = 0; k < 9; k++) f->releases[k] = (StreamRelease){album_items[(a + k * 5) % ALBUMS], STREAM_RELEASE_ALBUM, "2019"};
    asprintf(&f->detail, "31,204,118 listeners a month");
    for (int k = 0; k < 9; k++) f->releases[k].kind = k % 4;
    static char lately[16];
    time_t then = time(NULL) - 8 * 86400;
    strftime(lately, sizeof lately, "%Y-%m-%d", localtime(&then));
    f->releases[0].date = lately;
    static const StreamCity cities[] = {{"London", "GB", 812345}, {"Sydney", "AU", 640221}, {"Los Angeles", "US", 598002}};
    static const StreamArtist who = {.biography = "Grew up beside a railway line and has been making records about leaving ever since. The first was recorded in a borrowed kitchen over nine nights, the second in a studio that has since become a supermarket, and the third took six years and three different producers before it sounded like the first again. Between records there have been tours, a book of photographs, and a short film that nobody involved will talk about.", .monthly_listeners = 31204118, .followers = 9120334, .world_rank = 88, .cities = cities, .city_count = 3};
    f->page = (StreamPage){.item = artist_items[a], .detail = f->detail, .songs = 10, .releases = f->releases, .release_count = 9, .by = {0, ""}, .artist = &who};
  }
  return f;
}
uint64_t stream_page_generation(const StreamPageFeed *f) { return (void)f, gen; }
const StreamPage *stream_page(const StreamPageFeed *f) { return SNAP(&f->page); }
StreamTicket stream_page_refresh(StreamPageFeed *f, StreamDone d, void *x) { return (void)f, (void)d, (void)x, 1; }
void stream_page_close(StreamPageFeed *f) {
  if (!f) return;
  free(f->releases);
  free(f->detail);
  free(f);
}

// ---- search

struct StreamSearch { StreamResults r; StreamItem items[24]; uint64_t n; };
StreamSearch *stream_search_open(StreamCore *c) { return (void)c, calloc(1, sizeof(StreamSearch)); }
uint64_t stream_search_for(StreamSearch *s, const char *q, StreamFilter f) {
  (void)f;
  int n = 0;
  s->items[n++] = artist_items[9];
  for (int i = 0; i < 4; i++) s->items[n++] = stream_item_of(tracks + first_of[9] + i);
  for (int i = 9; i < 15; i++) s->items[n++] = album_items[i];
  s->items[n++] = playlist_items[3];
  s->items[n++] = playlist_items[9];
  s->r = (StreamResults){.asked = ++s->n, .finished = true, .items = {*q == 'z' ? 0 : n, s->items}};
  if (strchr(q, ' ')) {                                       // words of a song, not its name
    static const StreamFoundLine l[] = {{"This is the line that somebody remembers of it", 4000, {{8, 11}, {12, 16}}, 2}, {"and here it goes on for so very long that nobody would see where the line is", -1, {{65, 68}, {69, 73}}, 2}, {"Line by line", 0, {{0, 4}, {8, 12}}, 2}};
    static const StreamFoundLine *lines[24];
    for (int i = 0; i < 3; i++) s->items[i] = stream_item_of(tracks + first_of[4 + i * 3] + i), lines[i] = l + i;
    s->r.lines = lines;
  }
  return s->n;
}
uint64_t stream_search_generation(const StreamSearch *s) { return s->n; }
const StreamResults *stream_search(const StreamSearch *s) { return SNAP(&s->r); }
void stream_search_close(StreamSearch *s) { free(s); }
const StreamItems *stream_picked(const StreamCore *c) {
  static StreamItems v = {8, album_items + 4};
  return (void)c, SNAP(&v);
}
void stream_pick(StreamCore *c, const StreamItem *i) { (void)c, (void)i; }

// ---- asking

StreamItem stream_item_of(const StreamTrack *t) { return (StreamItem){t->id, STREAM_TRACK, t->source, t->downloaded, t->title, t->artist, t->art}; }
StreamTicket stream_play(StreamCore *c, StreamList l, StreamOrder o, StreamId key, const StreamItem *from, bool sh, StreamDone d, void *x) {fake_note("play"); 
  (void)c, (void)o, (void)d, (void)x, (void)sh;
  StreamRows r = rows_of[l.kind == STREAM_SONGS_OF ? index_of(l.of) : ALBUMS + PLAYLISTS];
  uint32_t i = 0;
  while (i + 1 < r.count && r.rows[i].key != key) i++;
  start(r.rows[key ? i : 0].track, from ? from->id : l.of, "A list", 0);
  return 1;
}
StreamTicket stream_play_item(StreamCore *c, StreamId id, bool sh, StreamDone d, void *x) {fake_note("play"); 
  (void)c, (void)d, (void)x;
  now_playing.shuffle = sh;
  for (int i = 0; i < track_n; i++)
    if (tracks[i].id == id) return start(tracks + i, 0, NULL, 0), 1;
  return start(rows_of[index_of(id)].rows[0].track, id, "Whole", 0), 1;
}
StreamTicket stream_look_up(StreamCore *c, StreamId id, StreamDone d, void *x) {
  (void)c;
  int i = index_of(id), a = 0;
  while (a < ALBUMS - 1 && artist_items[a].id != id) a++;
  StreamItem it = i < ALBUMS ? album_items[i] : i < ALBUMS + PLAYLISTS ? playlist_items[i - ALBUMS] : artist_items[a];
  d(x, &(StreamAnswer){.message = "", .item = &it});
  return 1;
}
#define ANSWERS(name, ...) StreamTicket name(__VA_ARGS__, StreamDone d, void *x) { return (void)c, (void)d, (void)x, 1; }
#pragma clang diagnostic ignored "-Wunused-parameter"
void stream_set_app_preference(StreamCore *c, const char *k, const char *j) {
  static StreamAppPreference all[32];
  uint32_t i = 0;
  while (i < prefs.app_count && strcmp(all[i].key, k)) i++;
  if (i == 32) return;
  if (i == prefs.app_count) all[i].key = strdup(k), prefs.app_count++;
  all[i].json = stream_text(stream_id(j));
  prefs.app = all;
  gen++;
}
void stream_set_volume(StreamCore *c, float v) {}
void stream_watch(StreamCore *c, bool on) {}
void stream_heard(const StreamCore *c, float out[STREAM_HEARD]) {
  // Something with a beat: a drum twice a second, a hat eight times, and a chord that comes and goes.
  for (int i = 0; i < STREAM_HEARD; i++) {
    double t = fake_now - (STREAM_HEARD - i) / 48000.0, beat = fmod(t, .5), hat = fmod(t + .0625, .125), turn = 2 * 3.14159265358979 * t;
    out[i] = (float)(.7 * exp(-beat * 9) * sin(turn * (52 + 60 * exp(-beat * 40))) + .10 * exp(-hat * 60) * (rand() % 200 - 100) / 100 +
                     (.5 + .5 * sin(t * 1.7)) * (.10 * sin(turn * 220) + .08 * sin(turn * 330) + .07 * sin(turn * 554)) + (.5 + .5 * sin(t * 2.9)) * .06 * sin(turn * 2217));
  }
}
void stream_queue_clear(StreamCore *c) { queued_n = queued_n > 3 ? queued_n - 3 : 0; }
void stream_back(StreamCore *c) { skip(-1); }
void stream_forget_picked(StreamCore *c, StreamId id) {}
void stream_set_copy_on(StreamCore *c, StreamId p, StreamSource s, bool on) {}
StreamKind stream_kind_of(StreamId id) {
  int i = index_of(id);
  return i < ALBUMS ? STREAM_ALBUM : i < ALBUMS + PLAYLISTS ? STREAM_PLAYLIST : STREAM_ARTIST;
}
const StreamDownloads *stream_downloads(const StreamCore *c) {
  static StreamId q[12];
  static StreamDownloads d;
  for (int i = 0; i < 12; i++) q[i] = tracks[i * 5].id;
  d = (StreamDownloads){.current = tracks[3].id, .progress = .4f, .queued = q, .queued_count = 12, .done = 3, .total = 16, .seconds_left = 140};
  return SNAP(&d);
}
StreamSource stream_source_of(StreamId id) { return STREAM_SPOTIFY; }
StreamTicket stream_play_next(StreamCore *c, StreamList l, StreamDone d, void *x) { fake_note("next"); return 1; }
StreamTicket stream_play_later(StreamCore *c, StreamList l, StreamDone d, void *x) { fake_note("later"); return 1; }
StreamTicket stream_add_songs(StreamCore *c, StreamId p, StreamList l, StreamDone d, void *x) { fake_note("add"); return 1; }
ANSWERS(stream_create_playlist, StreamCore *c, const char *n, uint32_t k, const StreamList *l)
ANSWERS(stream_import_link, StreamCore *c, const char *n, uint32_t k)
ANSWERS(stream_download, StreamCore *c, StreamList l)
ANSWERS(stream_file_path, StreamCore *c, StreamId t)
ANSWERS(stream_refresh_library, StreamCore *c, bool force)
ANSWERS(stream_set_saved, StreamCore *c, StreamId id, bool on)
ANSWERS(stream_spotify_sign_in, StreamCore *c)
ANSWERS(stream_lastfm_sign_in, StreamCore *c)
void stream_move_song(StreamCore *c, StreamId p, StreamId k, StreamId b) { fake_moved = k, fake_before = b, fake_note("move"); }
void stream_rename_playlist(StreamCore *c, StreamId p, const char *n) {}
void stream_delete_playlist(StreamCore *c, StreamId p) {}
StreamTicket stream_undo(StreamCore *c, StreamDone done, void *x) { return (void)c, done(x, &(StreamAnswer){.message = "", .text = "1 song is back"}), 1; }
void stream_remove_songs(StreamCore *c, StreamId p, const StreamId *k, uint32_t n) { fake_removed += n; }
void stream_remove_download(StreamCore *c, StreamList l) { fake_note("undownload"); }
void stream_stop_download(StreamCore *c, StreamList l) { fake_note("stop"); }
void stream_stop_downloads(StreamCore *c) {}
void stream_spotify_cancel(StreamCore *c) {}
void stream_spotify_sign_out(StreamCore *c) {}
void stream_soundcloud_sign_out(StreamCore *c) {}
void stream_lastfm_sign_out(StreamCore *c) {}
void stream_lastfm_cancel(StreamCore *c) {}
void stream_set_lastfm_key(StreamCore *c, const char *k, const char *s) {}
void stream_set_spotify_client(StreamCore *c, const char *s) {}
float stream_download_of(const StreamCore *c, StreamId t) { return t % 23 == 0 ? .4f : -1; }

const StreamLyrics *stream_lyrics(StreamCore *c, const StreamTrack *t) {
  static StreamLyricLine l[1000];
  static StreamLyricWord w[] = {{0, "This "}, {0, "is "}, {0, "the "}, {0, "line "}, {0, "being "}, {0, "sung"}};
  static const char *words[] = {"First a short line", "and then one that is long enough to have to go on to a second line", "This is the line being sung", "with another after it", "", "and the last one of the verse"};
  static StreamLyrics both[2], *is = both;
  static const char **was;
  static int had;
  if (was != fake_words || had != fake_lines) is = both + (is == both), was = fake_words, had = fake_lines;   // other words are another snapshot
  *is = (StreamLyrics){STREAM_LYRICS_FOUND, STREAM_WORDS, l, 40, "Test"};
  for (int i = 0; i < fake_lines; i++) l[i] = (StreamLyricLine){.start_ms = 4000 + i * 4200, .text = (fake_words ? fake_words : words)[i % 6]};
  is->line_count = fake_lines;
  uint32_t at = stream_position_ms(c);
  int k = ((int)at - 4000) / 4200;
  for (int i = 0; i < 6; i++) w[i].start_ms = 4000 + k * 4200 + i * 500;
  if (k >= 0 && k < fake_lines && k % 6 == 2) l[k].words = w, l[k].word_count = 6;
  return SNAP(is);
}
void fake_duet(const char *all, const char *a, const char *b) {
  static StreamCredit two[2];
  static StreamTrack t;
  two[0] = (StreamCredit){stream_id(a), a};
  two[1] = (StreamCredit){stream_id(b), b};
  t = *now_playing.track;
  t.artist = all, t.artists = two, t.artist_count = 2;
  now_playing.track = &t;
}
void stream_expect(StreamCore *c, StreamId t) { (void)c, (void)t; }
void stream_sleep_in(StreamCore *c, uint32_t ms) { (void)c, (void)ms; }
