// Things a person did that went wrong once, each found by somebody who tried to. Part of main.m.
static int layer_n(void) { AzLayer a[32]; return az_layers(a, 32); }
static bool tab_to(int what, int n) {
  for (int i = 0; i < 64; i++) { app.key('\t', false), go(.1); for (int k = 0; k < 64; k++) if (az_chosen(what, k)) return true; } (void)n; return false;
}
static void a_tap_after_a_long_rest_is_a_tap(void) {
  phone(); stream_toggle(NULL); go(3);
  AzRect r = named("IGOR")->r;
  now += 10, fake_now = now;
  app.touch(AZ_TOUCH, r.x + 60, r.y + 60, now), run(.05), frame(), app.touch(AZ_UP, r.x + 60, r.y + 60, now), go(1);
  SO(page_is_open()); SO(!az_choices_are_open());
}
static void beside_a_row_on_a_phone_is_still_the_menu(void) {
  phone(); ui_settings(""), go(1);
  AzRect r = named("SoundCloud")->r; (void)r;
  AzRect a = named("aiden")->r;
  tap(a.x + 100, a.y - 25), go(1);                             // the title
  SO(az_menu_is_open());
  if (!az_menu_is_open()) ui_settings(""), go(1);
  az_menu_close(), go(1);
  ui_new_playlist(false), go(1); az_type_end(), go(.3);
  AzRect f = named("Name")->r;
  tap(200, f.y + f.h + 16 + 27), go(1);                        // a switch that is off limits, or on
  SO(az_menu_is_open());
}
static void the_panel_goes_when_it_is_its_turn(void) {
  window_(); ui_beside(2), go(1); app.key('?', false), typed("ty"), go(1);
  app.key(27, false), go(1);
  SO(!search_on()); SO(beside_open());
  window_(); ui_beside(2), go(1); if (!beside_open()) ui_beside(2), go(1);
  click(1000, 78, 1), go(1); SO(beside_open());
  window_(); if (!beside_open()) ui_beside(2), go(1); app.key('?', false), az_type_end(), go(1);
  click(1000, 78, 1), go(1); SO(beside_open()); SO(search_on());
}
static void what_turns_the_volume_scrolls_nothing(void) {
  window_(); see(11), go(1);
  for (int i = 0; i < 20; i++) app.wheel(AZ_FINGERS, 0, 10, 900, 400), run(1 / 120.0), frame();
  app.wheel(AZ_LIFTED, 0, 0, 900, 400), go(1);
  float at = page_scroll()->at; AzRect v = nth(H_VOLUME, 0).r; float x = v.x + 20, y = v.y + 10;
  for (int i = 0; i < 6; i++) app.wheel(AZ_FINGERS, 0, 5, x, y), run(1 / 120.0), frame();
  app.wheel(AZ_LIFTED, 0, 0, x, y);
  for (int i = 0; i < 20; i++) app.wheel(AZ_MOMENTUM, 0, 10, x, y), run(1 / 120.0), frame();
  app.wheel(AZ_STILL, 0, 0, x, y), go(1); SO(fabsf(page_scroll()->at - at) < 1);
}
static void return_does_what_is_chosen(void) {
  window_(); see(11), go(1); *fake_did = 0;
  if (tab_to(H_MORE, 0)) { app.key('\n', false), go(.5); SO(az_choices_are_open()); SO(!strstr(fake_did, "play")); }
  window_(); app.key('?', false), typed("ty"), go(1); *fake_did = 0;
  if (tab_to(H_SHORTCUT, 0)) { app.key('\n', false), go(1); SO(!page_is_open()); SO(!strstr(fake_did, "play")); }
  window_(); app.key('d', false), go(.5);
  if (tab_to(H_ME, 0)) { app.key('\n', false), go(1); SO(az_menu_is_open()); SO(!page_is_open()); }
}
static void a_song_that_goes_from_under_a_resting_finger_is_not_played(void) {
  phone(); ui_player(2), go(1.5); AzRect r = nth(H_JUMP, 4).r; *fake_did = 0;
  app.touch(AZ_TOUCH, r.x + 60, r.y + 25, now), go(.1); stream_next(NULL), go(.6);
  AzScroll *q = player_scroll(); float at = q->at; *fake_did = 0;
  moves(r.x + 60, r.y + 25, 0, -8, 12); float to = q->at; app.touch(AZ_UP, r.x + 60, r.y + 25 - 96, now), go(.5); SO(!strstr(fake_did, "jump")); SO(to > at + 40);
}
static void nor_is_a_row(void) {
  phone(); see(0), go(1); AzRect r = nth(H_ROW, 3).r; *fake_did = 0;
  app.touch(AZ_TOUCH, r.x + 100, r.y + 25, now), go(.1), fake_lose(0), go(.7);
  float at = page_scroll()->at; moves(r.x + 100, r.y + 25, 0, -8, 12); float to = page_scroll()->at;
  app.touch(AZ_UP, r.x + 100, r.y + 25 - 96, now), go(.5); SO(!strstr(fake_did, "play")); SO(to > at + 40);
}
static void words_that_cant_be_touched_close_nothing(void) {
  phone(); ui_settings("Spotify"), go(1); AzRect r = named("Use Spotify")->r;
  tap(200, r.y + r.h + 27), go(1); SO(az_menu_is_open());
}
static void a_list_that_was_held_is_let_go_of(void) {
  phone(); see(0), go(1); AzScroll *s = page_scroll(); az_scroll_to(s, s->end), go(1);
  int last = feed_count(page_feed()) - 1; AzRect r = nth(H_ROW, last).r;
  app.touch(AZ_TOUCH, r.x + 100, r.y + 15, now), go(.7), app.touch(AZ_UP, r.x + 100, r.y + 15, now), go(.5);
  SO(az_choices_are_open()); press("Remove from playlist"); fake_lose(0), go(2); SO(s->at <= s->end + 1);
}
static void the_wall_is_pinched_beside_the_panel(void) {
  for (int b = 0; b < 2; b++) {
    window_(); app.pinch(AZ_TOUCH, 1, 500, 400), app.pinch(AZ_UP, .4f, 500, 400), go(1); float w = named("IGOR")->r.w; if (b) ui_beside(2), go(1), w = named("IGOR")->r.w;
    app.pinch(AZ_TOUCH, 1, 500, 400), app.pinch(AZ_MOVE, 1.5f, 500, 400), app.pinch(AZ_UP, 1.9f, 500, 400), go(1);
    float to = named("IGOR")->r.w; SO(to > w + 20);
  }
}
static void what_is_carried_is_what_was_touched(void) {
  window_(); see(0), ui_beside(2), go(1); AzRect r = nth(H_ROW, 3).r; *fake_did = 0;
  StreamId was = feed_track(page_feed(), 3)->id;
  app.touch(AZ_TOUCH, r.x + 200, r.y + 20, now), run(.05), fake_lose(0), run(.1), frame();
  moves(r.x + 200, r.y + 20, (1180 - r.x - 200) / 20, 6, 20), app.touch(AZ_UP, 1180, r.y + 140, now), go(.4);
  SO(!strstr(fake_did, "later"));
}
static void a_page_that_is_pulled_may_go(void) {
  phone(); ui_settings("Spotify"), go(1);
  app.touch(AZ_TOUCH, 100, 500, now), moves(100, 500, 8, 0, 6);
  StreamItem it = fake_playlist(1); ui_show(&it), go(1); SO(!az_menu_is_open());
  moves(148, 500, 8, 0, 6), app.touch(AZ_UP, 196, 500, now), go(1);
}
static void the_bar_of_a_list_is_not_what_is_beside_it(void) {
  anew(true, 1000, 480), go(.5); ui_settings(""), go(1);
  app.pointer(993, 30);
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, 0, 4, 993, 200), run(1 / 120.0), frame();
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, 0, -4, 993, 200), run(1 / 120.0), frame();
  app.wheel(AZ_LIFTED, 0, 0, 993, 200), run(.1), frame(), run(.1), frame();
  int n, bar = 0; const AzHot *h = az_hots(&n); for (int i = 0; i < n; i++) bar |= h[i].what == AZ_BARS;
  app.touch(AZ_TOUCH, 993, 30, now), moves(993, 30, 0, 4, 10), app.touch(AZ_UP, 993, 70, now), go(1);
  SO(az_menu_is_open());
  if (!az_menu_is_open()) return;
  app.pointer(993, 30), run(.1), frame(); app.touch(AZ_TOUCH, 993, 30, now), run(.03), app.touch(AZ_UP, 993, 30, now), go(1); SO(az_menu_is_open());
}
static void right_goes_in_and_left_goes_out(void) {
  window_(); ui_settings(""), go(1);
  for (int i = 0; i < 6; i++) { app.key('d', false), go(.2); int n; const AzHot *h = az_hots(&n); bool on_ = false; for (int k = 0; k < n; k++) on_ |= h[k].label && !strcmp(h[k].label, "SoundCloud") && az_chosen(h[k].what, h[k].n); if (on_) break; }
  app.key('r', false), go(1); SO(layer_n() == 2);
  anew(true, 860, 700), go(.5); ui_settings("Spotify"), go(1); app.key('l', false), go(1); SO(layer_n() == 1);
}
static void the_keyboard_makes_room_for_the_menu(void) {
  phone(); ui_new_playlist(false), go(1); SO(az_typing());
  app.touch(AZ_TOUCH, 200, 500, now), moves(200, 500, 0, -10, 12), app.touch(AZ_UP, 200, 380, now), go(1); SO(az_menu_is_open()); SO(!az_typing());
}
static void the_wheel_works_wherever_it_is(void) {
  window_(); float a = wall_scroll()->at;
  for (int i = 0; i < 10; i++) app.wheel(AZ_FINGERS, 0, 8, 400, 780), run(1 / 120.0), frame();
  app.wheel(AZ_LIFTED, 0, 0, 400, 780), app.wheel(AZ_STILL, 0, 0, 400, 780); SO(wall_scroll()->at > a + 20); a = wall_scroll()->at;
  for (int i = 0; i < 10; i++) app.wheel(AZ_NOTCH, 0, 1, 200, 30), run(1 / 20.0), frame();
  SO(wall_scroll()->at > a + 20);
  ui_player(2), go(1); AzScroll *q = player_scroll(); a = q->at;
  for (int i = 0; i < 10; i++) app.wheel(AZ_NOTCH, 0, 1, 300, 300), run(1 / 20.0), frame();
  SO(q->at > a + 20);
}
static void what_slides_away_can_be_asked_for_again(void) {
  window_(); ui_settings(""), go(1); press("SoundCloud"), go(1); SO(layer_n() == 2);
  app.key(27, false), run(.1), frame(); press("SoundCloud"), go(1); SO(layer_n() == 2);
}
static void what_the_keys_choose_is_in_sight(void) {
  anew(true, 960, 700), go(.5); ui_beside(2), go(1); app.key('?', false), go(1);
  SO(tab_to(H_SHORTCUT, 0));
  for (int i = 0; i < 9; i++) app.key('r', false), go(.3);
  for (int i = 0; i < 9; i++) if (az_chosen(H_SHORTCUT, i)) { AzRect r = nth(H_SHORTCUT, i).r; SO(r.x + r.w <= on.page + 1); }
}
static void keys_come_before_the_next_frame(void) {
  window_(); ui_settings("SoundCloud"), go(1);
  bool there = false;
  for (int i = 0; i < 24 && !there; i++) { app.key(i > 1 ? 'u' : 'l', false), go(.2); int n; const AzHot *h = az_hots(&n); for (int k = 0; k < n; k++) there |= h[k].label && !strcmp(h[k].label, "Spotify") && az_chosen(h[k].what, h[k].n); }
  app.key('\n', false), app.key('d', false);                   // before the next frame
  go(1);
}
static void a_shaky_double_click_plays_once(void) {
  window_(); see(11), go(1); AzRect r = nth(H_ROW, 3).r; *fake_did = 0; float x = r.x + 200, y = r.y + 12;
  app.pointer(x, y), frame(); az_clicks = 1;
  app.touch(AZ_TOUCH, x, y, now), moves(x, y, 3, 0, 4), app.touch(AZ_UP, x + 12, y, now), run(.1), frame();
  az_clicks = 2; app.touch(AZ_TOUCH, x + 12, y, now), run(.03), app.touch(AZ_UP, x + 12, y, now); az_clicks = 0; go(.3); SO(!strstr(fake_did, "toggle")); const StreamPlayer *p = stream_player(NULL); SO(p->status == STREAM_PLAYING); stream_release(p);
}
static void hands(void) {
  a_tap_after_a_long_rest_is_a_tap();
  beside_a_row_on_a_phone_is_still_the_menu();
  the_panel_goes_when_it_is_its_turn();
  what_turns_the_volume_scrolls_nothing();
  return_does_what_is_chosen();
  a_song_that_goes_from_under_a_resting_finger_is_not_played();
  nor_is_a_row();
  words_that_cant_be_touched_close_nothing();
  a_list_that_was_held_is_let_go_of();
  the_wall_is_pinched_beside_the_panel();
  what_is_carried_is_what_was_touched();
  a_page_that_is_pulled_may_go();
  the_bar_of_a_list_is_not_what_is_beside_it();
  right_goes_in_and_left_goes_out();
  the_keyboard_makes_room_for_the_menu();
  the_wheel_works_wherever_it_is();
  what_slides_away_can_be_asked_for_again();
  what_the_keys_choose_is_in_sight();
  keys_come_before_the_next_frame();
  a_shaky_double_click_plays_once();
}
