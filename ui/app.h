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
#define RED RGB(0xff453a)     // what can't be undone

static inline float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static inline float mix(float a, float b, float t) { return a + (b - a) * t; }
static inline float ease(float v, float a, float b) {   // 0 before a, 1 after b, and gently between
  v = clampf((v - a) / (b - a), 0, 1);
  return v * v * (3 - 2 * v);
}
static inline float toward(float at, float to, float dt, float speed) { return at + (to - at) * (1 - expf(-speed * dt)); }

// ---- the screen, this frame
typedef struct {
  float w, h, scale;
  float page;            // how wide what is under the player is: less than w while the words or the queue stand beside it
  float top, foot;       // the island's and the home line's room; 0 in a window
  bool wide;             // a window, with a mouse
  double now;
  float px, py;          // the mouse, or -1
  Vec2 sway;             // where the light has moved to
  bool moving;           // something said that it wants another frame
  bool slow;             // the same, and by itself: a record that turns, colours that drift
  bool covered;          // what is drawn now lies under something else: the mouse isn't on it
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
void copy_text(char *to, size_t room, const char *s);
void day_text(char out[32], const char *released);             // "Today", "3 Nov"
void clock_text(char out[16], float seconds);
float paragraph(float x, float y, float w, const char *s, TextStyle t, float step, bool draw);   // gives back its height
float crawl(float x, float baseline, float w, const char *s, TextStyle t);   // one line; goes by if it is too long
void paragraph_lit(float x, float y, float w, const char *s, TextStyle t, float step, float lit);

// ---- covers: asked for when first drawn, kept while there is room, the longest unseen going first
typedef struct {
  int layer;       // -1: not here yet
  float in;        // how much of it is here
  Color color;
} Cover;
Cover cover(const char *art, float points);
void cover_soon(const char *art, float points);               // it will be wanted
void cover_round(const char *art, float x, float y, float size, float alpha);   // an artist
void cover_flat(Rect r, float radius, const char *art, float alpha, AzIcon none);
void covers_frame(void);
void covers_forget(void);
void cover_again(const char *art);                            // it is another picture now

// ---- real things
Room room(float distance);
int sleeve(const char *art, Pose p, float size, float light);
typedef struct { int front; float size; } Stood;              // the body in front, and how big it is
Vec2 seen_at(int body, float x, float y, float distance);
Stood stand(const StreamItem *it, Pose p, float size, float light);   // a playlist is a stack: what was added last looks out behind it
const char *who(const StreamTrack *t);                        // who it is by; "" where nobody knows
const char *art_of_song(const StreamTrack *t);
const char *art_of(const StreamItem *it);                     // its picture, or plain card with its name

typedef struct {
  const char *album;       // "spotify:album:…"
  Vinyl how;
  uint32_t one, two, three;
  const char *label;       // "rrggbb rrggbb": paper and ink; "@name": a picture of it; NULL: not known
} Pressing;
typedef struct { StreamId album; const char *art, *title, *by; int songs; } Disc;
const Pressing *pressing_of(StreamId album);
const char *label_of(const Disc *d, const Pressing *made);
Color label_color(const Disc *d, const Pressing *made);
int record(int front, const Disc *d, float out, float turn);  // out of the middle of that sleeve
void mirror_from(int first_body, float floor, float reach, float strength);        // everything since that body
int next_body(void);

// ---- fingers and wheels
enum { SHELF = 8192 };                                        // so many covers on the wall
typedef struct { float at, speed, from, to; bool goes; } Scroll;             // from: how far up it may stand, 0 or less
bool scroll_catch(Scroll *s);                                 // a finger is on it: it stands still but for that. Gives back whether it was moving
void scroll_let_go(bool thrown);
void scroll_slows(float speed);                               // the finger still has it, and goes no further
bool scroll_caught(const Scroll *s);
void wall_pointed(void);                                      // the mouse was moved
bool scroll_step(Scroll *s, float end, float dt);
void scroll_drag(Scroll *s, float dy, float speed, float end, float view);
void scroll_wheel(Scroll *s, AzWheel how, float dy, float end);
void scroll_to(Scroll *s, float to);                          // there, in a moment
void scroll_bar(int which, Scroll *s, float x, float top, float foot, float end);   // seen while it moves; in a window it can be taken hold of
void scroll_bar_touch(AzPhase phase, int which, float y);
bool scroll_page(Scroll *s, int key, float view, float end);  // page up and down, home, end

// ---- everything that can be touched
enum {
  H_NONE, H_ITEM, H_ITEM_PLAY, H_FOUND, H_RELEASE, H_ROW, H_ROW_MORE, H_SEARCH, H_CLEAR, H_ME, H_SHORTCUT,
  H_BAR, H_SCRUB, H_TOGGLE, H_NEXT, H_PREVIOUS, H_SHUFFLE, H_REPEAT, H_LYRICS, H_QUEUE, H_ADD, H_WHO, H_COVER, H_LINE, H_VOLUME,
  H_JUMP, H_TAKE_OUT, H_GRIP, H_PLAY, H_PLAY_SHUFFLED, H_SAVE, H_DOWNLOAD, H_PIN, H_MORE, H_SORT, H_BACK, H_CLOSE, H_CHOICE, H_AWAY, H_UNDO,
  H_CONNECT, H_FOLDERS, H_SONG_GRIP, H_SONG_OUT, H_DONE,
  H_ROW_NEXT, H_SEE_COVER, H_COVER_AWAY, H_PILL, H_FIND, H_FIND_END, H_BIO, H_AGAIN, H_STOP_DOWNLOADS, H_FORGET, H_FORGET_ALL, H_PROBLEM,
  H_QUEUE_CLEAR, H_ROUTE, H_COLOURS, H_PLAYER_MORE, H_WHO_ELSE, H_MUTE, H_BESIDE_AWAY, H_DISC, H_TOP, H_SLEEVE, H_NEWEST, H_SCROLL, H_FIELD,
};
bool over(Rect r);                                            // the mouse is on it
void about_to(StreamId song, bool touched);                   // it is under the mouse, or under a finger: so that it plays at once
bool under_mouse(int what, int n);                            // it is what a click would find
void finger_ends(void);                                       // whatever it was doing: something else takes the screen
bool pressed(int what, int n);                                // the finger is
// ---- a phone's screens are cards. One comes out of what was touched, goes with the finger that pulls it, and goes back there; what is under it steps back.
typedef struct { Spring x, y; float fx, fy; } Held;           // by a finger that came down at fx, fy
void held_drag(Held *h, float dx, float dy);
void held_drift(Held *h, float dt);                            // thrown away, it goes on a little
bool held_step(Held *h, float dt, bool finger);               // let go, it comes back
float held_far(const Held *h);                                // 0 where it belongs, 1 as good as gone
typedef struct { Rect cut; float round, scale, off; Vec2 move; } Card;   // off: 0 where it fills the screen
Card card_of(const Held *h, Rect from, float round, Vec2 on_it, Vec2 there, float scale, float in);   // `on_it` on the card comes from `there`, `scale` times as large
void card_shade(const Card *c, float alpha);                  // before it
void card_end(int begun, const Card *c, float alpha);
void steps_back(int begun, float by);                         // the end of what is under a card
float hand(int what, int n);                                  // 0 to 1: how far it is pressed in, and out again
typedef struct { StreamId is; char now[2][256], was[2][256]; double at, seen; } Turning;
typedef struct { char now[512], was[512]; double at, seen; } Changing;
float changes(Changing *c, const char *art);                  // the same for a picture
float turns(Turning *t, StreamId is, const char *a, const char *b);   // 0 to 1: from the words that were to those that are
void play_or_pause(bool playing, float x, float y, float size, Color c);
void button_in(float wide, AzIcon icon, float x, float y, float size, Color c, int what, const char *name);   // with no more room than that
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
  char find[128];                                             // only songs with this in them
  char problem[256];                                          // why there is nothing here
  bool no_spotify;                                            // and that is why
  int part;                                                   // your files: songs, albums or artists. An artist: which kind of release
  bool all;                                                   // the whole of what is said about an artist
  uint8_t *picked;                                            // in a window: the rows that are picked, for the clipboard and the menu
  int picked_n, picked_room, anchor, reach;                   // reach: where a pick with shift goes to, from the anchor
} Feed;
Feed *feed(StreamId id);                                      // looks at it: good until the frame ends, or longer if kept
void feed_keep(Feed *f);
void feed_let_go(Feed *f);
void feeds_frame(void);
void feed_again(Feed *f);                                     // asks for it once more
void feed_find(Feed *f, const char *words);
void feeds_close(void);
StreamList feed_list(const Feed *f);
StreamOrder feed_order(const Feed *f);
int feed_count(const Feed *f);
const StreamTrack *feed_track(const Feed *f, int i);
extern const char LIST_UPLOADS[], LIST_DOWNLOADED[], LIST_HISTORY[];   // lists that are nobody's album or playlist

