// What is heard: gapless, on the frame, and through whatever happens to the queue, the network or the device.
#include "device.h"

static const size_t CUTS[] = {32003, 60001, 88200};

// The recording in tests/library/Gapless (make-fixtures.sh): the left channel's frame `i`.
static float wave_at(double i, uint32_t rate) {
  double t = i / rate * 2 * M_PI;
  return (float)(0.3 * sin(443 * t) + 0.2 * sin(997 * t + 0.5));
}

static float farthest(const Ear *ear, size_t from, size_t count, double at) {
  float worst = 0;
  for (size_t i = 0; i < count && from + i < ear->count; i++) worst = fmaxf(worst, fabsf(ear->left[from + i] - wave_at(at + (double)i, 44100)));
  return from + count <= ear->count ? worst : 9;
}

static bool has_recording(Device *d, void *songs) {
  const StreamFiles *files = stream_files(d->core);
  const StreamRows *rows = stream_songs(songs);
  bool done = files && !files->scanning && rows && rows->count == 32;
  aza_snap_drop(files);
  aza_snap_drop(rows);
  return done;
}

// A device with that folder, and the songs of one format.
static Device *recording(const char *format, StreamId ids[3]) {
  Device *d = device_mac();
  stream_set_music_folders(d->core, (const char *[]){"../tests/library/Gapless", "../tests/library/Music"}, 2);
  StreamSongs *songs = stream_songs_open(d->core, (StreamList){.kind = STREAM_UPLOADS}, (StreamOrder){0});
  until(d, 16, "the recording to be scanned", has_recording, songs);
  stream_songs_close(songs);
  for (int i = 0; i < 3; i++) {
    char title[16];
    snprintf(title, sizeof title, "%s%d", format, i + 1);
    ids[i] = song_named(d, title).id;
  }
  return d;
}

static bool has_shape(Device *d, void *context) {
  const StreamShape **shape = context;
  const StreamPlayer *p = stream_player(d->core);
  if (p && p->track) *shape = stream_shape(d->core, p->track);
  aza_snap_drop(p);
  return *shape != NULL;
}

static void a_song_is_seen_whole(void) {
  StreamId ids[3];
  Device *d = recording("flac", ids);
  play(d, stream_these(ids, 1), 0);
  const StreamShape *shape = NULL;
  until(d, 16, "the song to be listened to", has_shape, &shape);
  // Two tones, the same from end to end: as loud everywhere, and little in them that is high.
  int most = 0, loud = 0, high = 0;
  for (int i = 0; shape && i < STREAM_SHAPE; i++) {
    most = shape->loud[i] > most ? shape->loud[i] : most;
    loud += shape->loud[i];
    high += shape->high[i];
  }
  CHECK_INT(most, 255);
  CHECK(loud / STREAM_SHAPE > 96);
  CHECK(high / STREAM_SHAPE < 96);
  aza_snap_drop(shape);
  device_free(d);
}

static float seam_off(const Ear *ear, size_t at, double off) {
  float worst = 0;
  for (size_t i = at - 2048; i < at + 2048; i++) worst = fmaxf(worst, fabsf(ear->left[i] - wave_at((double)i + off, 48000)));
  return worst;
}

static void an_album_cut_from_one_recording_is_heard_as_the_recording(void) {
  StreamId ids[3];
  Device *d = recording("flac", ids);
  device_ends(d);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), 0);
  ear_hear_out(&ear);
  CHECK_INT(ear.count, CUTS[2]);  // every frame, once
  CHECK(farthest(&ear, 512, CUTS[2] - 512, 512) < 1.0f / 32000);  // as the file has it, after the fade in
  ear_free(&ear);
  // On a device with another rate the seams are as smooth as the rest.
  ear = ear_on(d, 48000);
  play(d, stream_these(ids, 3), 0);
  ear_hear_out(&ear);
  CHECK_INT(ear.count, 96000);
  if (ear.count == 96000) {
    // The filter puts all of it a part of a frame off, always the same: found in the middle of a song, it must hold
    // at the seams.
    double off = 0;
    for (double move = 0.5; move > 1e-6; move /= 2) {
      double tries[] = {off - move, off, off + move};
      for (int i = 0; i < 3; i++) {
        if (seam_off(&ear, 16000, tries[i]) < seam_off(&ear, 16000, off)) off = tries[i];
      }
    }
    CHECK(seam_off(&ear, (size_t)(32003 * 48 / 44.1), off) < 2e-4f);
    CHECK(seam_off(&ear, (size_t)(60001 * 48 / 44.1), off) < 2e-4f);
  }
  ear_free(&ear);
  device_free(d);
}

