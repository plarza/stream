// Stream's interface as an app sees it: what it needs from the app, and what the app tells it. Call all of it with az_lock held.
#pragma once
#include "stream_core.h"
#include "ui.h"

// What only an app can do. Called with the lock held, from any thread: nothing here may wait.
typedef enum {
  UI_SIGN_IN,           // with aza
  UI_SIGN_OUT,
  UI_SOUNDCLOUD,        // its sign-in page
  UI_SHOW_FILE,         // text: a path, in the Finder
  UI_PICK_MUSIC,        // folders of yours
  UI_PICK_DOWNLOADS,    // a folder for downloads
  UI_OPEN_URL,          // text
  UI_FELT,              // in the hand: a tick, or what it says: "grab", "done", "no"
  UI_COPY,              // text, to the clipboard
  UI_PASTE,             // what is on the clipboard, please: ui_pasted
  UI_LINK,              // the clipboard again, if it is a playlist's link: ui_pasted
  UI_ROUTE,             // where sound goes, beside "x y w h"
  UI_VOLUME,            // text: 0 to 1, to keep
  UI_SHARE,             // text: a link, to whomever; on an iPhone
  UI_HELD,              // text: "1" while a song is in the hand and "" once it isn't: until then its sound is wanted in small pieces
} UiWish;

typedef struct {
  void (*wish)(UiWish wish, const char *text);
  // A cover, decoded, on its way to a layer: then ui_pictured. `art` is a web address, a file's name in the covers' folder, or "me".
  // True: it was here before, and comes within a frame.
  bool (*picture)(const char *art, int layer);
} UiHost;

typedef struct {
  const char *name, *handle, *id;
  bool signed_in, asking, picture;   // asking: signing in, elsewhere
  int picture_version;
} UiMe;

AzApp ui_open(StreamCore *core, UiHost host, bool wide);
void ui_close(void);
// The covers of the library, one after the other, for whoever makes them ready before they are looked at; false past the last. With the lock.
bool ui_cover_at(int i, char art[512]);
void ui_pictured(int layer, const char *art, const Color *color);   // NULL: there is none
void ui_forget_pictures(void);                                      // their memory was taken back
void ui_me(UiMe me);
void ui_say(const char *text);
void ui_show(const StreamItem *item);
void ui_search(const char *query);
void ui_settings(const char *page);                                 // "" for the first
void ui_pasted(const char *text);
void ui_volume(float volume);                                       // what was kept
bool ui_back(void);                                                 // true if there was anywhere to go back from
int ui_is_beside(void);                                            // which of the two it is, or 0
void ui_beside(int mode);                                           // 1 lyrics, 2 the queue: beside the page if there is room, or away again
void ui_refresh(void);
void ui_player(int mode);                                           // 0 its cover, 1 lyrics, 2 the queue, -1 closed
void ui_new_playlist(bool import);