// ---- song rows, on every screen that has them
typedef enum { ROW_NUMBER, ROW_COVER, ROW_TABLE, ROW_EPISODE } RowLook;
float row_height(RowLook look);
void song_row(Feed *f, int i, float x, float w, float middle, float alpha, RowLook look);
RowLook row_look(const Feed *f, float w);
void play_row(Feed *f, int i);
int song_in_hand(const Feed *f);                              // which row is carried, or -1
bool song_can_move(const Feed *f);
int song_goes_to(void);                                       // the place it would have now
void song_grip(Feed *f, AzPhase phase, int n, float y, float high);
void press_row(Feed *f, int i);                               // plays it; with shift or command it is only picked
bool row_picked(const Feed *f, int i);
void pick_to(Feed *f, int i);
void pick_only(Feed *f, int i);
StreamList picked_songs(Feed *f, int i);                      // the picked ones if `i` is among them, or it alone
void picked_clear(Feed *f);
void take_out_picked(Feed *f, int i);
void copied_songs(const char *text, StreamList songs);        // what the clipboard has, and which songs that is
extern StreamId pasting;                                      // the playlist the clipboard is asked for
void swiped(int what, int n, bool right);
bool page_key(int key);                                        // up, down and return, in the songs of what is open
bool edit_key(Feed *f, int key);                              // select all, copy, cut, paste, delete
void dancing(float x, float y, Color c, bool playing);        // the bars beside what plays