static bool plays_title(Device *d, void *title) {
  return strcmp(playing(d), title) == 0;
}

static void songs_change_on_the_frame_and_the_place_is_what_is_heard(void) {
  StreamId ids[3];
  Device *d = recording("mp3", ids);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), 0);
  ear_hear(&ear, 22050);
  uint32_t at = stream_position_ms(d->core);
  CHECK(at >= 498 && at <= 502);
  ear_hear(&ear, CUTS[0] - 22050 - 64);
  PLAYING(d, "mp31");
  ear_hear(&ear, 2048);
  until(d, 2, "the second song to show", plays_title, "mp32");
  CHECK(stream_position_ms(d->core) < 60);
  ear_free(&ear);
  device_free(d);
}

static StreamId context_of(Device *d) {
  const StreamPlayer *player = stream_player(d->core);
  StreamId id = player->context_id;
  aza_snap_drop(player);
  return id;
}

static void an_album_plays_in_order_and_the_queue_works(void) {
  Device *d = device_mac();
  Ear ear = ear_on(d, 44100);
  StreamItem album = item_named(d, STREAM_UPLOADED_ALBUMS, "Night Drive");
  FINE(d, stream_play(d->core, stream_songs_of(album.id), (StreamOrder){0}, 0, &album, false, got_it, &got));
  PLAYING(d, "Neon Lights");
  CHECK_INT(status(d), STREAM_PLAYING);
  CHECK_INT(context_of(d), album.id);
  ear_hear(&ear, 22050);
  QUEUE(d, 'c', "Tunnel|Overpass|Last Exit");
  // Play Next goes before the rest of the album, Play Later after anything added.
  FINE(d, stream_play_later(d->core, these(d, "Sunrise"), got_it, &got));
  FINE(d, stream_play_next(d->core, these(d, "Loose Song"), got_it, &got));
  QUEUE(d, 'u', "Loose Song|Sunrise");
  stream_next(d->core);
  PLAYING(d, "Loose Song");
  stream_pause(d->core);
  CHECK_INT(status(d), STREAM_PAUSED);
  stream_resume(d->core);
  CHECK_INT(status(d), STREAM_PLAYING);
  stream_previous(d->core);
  PLAYING(d, "Neon Lights");
  ear_free(&ear);
  device_free(d);
}

static void a_song_added_at_the_last_moment_is_still_next(void) {
  StreamId ids[3];
  Device *d = recording("flac", ids);
  device_ends(d);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), 0);
  // All three are decoded long before the first ends: the ring holds ten seconds.
  ear_hear(&ear, CUTS[0] - 1000);
  aza_sleep(NULL, 100);
  FINE(d, stream_play_next(d->core, these(d, "wav3"), got_it, &got));
  ear_hear(&ear, 1000 + 28199);
  // The third part of the recording, from its first frame, right after the first.
  CHECK(farthest(&ear, CUTS[0], 28199, (double)CUTS[1]) < 1.0f / 32000);
  ear_hear_out(&ear);
  CHECK_INT(ear.count, CUTS[2] + 28199);
  // Repeat, asked for in a song's last moment, plays it again.
  ear.count = 0;
  play(d, stream_these(ids, 3), 0);
  ear_hear(&ear, CUTS[0] - 1000);
  stream_set_repeat(d->core, true);
  ear_hear(&ear, 1000 + 20000);
  PLAYING(d, "flac1");
  CHECK(farthest(&ear, CUTS[0] + 10000, 1, 10000) < 1e-4f);
  ear_free(&ear);
  device_free(d);
}

static void empty(Ear *ear) {
  while (ear_pull(ear, 512)) {
  }
}

static void a_seek_is_heard_from_that_frame_and_pausing_loses_nothing(void) {
  StreamId ids[3];
  Device *d = recording("alac", ids);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), 0);
  ear_hear(&ear, 1000);
  stream_seek(d->core, 500);
  ear.count = 0;
  ear_hear(&ear, 6000);
  // What was playing fades out in 512 frames; then it's the song from half a second in.
  size_t at = 0;
  while (at < 700 && !(farthest(&ear, at + 3000, 1, 25050) < 1e-4f && farthest(&ear, at + 4000, 1, 26050) < 1e-4f)) at++;
  CHECK(at <= 512);
  stream_pause(d->core);
  empty(&ear);
  uint32_t place = stream_position_ms(d->core);
  aza_sleep(NULL, 50);
  CHECK_INT(ear_pull(&ear, 512), 0);
  CHECK_INT(stream_position_ms(d->core), place);
  stream_seek(d->core, 200);
  CHECK_INT(status(d), STREAM_PAUSED);
  CHECK_INT(stream_position_ms(d->core), 200);
  stream_resume(d->core);
  ear.count = 0;
  ear_hear(&ear, 3000);
  CHECK(farthest(&ear, 2000, 1, 8820 + 2000) < 1e-4f);  // from where it was sought to while paused
  ear_free(&ear);
  device_free(d);
}

