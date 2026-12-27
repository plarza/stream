// Stream's interface, in C on aza's engine and Stream's core. This is what its parts share; `ui.c` ties them together.
#pragma once
#include "stream_core.h"
#include "stream_ui.h"
#include "ui.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PI 3.14159265f

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static inline float mix(float a, float b, float t) { return a + (b - a) * t; }
static inline float ease(float v, float a, float b) {   // 0 before a, 1 after b, and gently between
  v = clampf((v - a) / (b - a), 0, 1);
  return v * v * (3 - 2 * v);
}
static inline float toward(float at, float to, float dt, float speed) { return at + (to - at) * (1 - expf(-speed * dt)); }

// ---- the screen, this frame
typedef struct {
  float w, h;
  float top, foot;       // the island's and the home line's room; 0 in a window
  bool wide;             // a window, with a mouse
  double now;
  float px, py;          // the mouse, or -1
  Vec2 sway;             // where the light has moved to
  bool moving;           // something said that it wants another frame
} Screen;
extern Screen on;
extern StreamCore *core;
extern UiHost host;

// ---- type
TextStyle type(float size, float weight, float alpha);        // white
TextStyle display(float size, float alpha);                   // for names of things: wide and heavy
TextStyle in_middle(TextStyle t);
TextStyle at_right(TextStyle t);
TextStyle numbers(TextStyle t);
TextStyle within(TextStyle t, float max);
void clock_text(char out[16], float seconds);
float paragraph(float x, float y, float w, const char *s, TextStyle t, float step, bool draw);   // gives back its height
Color ink_of(Color cover);                                    // a cover's colour, bright enough to read on black

// ---- covers: asked for when first drawn, kept while there is room, the longest unseen going first
typedef struct {
  int layer;       // -1: not here yet
  float in;        // how much of it is here
  Color color;
} Cover;
Cover cover(const char *art, float points);
void cover_flat(Rect r, float radius, const char *art, float alpha, AzIcon none);
void covers_frame(void);
void covers_forget(void);
void cover_again(const char *art);                            // it is another picture now

// ---- real things
Room room(float distance);
int sleeve(const char *art, Pose p, float size, float thick, float light);
typedef struct { int front; float size; Vec3 at; } Stood;     // the body in front, how big it is, and where
Stood stand(const StreamItem *it, Pose p, float size, float thick, float light);   // a playlist is a stack: what was added last looks out behind it
int record(const char *art, Pose p, float size, float turn, int songs);
void mirror_from(int first_body, float floor, float reach, float strength);        // everything since that body
int next_body(void);

// ---- fingers and wheels
typedef struct { float at, speed; bool held; } Scroll;
bool scroll_step(Scroll *s, float end, float dt);
void scroll_drag(Scroll *s, float dy, float speed, float end, float view);
void scroll_wheel(Scroll *s, AzWheel how, float dy, float end);

// ---- everything that can be touched
enum {
  H_NONE, H_ITEM, H_FLOW, H_FOUND, H_RELEASE, H_ROW, H_ROW_MORE, H_SEARCH, H_CLEAR, H_ME, H_SHORTCUT,
  H_BAR, H_SCRUB, H_TOGGLE, H_NEXT, H_PREVIOUS, H_SHUFFLE, H_REPEAT, H_LYRICS, H_QUEUE, H_ADD, H_WHO, H_COVER, H_LINE, H_VOLUME,
  H_JUMP, H_TAKE_OUT, H_GRIP, H_PLAY, H_PLAY_SHUFFLED, H_SAVE, H_DOWNLOAD, H_PIN, H_MORE, H_SORT, H_BACK, H_CLOSE, H_CHOICE, H_AWAY,
  H_CONNECT, H_FOLDERS, H_SONG_GRIP, H_SONG_OUT, H_DONE,
};
bool over(Rect r);                                            // the mouse is on it
bool pressed(int what, int n);                                // the finger is
void button(AzIcon icon, float x, float y, float size, Color c, int what, const char *name);
extern int hot_text;                                          // room for labels that must live until the next frame
const char *kept(const char *s);
void kept_frame(void);

// ---- what's open: a page's head and songs, kept as the library is
typedef struct Feed {
  StreamId id;
  int uses;
  uint32_t seen;
  StreamPageFeed *head_feed;
  StreamSongs *songs_feed;
  uint64_t head_at, songs_at;
  const StreamPage *page;                                     // NULL while nothing is known
  const StreamRows *rows;
  StreamSort sort;
  bool reversed;
  bool editing;                                               // a playlist of yours: its songs can be moved and taken out
} Feed;
Feed *feed(StreamId id);                                      // looks at it: good until the frame ends, or longer if kept
void feed_keep(Feed *f);
void feed_let_go(Feed *f);
void feeds_frame(void);
void feeds_close(void);
StreamList feed_list(const Feed *f);
StreamOrder feed_order(const Feed *f);
int feed_count(const Feed *f);
const StreamTrack *feed_track(const Feed *f, int i);
extern const char LIST_UPLOADS[], LIST_DOWNLOADED[], LIST_HISTORY[];   // lists that are nobody's album or playlist