// A row that is pulled to the side, on a phone: to the right it plays next, to the left it is taken out.
extern struct Swipe { int what, n; float at; bool out, lost; uint64_t key; } swipe;
uint64_t thing_key(int what, int n);                          // which song, album, … a row is

void swipe_drag(AzHot on, float dx, bool out, uint64_t key);
void swipe_drop(bool gone);
bool swipe_step(float dt);
float swipe_draw(int what, int n, Rect r);                    // gives back how far the row is moved

// ---- what is heard
enum { HEARD_BANDS = 48 };
typedef struct { float band[HEARD_BANDS], energy, kick, flow; } Heard;
const Heard *hear(void);                                      // keeps it coming, for as long as it is asked
void hear_step(float dt, bool playing);

// ---- the app's own preferences, the same on every device
bool preference_text(const char *key, char *out, size_t n);
bool preference_on(const char *key, bool otherwise);

// ---- the library: covers of everything, playlists among albums
const StreamItem *shelf(int *count);
const char *const *newest_in(StreamId playlist);              // covers of the last albums added to it; NULL-ended
void library_frame(bool hidden);
void library_close(void);
bool library_known(void);                                     // it was read, even if it is empty
int shelf_place(StreamId id);                                 // -1: not there
bool shelf_is_new(int n);                                    // a release of these weeks that was not opened yet

// ---- screens
typedef struct { float x, y, size, yaw, pitch; } Spot;        // where a cover stands on the screen
void wall_draw(float leaving);
bool wall_step(float dt);
Spot wall_spot(int i);
void wall_drag(float dy, float speed);
void wall_wheel(AzWheel how, float dy);
void wall_pinch(AzPhase phase, float scale, float x, float y);
void wall_top(void);
void wall_drop(void);
Scroll *wall_scroll(void);
void wall_refresh(void);                                      // asks Spotify what is new
bool wall_key(int key);
void wall_close(void);

void head_actions(Feed *f, float x, float y, float alpha);     // play, shuffle, download, save, more
void table_head(const Feed *f, float x, float y, float w, float alpha);
bool plays_from(StreamId id, bool *now);                      // what plays came from there; now: and isn't paused

void page_open(const StreamItem *it, Spot from);
bool page_step(float dt, bool held);
void pages_close(void);
void page_draw(int i);
void page_back(void);
void pages_back(void);                                        // all of them
int pages_open(void);                                         // those that are sliding away too
bool page_is_open(void);                                      // one that is there to stay
Feed *page_keyed(void);                                       // the one that keys are for
float page_in(int i);                                         // how far in, 0 to 1
Feed *page_feed(void);                                        // the top one's
void page_drag(float dx, float dy, float x0, float y0, float speed);
float page_over(int i);                                       // how much it is over what is under it
void page_pull(float dx, float dy, float x0, float y0);        // it goes with the finger, wherever it is scrolled to
void page_drop(float across, float speed, bool gone);
bool fades(float in);                                         // less motion was asked for: into black and out of it, in place of a flight. In front of what is drawn as if it were there
bool page_is_out(StreamId id);                                // its cover is away from where it stands
Scroll *page_scroll(void);
void page_top(void);
void page_gone(StreamId id);                                  // there is no such thing any more
bool page_is_pulled(void);
void page_wheel(AzWheel how, float dy);
void page_release(int n);
void page_pill(int n);
void page_newest(float y);                                    // opens it, out of its cover there
const StreamItem *page_release_item(int n);
Spot page_cover_spot(void);
const char *page_art(void);
void page_find(void);                                         // a field for finding a song in what is open
void tip(Rect r, const char *name);                           // what an icon is, after the mouse rested on it a while
void tip_draw(void);
void see_cover(const char *art, Spot from);                   // one cover, as large as it goes
void see_cover_end(void);
bool seeing_cover(void);
void seen_cover_draw(void);
bool seen_cover_step(float dt);
void seen_cover_turn(float dx, float dy);