static uint32_t apart(uint32_t a, uint32_t b) {
  return a > b ? a - b : b - a;
}

static void a_device_with_another_rate_goes_on_from_the_same_place(void) {
  StreamId ids[3];
  Device *d = recording("flac", ids);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), 0);
  ear_hear(&ear, 22050);
  // Headphones came out, and AirPlay went on: 48 kHz now.
  stream_pause(d->core);
  empty(&ear);
  uint32_t place = stream_position_ms(d->core);
  ear_free(&ear);
  ear = ear_on(d, 48000);
  CHECK(apart(stream_position_ms(d->core), place) <= 1);
  CHECK_INT(status(d), STREAM_PAUSED);
  stream_resume(d->core);
  ear_hear(&ear, 4800);
  CHECK(apart(stream_position_ms(d->core), place + 100) <= 2);
  ear_free(&ear);
  device_free(d);
}

static void a_song_that_cant_play_says_why_and_the_next_one_does(void) {
  Device *d = device_mac();
  aza_make_folders(in_dir(d, "music"), NULL);
  copy_song(d, "Gapless/flac1.flac", "music/1.flac");
  copy_song(d, "Gapless/flac2.flac", "music/2.flac");
  copy_song(d, "Gapless/flac3.flac", "music/3.flac");
  stream_set_music_folders(d->core, (const char *[]){in_dir(d, "music")}, 1);
  SONGS(d, UPLOADS, "1|2|3");
  unlink(in_dir(d, "music/2.flac"));
  device_ends(d);
  Ear ear = ear_on(d, 44100);
  play(d, UPLOADS, 0);
  ear_hear_out(&ear);
  CHECK_INT(ear.count, CUTS[0] + CUTS[2] - CUTS[1]);
  CHECK_STR(aza_str(said(d, 0)), "Couldn’t play: the file of “2” isn't there");
  CHECK_INT(d->message_count, 1);
  ear_free(&ear);
  device_free(d);
}

static void a_connection_that_breaks_mid_song_isnt_heard(void) {
  World *w = world_new();
  world_song(w, "a", "A", "Neon Coast", 726, "X1");
  Device *d = device_online(w);
  FINE(d, stream_hand_off(d->core, stream_id("spotify:track:a"), 1, 0, got_it, &got));
  stream_pause(d->core);
  device_ends(d);
  Ear ear = ear_on(d, 44100);
  atomic_store(&d->line->breaks_after, 5000);
  uint32_t logins = atomic_load(&d->line->logins);
  FINE(d, stream_play_item(d->core, stream_id("spotify:track:a"), false, got_it, &got));
  ear_hear_out(&ear);
  CHECK_INT(ear.count, CUTS[0]);  // each frame once
  CHECK(farthest(&ear, 4096, CUTS[0] - 2048 - 4096, 4096) < 0.06f);  // no seam where it was taken up again
  CHECK_INT(atomic_load(&d->line->logins), logins + 1);  // over a new session
  CHECK_STR(aza_str(said(d, 0)), "");
  ear_free(&ear);
  device_free(d);
}

static void your_files_play_without_spotify_and_its_downloads_without_a_connection(void) {
  World *w = world_new();
  world_song(w, "a", "A", "Neon Coast", 726, "X1");
  Device *d = device_online(w);
  StreamId a = stream_id("spotify:track:a");
  FINE(d, stream_hand_off(d->core, a, 1, 0, got_it, &got));
  stream_pause(d->core);
  FINE(d, stream_download(d->core, stream_these(&a, 1), got_it, &got));
  SONGS(d, DOWNLOADED, "A");
  atomic_store(&d->line->shut, true);
  atomic_store(&d->line->live, false);
  uint32_t opened = atomic_load(&d->line->opened);
  device_ends(d);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these((StreamId[]){a, song_named(d, "Tunnel").id}, 2), 0);
  ear_hear_out(&ear);
  CHECK(ear.count > CUTS[0] + 200000);
  CHECK_INT(atomic_load(&d->line->opened), opened);
  // As loud as Spotify would have it: 6 dB down.
  CHECK(fabsf(ear.left[10000] / wave_at(10000, 44100) - 0.501f) < 0.1f);
  ear_free(&ear);
  device_free(d);
}

