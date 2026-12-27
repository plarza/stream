// Stream's interface, in C on aza's engine. The app gives it what the library says and does what it asks for; it draws, and knows every gesture.
#pragma once
#include "az.h"
#include "ui.h"

typedef enum { ST_SONG, ST_ALBUM, ST_ARTIST, ST_PLAYLIST, ST_SHOW } StKind;
typedef struct { const char *id, *title, *by, *art, *behind[3]; int kind; } StItem;             // behind: covers of what was added to a playlist last
typedef struct { const char *key, *id, *title, *by, *art; int seconds; bool here; float coming; } StSong;   // here: downloaded; coming: 0 to 1 while it is
typedef struct { const char *id, *title, *detail, *art; int kind, songs; bool saved, can_save, pinned, can_download, here, coming; int more; } StPage;   // more: albums under an artist's songs
typedef struct { const char *id, *title, *by, *art, *context; int status; float seconds, total; double at; bool shuffle, repeat, waiting; } StPlayer;   // status 0 none, 1 playing, 2 paused; at: when seconds was true
typedef struct { float at; const char *text; } StLine;
typedef struct { const char *id, *title; AzIcon icon; bool red; } StChoice;

// What it asks of the app. `id` is a song's, a page's or a choice's; n a place in a list or a yes or no.
typedef enum {
  ST_OPEN, ST_ROWS, ST_CLOSED,                       // a page: its head and songs please; rows n to n + v of it, now; it's gone
  ST_PLAY_ROW, ST_PLAY_PAGE, ST_PLAY_ITEM,           // a page from row n; whole, shuffled if n; anything by its id
  ST_TOGGLE, ST_NEXT, ST_PREVIOUS, ST_SEEK, ST_SHUFFLE, ST_REPEAT,
  ST_SAVE, ST_PIN, ST_DOWNLOAD,                      // a page, n: on or off
  ST_SEARCH,                                         // for id
  ST_HOLD_ROW, ST_HOLD_ITEM, ST_HOLD_PLAYING, ST_CHOSE, ST_ADD,  // choices for row n of page id, for an item, for the song playing; one was chosen; a playlist for the song playing
  ST_LYRICS, ST_QUEUE, ST_JUMP, ST_TAKE_OUT,         // of the song playing; the queue; to its nth; without its nth
  ST_TYPED,                                          // in a field of the settings, by its id; n when it's done. az_typed() has it
  ST_SETTINGS, ST_FELT                               // a tap was felt: 0 light, 1 firm
} StAsk;
extern void (*st_ask)(int what, const char *id, int n, float v);
extern void (*st_picture)(const char *art, int layer, int pixels);     // to be put in this layer; then st_pictured

void st_connect(void (*ask)(int, const char *, int, float), void (*picture)(const char *, int, int), void (*page)(const char *), void (*did)(const char *, const char *, bool, const char *));
void st_wall(const StItem *items, int n);
void st_found(const char *query, const StItem *items, int n, bool all);   // all: nothing more is coming
void st_page(const StPage *p);                                         // for every open page with its id
void st_rows(const char *page, int from, const StSong *rows, int n);
void st_rows_changed(const char *page);
void st_more(const char *page, const StItem *items, int n);            // an artist's albums
void st_playing(const StPlayer *p);
void st_lyrics(const char *song, const StLine *lines, int n, bool timed);
void st_queue(const StSong *songs, int n);
void st_choices(const char *title, const StChoice *c, int n);
void st_me(const char *art, bool signed_in);
void st_say(const char *message);
void st_pictured(int layer, const char *art, const Color *c);          // NULL colour: there is none
void st_open(const StItem *item);                                      // from outside: a link, Siri
void st_show_player(int mode);                                         // 0 its cover, 1 lyrics, 2 the queue, -1 closed
void st_search(const char *query);

void st_draw(float w, float h, float scale, double now, bool wide, Rect safe);   // between az_begin and az_end; safe: what no notch or window button covers
bool st_step(float dt, double now);                                    // true while something moves
void st_touch(int phase, float x, float y, double t);                  // 0 down, 1 moved, 2 up, 3 called off
void st_pinch(int phase, float scale, float x, float y);
void st_wheel(float dx, float dy, float x, float y);
void st_secondary(float x, float y);                                   // the other mouse button
void st_pointer(float x, float y);                                     // a mouse, with no button down
bool st_key(int key);                                                  // 'l' 'r' 'u' 'd' arrows, '\n', 27, ' '