// ---- song rows, on every screen that has them
typedef enum { ROW_NUMBER, ROW_COVER, ROW_TABLE } RowLook;
float row_height(RowLook look);
void song_row(Feed *f, int i, float x, float w, float middle, float alpha, RowLook look);
RowLook row_look(const Feed *f, float w);
void play_row(Feed *f, int i);
void song_grip(Feed *f, AzPhase phase, int n, float y);

// ---- the library: covers of everything, playlists among albums
const StreamItem *shelf(int *count);
const char *const *newest_in(StreamId playlist);              // covers of the last albums added to it; NULL-ended
void library_frame(bool hidden);
void library_close(void);
bool library_known(void);                                     // it was read, even if it is empty
int shelf_place(StreamId id);                                 // -1: not there

// ---- screens
typedef struct { float x, y, size, yaw, pitch; } Spot;        // where a cover stands on the screen
void wall_draw(float leaving, StreamId hole);
bool wall_step(float dt);
Spot wall_spot(int i);
void wall_drag(float dy, float speed);
void wall_wheel(AzWheel how, float dy);
void wall_pinch(AzPhase phase, float scale, float x, float y);
void wall_top(void);

void flow_draw(float leaving);
bool flow_step(float dt);
void flow_go(int by);
void flow_to(int place, bool now);
int flow_middle(void);
float flow_place(void);
Feed *flow_feed(void);
bool flow_wheel(AzWheel how, float dx, float dy, float x, float y);
bool flow_drag(AzPhase phase, float dx, float y0);
void flow_press(int place);
void head_actions(Feed *f, float x, float y, float alpha);     // play, shuffle, download, save, more
void table_head(const Feed *f, float x, float y, float w, float alpha);
bool plays_from(StreamId id, bool *now);                      // what plays came from there; now: and isn't paused
Spot flow_spot(void);

void page_open(const StreamItem *it, Spot from);
bool page_step(float dt, bool held);
void pages_close(void);
void page_draw(int i);
void page_back(void);
int pages_open(void);
float page_in(int i);                                         // how far in, 0 to 1
StreamId page_id(int i);
Feed *page_feed(void);                                        // the top one's
void page_drag(float dy, float speed);
void page_drop(float speed);
bool page_is_pulled(void);
void page_wheel(AzWheel how, float dy);
void page_release(int n);

void search_draw(float leaving);
void search_chips_draw(float leaving);
float search_in(void);
void search_drop(float speed);
bool search_key(int key);
void search_close(void);
bool search_step(float dt);
bool search_on(void);
void search_begin(const char *query);
void search_end(void);
void search_typed(const char *text);
void search_open(int n);
void search_drag(float dy, float speed);
void search_wheel(AzWheel how, float dy);
const StreamItem *search_item(int n);
void search_shortcut(int n);
void head_draw(float alpha);                                  // the field, and you
float head_height(void);

void dock_draw(float away);
bool dock_step(float dt);
float dock_height(void);                                      // 0 while nothing plays
void scrub(AzPhase phase, float x, AzHot h);
float song_at(void);                                          // seconds, or where the finger has it
bool scrubbing(void);

typedef enum { PLAYER_COVER, PLAYER_LYRICS, PLAYER_QUEUE } PlayerMode;
void player_open(PlayerMode mode);
void player_close(void);
void player_reset(void);                                      // away at once
void player_mode(PlayerMode mode);
void player_choose(PlayerMode mode);                          // opens it there, or goes back to the cover if it is there already
bool player_step(float dt, bool held);
float player_in(void);
bool player_is_open(void);
void player_draw(void);
bool player_drag(float x0, float y0, float dy, float speed);  // true: the finger has the player itself
void player_drop(float speed);
void player_wheel(AzWheel how, float dy);
void player_line(int n);
float record_turn(void);                                      // the angle of the record on the platter
void queue_jump(int n);
void queue_take_out(int n);
void queue_grip(AzPhase phase, int n, float y);

// ---- choices, for a song or an album
void choices_for_item(const StreamItem *it);
void choices_for_track(const StreamTrack *t, Feed *in, StreamId key);
void choose_playlist(StreamList songs);
void choose_sort(Feed *f);
void sort_feed(Feed *f, StreamSort s);                         // the same again turns it round
const char *choices_subject(void);
void choices_draw(void);
bool choices_step(float dt);
bool choices_open(void);
void choices_close(void);
void choices_pick(int n);
void choices_drag(float dy, float speed);
void choices_drop(float speed);
void choices_wheel(AzWheel how, float dy);

// ---- settings
void settings_open(const char *page);
void settings_frame(void);
void settings_typed(const char *id, const char *text, bool done);
void name_playlist(StreamId rename, const StreamList *songs, bool import);

void hold(AzHot h);                                           // the choices for what a finger rests on
void say(const char *text);                                   // for a moment, near the foot
void answered(void *context, const StreamAnswer *a);          // a `done` that says what went wrong
void open_thing(const StreamItem *it);                        // from anywhere: its page