static void it_opens_where_it_was_left(void) {
  StreamId ids[3];
  Device *d = recording("flac", ids);
  Ear ear = ear_on(d, 44100);
  play(d, stream_these(ids, 3), stream_id("00000001"));
  ear_hear(&ear, 8820);
  stream_set_shuffle(d->core, false);
  FINE(d, stream_play_next(d->core, stream_these(ids, 1), got_it, &got));
  stream_pause(d->core);
  uint32_t place = stream_position_ms(d->core);
  ear_free(&ear);
  device_again(d);
  PLAYING(d, "flac2");
  CHECK_INT(status(d), STREAM_PAUSED);
  CHECK_INT(stream_position_ms(d->core), place);
  QUEUE(d, 'u', "flac1");
  QUEUE(d, 'c', "flac3");
  ear = ear_on(d, 44100);
  stream_resume(d->core);
  ear_hear(&ear, 2000);
  CHECK(farthest(&ear, 1500, 1, (double)CUTS[0] + place * 441 / 10 + 1500) < 0.02f);
  ear_free(&ear);
  device_free(d);
}

static uint32_t wanted_place;
static bool is_left_there(const StreamPage *page) {
  return page->episode_count && apart(page->episodes[0].resume_ms, wanted_place) < 3;
}

static bool is_heard(const StreamPage *page) {
  return page->episode_count && page->episodes[0].played;
}

static void an_episode_goes_on_where_it_was_and_counts_as_heard_at_its_end(void) {
  World *w = world_new();
  world_add(w, &w->spotify_shows, "{\"uri\":\"spotify:show:pod\",\"name\":\"Night Talk\",\"publisher\":\"Juno\",\"images\":[],\"description\":\"Late.\"}");
  static const char *const days[][2] = {{"e2", "2026-12-20"}, {"e1", "2026-12-13"}};
  for (int i = 0; i < 2; i++) {
    world_add(w, &w->episodes, "{\"uri\":\"spotify:episode:%s\",\"name\":\"%s\",\"duration_ms\":60000,\"release_date\":\"%s\",\"description\":\"Talk\"}", days[i][0], days[i][0], days[i][1]);
  }
  Device *d = device_online(w);
  StreamId show = stream_id("spotify:show:pod");
  StreamPageFeed *feed = stream_page_open(d->core, show);
  FINE(d, stream_page_refresh(feed, got_it, &got));
  const StreamPage *page = page_of(d, show);
  CHECK(page && page->episode_count == 2);
  if (page) CHECK_STR(aza_str(page->detail), "2 episodes");
  aza_snap_drop(page);
  Ear ear = ear_on(d, 44100);
  FINE(d, stream_play_item(d->core, show, false, got_it, &got));
  PLAYING(d, "e2");  // the newest one not heard
  ear_hear(&ear, 20000);
  stream_pause(d->core);
  wanted_place = stream_position_ms(d->core);
  CHECK(wait_page(d, show, is_left_there));
  // Something else, and back: it goes on there.
  FINE(d, stream_play_item(d->core, song_named(d, "Dew").id, false, got_it, &got));
  FINE(d, stream_play_item(d->core, show, false, got_it, &got));
  CHECK(stream_position_ms(d->core) >= wanted_place - 3);
  ear_hear_out(&ear);
  CHECK(wait_page(d, show, is_heard));
  FINE(d, stream_play_item(d->core, show, false, got_it, &got));
  PLAYING(d, "e1");
  stream_page_close(feed);
  ear_free(&ear);
  device_free(d);
}

static bool has_two_more(Device *d, void *context) {
  (void)context;
  char titles[256];
  return queue_titles(d, 'a', titles, sizeof titles) == 2;
}

static void autoplay_follows_on_from_the_last_song_without_a_gap(void) {
  World *w = world_new();
  world_song(w, "a", "A", "Neon Coast", 726, "X1");
  Device *d = device_online(w);
  d->line->follow_on[0] = "B";
  d->line->follow_on[1] = "C";
  Ear ear = ear_on(d, 44100);
  FINE(d, stream_hand_off(d->core, stream_id("spotify:track:a"), 1, 0, got_it, &got));
  ear_hear(&ear, 8192);
  until(d, 4, "autoplay's songs", has_two_more, NULL);
  // The queue goes on by itself until C, which asks again and gets nothing new.
  pthread_mutex_lock(&d->line->lock);
  d->line->follow_on[0] = NULL;
  pthread_mutex_unlock(&d->line->lock);
  ear_hear_out(&ear);
  CHECK(ear.count > 3 * CUTS[0] - 100);
  PLAYING(d, "C");
  ear_free(&ear);
  device_free(d);
}

