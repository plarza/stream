// The interface in Chrome, on the made-up library: tests/ui/run.sh web
#include "fake.h"
#include "stream_ui.h"
#include <string.h>
__attribute__((import_module("host"), import_name("picture"))) void web_picture(const char *art, int layer);
static bool picture(const char *art, int layer) { return web_picture(strcmp(art, "me") ? art : "9.jpg", layer), false; }
static void wish(UiWish w, const char *text) { (void)w, (void)text; }
void web_pictured(int layer, const char *art, const Color *color) { ui_pictured(layer, art, color); }
AzApp web_app(bool wide) {
  fake_open();
  fake_play(9, 2, 63000);
  AzApp app = ui_open((StreamCore *)1, (UiHost){wish, picture}, wide);
  ui_me((UiMe){.name = "aiden", .handle = "aiden", .signed_in = true});
  return app;
}