void search_draw(float leaving);
void search_chips_draw(float leaving);
float search_in(void);
void search_drop(float speed, bool gone);
Scroll *search_scroll(void);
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
void search_forget(int n);                                    // below 0: all of them
bool search_on_chips(float y);
void search_chips_pull(float dx);
void head_draw(float alpha);                                  // the field, and you
float head_height(void);

void dock_draw(float away);
bool dock_step(float dt);
float dock_height(void);                                      // 0 while nothing plays
void scrub(AzPhase phase, float x, AzHot h);
void scrub_part(AzPhase phase, float part);                   // the same, by a share of the song
void scrub_by(AzPhase phase, float seconds);                  // from where it is
float song_at(void);                                          // seconds, or where the finger has it
bool scrubbing(void);

typedef enum { PLAYER_COVER, PLAYER_LYRICS, PLAYER_QUEUE } PlayerMode;
void player_open(PlayerMode mode);
void player_close(void);
void beside_choose(PlayerMode mode);                          // the words or the queue beside the page, where there is room; else in the player
float beside_width(void);
void beside_draw(void);
bool beside_step(float dt);
bool beside_open(void);
PlayerMode beside_mode(void);
void names(const StreamTrack *t, float x, float y, float w, TextStyle s);   // who it is by, each name to be touched
void beside_close(void);
float player_pulled(void);
bool player_pulls(void);                                      // the finger has it
void player_pull(AzPhase phase, float dx, float speed);       // to the side: the next song, or the one before
void volume_set(float x, AzHot h);
void volume_mute(void);
void volume_nudge(float by);
float volume_now(void);
void player_reset(void);                                      // away at once
void player_mode(PlayerMode mode);
void player_choose(PlayerMode mode);                          // opens it there, or goes back to the cover if it is there already
bool player_step(float dt, bool held);
float player_in(void);
bool player_is_open(void);
void player_draw(void);
bool player_key(int key);                                     // the queue's songs, by the arrow keys
bool player_drag(float x0, float y0, float dy, float speed);  // true: the finger has the player itself
void player_drop(float speed, bool gone);
void player_lift(AzPhase phase, float dy, float speed);       // up out of the bar, under the finger
float player_over(void);
Scroll *player_scroll(float x, float y);                      // what a finger there moves, or NULL
void dock_reset(void);
void player_wheel(AzWheel how, float dy);
void player_line(int n);
bool disc_touch(AzPhase phase, float x, float y);              // false: it was only touched
float record_turn(void);                                      // the angle of the record on the platter
void queue_jump(int n);
void queue_take_out(int n);
uint64_t queue_key(int n);
const StreamTrack *queue_track(int n);
void queue_grip(AzPhase phase, int n, float y);

// ---- choices, for a song or an album
void choices_for_item(const StreamItem *it);
void choices_for_track(const StreamTrack *t, Feed *in, StreamId key);
void choices_for_picked(Feed *f, StreamList songs);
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
void choices_drop(float speed, bool gone);
bool choices_key(int key);
int choices_under(int n);                                     // the one the finger has slid to; answers the one before
void choices_reset(void);
Scroll *choices_scroll(void);
void choices_wheel(AzWheel how, float dy);

// ---- settings
void settings_open(const char *page);
void settings_frame(void);
void settings_link(const char *clipboard);
void settings_typed(const char *id, const char *text, bool done);
void name_playlist(StreamId rename, const StreamList *songs, bool import);

bool hold(AzHot h);                                           // the choices for what a finger rests on
void say_undo(const char *text);                              // with a button that takes it back
void take_out(StreamId playlist, const StreamId *keys, uint32_t n);
void say(const char *text);                                   // for a moment, near the foot
void answered(void *context, const StreamAnswer *a);          // a `done` that says what went wrong
void open_album_of(const StreamTrack *t);
void open_artist(StreamId id, const char *name);
void open_thing(const StreamItem *it);                        // from anywhere: its page