static bool has_some_more(Device *d, void *context) {
  (void)context;
  char titles[1024];
  return queue_titles(d, 'a', titles, sizeof titles) >= 3;
}

static void what_goes_with_a_song_of_your_own_follows_it(void) {
  Device *d = device_mac();                     // with nobody to ask
  StreamId song = song_named(d, "Tunnel").id;
  Ear ear = ear_on(d, 44100);
  FINE(d, stream_play_item(d->core, song, false, got_it, &got));
  ear_hear(&ear, 8192);
  until(d, 4, "songs like it", has_some_more, NULL);
  const StreamQueue *queue = stream_queue(d->core);
  for (uint32_t i = 0; i < queue->autoplay_count; i++) CHECK(queue->autoplay[i].track->id != song);
  aza_snap_drop(queue);
  ear_free(&ear);
  device_free(d);
}

static bool home_has_a_song(Device *d, void *context) {
  (void)context;
  const StreamHome *home = stream_home(d->core);
  bool has = home->songs.count == 1 && home->albums.count && strcmp(home->albums.items[0].title, "Night Drive") == 0 && home->artists.count &&
             strcmp(home->artists.items[0].title, "Neon Coast") == 0;
  aza_snap_drop(home);
  return has;
}

static void a_song_is_in_history_once_it_was_heard(void) {
  World *w = world_new();
  Device *d = device_online(w);
  stream_set_lastfm_key(d->core, "key", "secret");
  Ear ear = ear_on(d, 44100);
  StreamItem album = item_named(d, STREAM_UPLOADED_ALBUMS, "Night Drive");
  play(d, stream_songs_of(album.id), 0);
  // Six seconds long: half of one that short.
  ear_hear(&ear, 44100 * 2);
  PLAYS(d, "");
  ear_hear(&ear, 44100 * 2);
  PLAYS(d, "Neon Lights");
  StreamHistoryFeed *feed = stream_history_open(d->core);
  const StreamHistory *history;
  while (!(history = stream_history(feed))) aza_sleep(NULL, 1);
  CHECK(history->count == 1 && history->plays[0].playable && strcmp(history->plays[0].device, "Mac") == 0);
  CHECK(history->day_count == 1 && history->days[0].plays == 1 && strlen(history->days[0].day) == 10);
  aza_snap_drop(history);
  stream_history_close(feed);
  // Its album and artist come along on Home.
  until(d, 4, "Home", home_has_a_song, NULL);
  // Too short to scrobble by Last.fm's rule, and nobody was signed in anyway.
  CHECK_INT(w->lastfm, 0);
  ear_free(&ear);
  device_free(d);
}

static void without_a_network_a_page_says_so_in_words(void) {
  World *w = world_new();
  Device *d = device_online(w);
  world_offline(w, true);
  StreamPageFeed *feed = stream_page_open(d->core, stream_id("spotify:album:never"));
  Got answer = GOT(d, stream_page_refresh(feed, got_it, &got));
  CHECK_STR(aza_str(answer.message), "No connection");
  stream_page_close(feed);
  device_free(d);
}

#define PLAYING_TESTS                                                                                                                                        \
  TEST(an_album_cut_from_one_recording_is_heard_as_the_recording), TEST(a_song_is_seen_whole), TEST(songs_change_on_the_frame_and_the_place_is_what_is_heard),                         \
      TEST(an_album_plays_in_order_and_the_queue_works), TEST(a_song_added_at_the_last_moment_is_still_next),                                              \
      TEST(a_seek_is_heard_from_that_frame_and_pausing_loses_nothing), TEST(a_device_with_another_rate_goes_on_from_the_same_place),                       \
      TEST(a_song_that_cant_play_says_why_and_the_next_one_does), TEST(a_connection_that_breaks_mid_song_isnt_heard),                                      \
      TEST(your_files_play_without_spotify_and_its_downloads_without_a_connection), TEST(it_opens_where_it_was_left),                                      \
      TEST(an_episode_goes_on_where_it_was_and_counts_as_heard_at_its_end), TEST(autoplay_follows_on_from_the_last_song_without_a_gap), TEST(what_goes_with_a_song_of_your_own_follows_it),                    \
      TEST(a_song_is_in_history_once_it_was_heard), TEST(without_a_network_a_page_says_so_in_words)
