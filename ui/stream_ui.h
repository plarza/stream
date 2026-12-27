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
  UI_FELT,              // a tick in the hand
} UiWish;

typedef struct {
  void (*wish)(UiWish wish, const char *text);
  // A cover, decoded, on its way to a layer: then ui_pictured. `art` is a web address, a file's name in the covers' folder, or "me".
  void (*picture)(const char *art, int layer);
} UiHost;

typedef struct {
  const char *name, *handle, *id;
  bool signed_in, asking, picture;   // asking: signing in, elsewhere
  int picture_version;
} UiMe;

AzApp ui_open(StreamCore *core, UiHost host, bool wide);
void ui_close(void);
void ui_pictured(int layer, const char *art, const Color *color);   // NULL: there is none
void ui_forget_pictures(void);                                      // their memory was taken back
void ui_me(UiMe me);
void ui_say(const char *text);
void ui_show(const StreamItem *item);
void ui_search(const char *query);
void ui_settings(const char *page);                                 // "" for the first
void ui_player(int mode);                                           // 0 its cover, 1 lyrics, 2 the queue, -1 closed
void ui_new_playlist(bool import);
