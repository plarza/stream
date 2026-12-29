// Your files, the lists they make, and finding things in them.
#include "device.h"

#define MUSIC "../tests/library/Music"
static const StreamList UPLOADS = {.kind = STREAM_UPLOADS};
static const StreamList DOWNLOADED = {.kind = STREAM_DOWNLOADED};

static void same_files(const char *a, const char *b) {
  AzaBuf x = {0};
  AzaBuf y = {0};
  CHECK(aza_read_file(&x, a, NULL) && aza_read_file(&y, b, NULL));
  CHECK(aza_same(aza_all(&x), aza_all(&y)));
  aza_free(&x);
  aza_free(&y);
}

static void copy_song(Device *d, const char *from, const char *to) {
  AzaBuf source = {0};
  AzaBuf target = {0};
  aza_add_format(&source, "../tests/library/%s", from);
  aza_add_format(&target, "%s/%s", d->dir, to);
  CHECK_INT(copyfile(source.at, target.at, NULL, COPYFILE_DATA), 0);
  aza_free(&source);
  aza_free(&target);
}

static const char *in_dir(Device *d, const char *name) {
  AzaBuf path = {0};
  aza_add_format(&path, "%s/%s", d->dir, name);
  const char *text = keep_text(path.at);
  aza_free(&path);
  return text;
}

static void scanning_fills_every_section(void) {
  Device *mac = device_mac();
  SHELF(mac, STREAM_UPLOADED_ALBUMS, "Morning Light|Night Drive|Singles");
  // A featured artist isn't an artist of their own.
  StreamItem ada = item_named(mac, STREAM_UPLOADED_ARTISTS, "Ada Field");
  CHECK_INT(ada.kind, STREAM_ARTIST);
  StreamItem night = item_named(mac, STREAM_UPLOADED_ALBUMS, "Night Drive");
  SONGS(mac, stream_songs_of(night.id), "Neon Lights|Tunnel|Overpass|Last Exit");
  StreamTrack first = row_track(mac, stream_songs_of(night.id), 0);
  CHECK(strncmp(first.quality, "FLAC", 4) == 0);
  // Its cover is a file by its hash.
  const StreamFolders *folders = stream_folders(mac->core);
  AzaBuf cover = {0};
  aza_add_format(&cover, "%s/%s", folders->covers, first.art);
  same_files(cover.at, MUSIC "/Neon Coast - Night Drive/cover.jpg");
  aza_free(&cover);
  aza_snap_drop(folders);
  // Your own files aren't downloads.
  SONGS(mac, DOWNLOADED, "");
  device_free(mac);
}

static void files_that_come_change_and_go_are_followed(void) {
  Device *d = device_mac();
  aza_make_folders(in_dir(d, "music"), NULL);
  copy_song(d, "Music/Neon Coast - Night Drive/01 Neon Lights.flac", "music/a.flac");
  copy_song(d, "Music/Neon Coast - Night Drive/02 Tunnel.flac", "music/b.flac");
  stream_set_music_folders(d->core, (const char *[]){in_dir(d, "music")}, 1);
  SONGS(d, UPLOADS, "Neon Lights|Tunnel");
  StreamItem pin = item_named(d, STREAM_UPLOADED_ALBUMS, "Night Drive");
  stream_set_pinned(d->core, &pin, true);
  CHECK(stream_is_pinned(d->core, pin.id));
  // One is another song now, one is gone, one is new: the album has nothing left.
  copy_song(d, "Music/Ada Field - Morning Light/03 Kettle.mp3", "music/c.mp3");
  unlink(in_dir(d, "music/b.flac"));
  unlink(in_dir(d, "music/a.flac"));
  stream_scan(d->core);
  SONGS(d, UPLOADS, "Kettle");
  SHELF(d, STREAM_UPLOADED_ALBUMS, "Morning Light");
  // A folder that isn't there says nothing of what was in it.
  rename(in_dir(d, "music"), in_dir(d, "away"));
  stream_scan(d->core);
  aza_sleep(NULL, 300);
  SONGS(d, UPLOADS, "Kettle");
  device_free(d);
}

static bool has_cover(Device *d, const char *album, bool wait) {
  uint64_t since = aza_ticks_ms();
  for (;;) {
    if (item_named(d, STREAM_UPLOADED_ALBUMS, album).art) return true;
    if (!wait || late(since, 8)) return false;
    pump(d);
    aza_sleep(NULL, 8);
  }
}

// A file with no picture in it or beside it gets the one of its song, and only of that. The picture itself is kept.
static void a_song_without_a_cover_finds_its_own(void) {
  World *w = world_new();
  static const char FOUND[] = "{\"data\":[{\"title\":\"Kettle\",\"duration\":%d,\"artist\":{\"name\":\"%s\"},\"album\":{\"cover_xl\":\"%s/pictures/kettle\"}}]}";
  AzaArena arena = {0};
  Device *d = device_new((Setup){.world = w});
  aza_make_folders(in_dir(d, "music"), NULL);
  copy_song(d, "Music/Ada Field - Morning Light/03 Kettle.mp3", "music/c.mp3");
  w->deezer = (char *)aza_put_format(&arena, FOUND, 6, "Somebody Else", w->url).at;   // the same name, another's song
  stream_set_music_folders(d->core, (const char *[]){in_dir(d, "music")}, 1);
  SONGS(d, UPLOADS, "Kettle");
  uint64_t since = aza_ticks_ms();
  while (!world_requests(w, "/sc-api/search/tracks") && !late(since, 8)) aza_sleep(NULL, 8);
  aza_sleep(NULL, 100);
  CHECK(!has_cover(d, "Morning Light", false));
  // Nobody had it: it isn't asked for again at once.
  size_t asked = world_requests(w, "/deezer/");
  CHECK_INT(asked, 1);
  device_free(d);

  d = device_new((Setup){.world = w});
  aza_make_folders(in_dir(d, "music"), NULL);
  copy_song(d, "Music/Ada Field - Morning Light/03 Kettle.mp3", "music/c.mp3");
  w->deezer = (char *)aza_put_format(&arena, FOUND, 6, "Ada Field", w->url).at;
  stream_set_music_folders(d->core, (const char *[]){in_dir(d, "music")}, 1);
  CHECK(has_cover(d, "Morning Light", true));
  const char *art = item_named(d, STREAM_UPLOADED_ALBUMS, "Morning Light").art;
  CHECK(art && strlen(art) == 64);                            // by its hash: it is here
  device_free(d);
  aza_arena_free(&arena);
}

static const StreamResults *results_of(Device *d, StreamSearch *search, const char *query, StreamFilter filter, bool finished) {
  uint64_t asked = stream_search_for(search, query, filter);
  uint64_t since = aza_ticks_ms();
  while (!late(since, 16)) {
    const StreamResults *results = stream_search(search);
    if (results && results->asked == asked && (results->finished || !finished)) return results;
    aza_snap_drop(results);
    pump(d);
    aza_sleep(NULL, 1);
  }
  fprintf(stderr, "nothing came of searching for \"%s\"\n", query);
  exit(1);
}

static const StreamItem *result_named(const StreamResults *results, const char *title) {
  for (uint32_t i = 0; i < results->items.count; i++) {
    if (strcmp(results->items.items[i].title, title) == 0) return &results->items.items[i];
  }
  return NULL;
}

static void a_new_song_is_found_at_once(void) {
  Device *mac = device_mac();
  StreamSearch *search = stream_search_open(mac->core);
  const StreamResults *r = results_of(mac, search, "tunnel", STREAM_FIND_ALL, false);
  const StreamItem *tunnel = result_named(r, "Tunnel");
  CHECK(tunnel && tunnel->kind == STREAM_TRACK && strcmp(tunnel->subtitle, "Song · Neon Coast") == 0);
  aza_snap_drop(r);
  r = results_of(mac, search, "ada", STREAM_FIND_ALL, false);
  CHECK(r->items.count && r->items.items[0].kind == STREAM_ARTIST);  // an artist's name puts the artist first
  aza_snap_drop(r);
  // By any word, the last one unfinished, whatever the order, the case or the accents.
  static const char *const queries[] = {"coast tun", "TÜNNEL", "night tunn"};
  for (int i = 0; i < 3; i++) {
    r = results_of(mac, search, queries[i], STREAM_FIND_SONGS, false);
    CHECK(result_named(r, "Tunnel"));
    aza_snap_drop(r);
  }
  r = results_of(mac, search, "tunnel", STREAM_FIND_ALBUMS, false);
  CHECK_INT(r->items.count, 0);
  aza_snap_drop(r);
  r = results_of(mac, search, "  ", STREAM_FIND_ALL, true);
  CHECK_INT(r->items.count, 0);
  aza_snap_drop(r);
  stream_search_close(search);
  device_free(mac);
}

static void songs_sort_and_filter_as_asked(void) {
  Device *mac = device_mac();
  SORTED(mac, UPLOADS, ((StreamOrder){.sort = STREAM_BY_TITLE}), "Dew|Kettle|Last Exit|Loose Song|Neon Lights|Overpass|Sunrise|Tunnel");
  SORTED(mac, UPLOADS, ((StreamOrder){.sort = STREAM_BY_TITLE, .reversed = true}), "Tunnel|Sunrise|Overpass|Neon Lights|Loose Song|Last Exit|Kettle|Dew");
  SORTED(mac, UPLOADS, ((StreamOrder){.sort = STREAM_BY_ALBUM}), "Sunrise|Dew|Kettle|Neon Lights|Tunnel|Overpass|Last Exit|Loose Song");
  SORTED(mac, UPLOADS, ((StreamOrder){.find = "neon ex"}), "Last Exit");
  // Playing it plays what's shown, from the one that was tapped. What was there stays until the new rows are.
  StreamSongs *songs = stream_songs_open(mac->core, UPLOADS, (StreamOrder){0});
  AzaBuf titles = {0};
  while (!read_songs(mac, songs, &titles)) aza_sleep(NULL, 1);
  StreamOrder order = {.sort = STREAM_BY_TITLE, .reversed = true, .find = "e"};
  uint64_t before = stream_songs_generation(songs);
  stream_songs_reorder(songs, order);
  const StreamRows *rows = stream_songs(songs);
  CHECK(rows);
  while (stream_songs_generation(songs) == before) {
    aza_snap_drop(rows);
    aza_sleep(NULL, 1);
    rows = stream_songs(songs);
  }
  aza_snap_drop(rows);
  rows = stream_songs(songs);
  FINE(mac, stream_play(mac->core, UPLOADS, order, rows->rows[1].key, NULL, false, got_it, &got));
  PLAYING(mac, rows->rows[1].track->title);
  aza_clear(&titles);
  for (uint32_t i = 2; i < rows->count; i++) add_title(&titles, rows->rows[i].track->title);
  QUEUE(mac, 'c', titles.at);
  aza_free(&titles);
  aza_snap_drop(rows);
  stream_songs_close(songs);
  device_free(mac);
}

static void a_list_on_screen_hears_of_a_change_and_only_of_that(void) {
  Device *mac = device_mac();
  StreamSongs *songs = stream_songs_open(mac->core, UPLOADS, (StreamOrder){0});
  AzaBuf titles = {0};
  while (!read_songs(mac, songs, &titles)) aza_sleep(NULL, 1);
  aza_sleep(NULL, 100);
  const StreamRows *first = stream_songs(songs);
  uint64_t generation = stream_songs_generation(songs);
  StreamTrack dew = song_named(mac, "Dew");
  StreamItem item = stream_item_of(&dew);
  stream_pick(mac->core, &item);
  aza_sleep(NULL, 200);
  CHECK_INT(stream_songs_generation(songs), generation);  // another table is nobody's business
  aza_make_folders(in_dir(mac, "music"), NULL);
  copy_song(mac, "Gapless/flac1.flac", "music/New.flac");
  stream_set_music_folders(mac->core, (const char *[]){MUSIC, in_dir(mac, "music")}, 2);
  SONGS(mac, UPLOADS, "Dew|Kettle|Last Exit|Loose Song|Neon Lights|New|Overpass|Sunrise|Tunnel");
  // One row more, and the others are the very same songs.
  const StreamRows *now = stream_songs(songs);
  CHECK(now->count == 9 && now->rows[0].track == first->rows[0].track && now->rows[8].track == first->rows[7].track);
  aza_snap_drop(now);
  aza_snap_drop(first);
  aza_free(&titles);
  stream_songs_close(songs);
  device_free(mac);
}

#define LUMEN "\"artists\":[{\"name\":\"Lumen\",\"uri\":\"spotify:artist:lumen\"}]"

static void albums_and_artists_are_what_you_saved_and_your_files_keep_their_own(void) {
  World *w = world_new();
  world_add(w, &w->spotify_saved, "{\"uri\":\"spotify:album:dusk\",\"name\":\"Dusk\"," LUMEN ",\"images\":[]}");
  world_add(w, &w->spotify_followed, "{\"uri\":\"spotify:artist:lumen\",\"name\":\"Lumen\",\"images\":[]}");
  Device *mac = device_online(w);
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  SHELF(mac, STREAM_ALBUMS, "Dusk");
  SHELF(mac, STREAM_ARTISTS, "Lumen");
  SHELF(mac, STREAM_UPLOADED_ALBUMS, "Morning Light|Night Drive|Singles");
  // Off, a service leaves the library; taken out, an album does, there too.
  StreamPreferences p = {.normalization = true, .autoplay = true, .scrobbling = true, .services_off = 1 << STREAM_SPOTIFY};
  stream_set_preferences(mac->core, &p);
  const StreamPreferences *shown = stream_preferences(mac->core);
  CHECK_INT(shown->services_off, 1 << STREAM_SPOTIFY);  // at once
  aza_snap_drop(shown);
  SHELF(mac, STREAM_ALBUMS, "");
  p.services_off = 0;
  stream_set_preferences(mac->core, &p);
  SHELF(mac, STREAM_ALBUMS, "Dusk");
  FINE(mac, stream_set_saved(mac->core, stream_id("spotify:album:dusk"), false, got_it, &got));
  SHELF(mac, STREAM_ALBUMS, "");
  CHECK_INT(w->saved.count, 1);
  if (w->saved.count) CHECK_STR(w->saved.items[0], "DELETE spotify:album:dusk");
  device_free(mac);
}

static void a_change_a_service_refuses_is_taken_back(void) {
  World *w = world_new();
  world_add(w, &w->spotify_saved, "{\"uri\":\"spotify:album:refused\",\"name\":\"Dusk\"," LUMEN ",\"images\":[]}");
  Device *mac = device_online(w);
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  Got answer = GOT(mac, stream_set_saved(mac->core, stream_id("spotify:album:refused"), false, got_it, &got));
  CHECK_INT(answer.error, STREAM_FAILED);
  SHELF(mac, STREAM_ALBUMS, "Dusk");
  device_free(mac);
}

#define DUSK_SONG(id, n)                                                                                                                                          \
  "{\"uri\":\"spotify:track:" id n "\",\"name\":\"Dusk " n "\",\"duration_ms\":60000,\"track_number\":" n ",\"disc_number\":1,"                                    \
  "\"artists\":[{\"uri\":\"spotify:artist:lumen\",\"name\":\"Lumen\"}]}"
#define DUSK_ALBUM(id, name, songs, next)                                                                                                                          \
  "{\"uri\":\"spotify:album:" id "\",\"name\":\"" name "\",\"release_date\":\"2019-05-17\",\"label\":\"Night Label\",\"images\":[],"                              \
  "\"artists\":[{\"uri\":\"spotify:artist:lumen\",\"name\":\"Lumen\"}],\"tracks\":{\"items\":[" songs "],\"next\":" next "}}"

static bool is_pinned_page(const StreamPage *page) {
  return page->pinned;
}

static void an_album_opens_with_what_is_known_then_whole_and_not_again(void) {
  World *w = world_new();
  world_add(w, &w->spotify_albums, DUSK_ALBUM("dusk", "Dusk", DUSK_SONG("d", "2") "," DUSK_SONG("d", "1"), "null"));
  Device *mac = device_online(w);
  StreamId id = stream_id("spotify:album:dusk");
  CHECK(no_page_of(mac, id));
  StreamPageFeed *feed = stream_page_open(mac->core, id);
  FINE(mac, stream_page_refresh(feed, got_it, &got));
  const StreamPage *p = page_of(mac, id);
  CHECK(p);
  if (p) {
    CHECK_STR(aza_str(p->item.title), "Dusk");
    CHECK_STR(aza_str(p->detail), "2019 · 2 songs · 2 min");
    CHECK_STR(aza_str(p->description), "℗ Night Label");
    CHECK(p->songs == 2 && p->can_download == 2 && p->downloaded == 0 && !p->saved && !p->pinned);
  }
  SONGS(mac, stream_songs_of(id), "Dusk 1|Dusk 2");
  FINE(mac, stream_page_refresh(feed, got_it, &got));
  CHECK_INT(world_requests(w, "/spotify/albums/dusk"), 1);
  // Pinned, the page says so by itself, and at once.
  stream_set_pinned(mac->core, &p->item, true);
  const StreamPage *pinned = stream_page(feed);
  CHECK(pinned && pinned->pinned);
  aza_snap_drop(pinned);
  CHECK(wait_page(mac, id, is_pinned_page));
  PINS(mac, "Dusk");
  aza_snap_drop(p);
  stream_page_close(feed);
  device_free(mac);
}

static void a_playlist_spotify_keeps_to_itself_comes_over_the_session(void) {
  World *w = world_new();
  snprintf(w->closed, sizeof w->closed, "mix");
  Device *mac = device_online(w);
  StreamId id = stream_id("spotify:playlist:mix");
  StreamPageFeed *feed = stream_page_open(mac->core, id);
  FINE(mac, stream_page_refresh(feed, got_it, &got));
  const StreamPage *p = page_of(mac, id);
  CHECK(p && strcmp(p->item.title, "Made for you") == 0);
  aza_snap_drop(p);
  SONGS(mac, stream_songs_of(id), "First Mix|Second Mix");
  // Looked at, not kept: it isn't in the library.
  SHELF(mac, STREAM_PLAYLISTS, "");
  stream_page_close(feed);
  device_free(mac);
}

static void an_artists_page_opens_with_what_it_said_last(void) {
  World *w = world_new();
  Device *mac = device_online(w);
  mac->line->overview =
      "{\"data\":{\"artistUnion\":{\"uri\":\"spotify:artist:lumen\",\"profile\":{\"name\":\"Lumen\",\"biography\":{\"text\":\"From <a>here</a>.\"}},"
      "\"stats\":{\"monthlyListeners\":1234567,\"followers\":9},\"discography\":{\"topTracks\":{\"items\":[{\"track\":{\"uri\":\"spotify:track:top\",\"name\":\"Top\","
      "\"duration\":{\"totalMilliseconds\":1000},\"artists\":{\"items\":[]},\"albumOfTrack\":{\"uri\":\"spotify:album:x\",\"coverArt\":{\"sources\":[]}}}}]}}}}}";
  StreamId id = stream_id("spotify:artist:lumen");
  StreamPageFeed *feed = stream_page_open(mac->core, id);
  FINE(mac, stream_page_refresh(feed, got_it, &got));
  const StreamPage *p = page_of(mac, id);
  CHECK(p && p->artist);
  if (p && p->artist) {
    CHECK_STR(aza_str(p->item.title), "Lumen");
    CHECK_STR(aza_str(p->detail), "1,234,567 monthly listeners");
    CHECK_STR(aza_str(p->artist->biography), "From here.");
  }
  aza_snap_drop(p);
  SONGS(mac, stream_songs_of(id), "Top");
  stream_page_close(feed);
  device_again(mac);
  p = page_of(mac, id);
  CHECK(p && strcmp(p->detail, "1,234,567 monthly listeners") == 0);  // offline too
  aza_snap_drop(p);
  device_free(mac);
}

static void pins_show_on_home_in_order(void) {
  Device *mac = device_mac();
  StreamItem morning = item_named(mac, STREAM_UPLOADED_ALBUMS, "Morning Light");
  StreamItem night = item_named(mac, STREAM_UPLOADED_ALBUMS, "Night Drive");
  stream_set_pinned(mac->core, &morning, true);
  stream_set_pinned(mac->core, &night, true);
  // Before they're written, and after.
  const StreamHome *home = stream_home(mac->core);
  CHECK(home->pins.count == 2 && strcmp(home->pins.items[0].art, morning.art) == 0);
  aza_snap_drop(home);
  aza_sleep(NULL, 100);
  PINS(mac, "Morning Light|Night Drive");
  stream_set_pinned(mac->core, &night, false);
  CHECK(!stream_is_pinned(mac->core, night.id));
  PINS(mac, "Morning Light");
  device_free(mac);
}

static bool home_has_played(Device *d, void *context) {
  (void)context;
  const StreamHome *home = stream_home(d->core);
  bool so = home->recents.count == 1 && strcmp(home->recents.items[0].title, "Night Drive") == 0 && home->artists.count && strcmp(home->artists.items[0].title, "Neon Coast") == 0;
  aza_snap_drop(home);
  return so;
}

static void home_hears_of_what_you_played(void) {
  Device *mac = device_mac();
  const StreamHome *home = stream_home(mac->core);
  CHECK_INT(home->recents.count, 0);
  aza_snap_drop(home);
  StreamItem album = item_named(mac, STREAM_UPLOADED_ALBUMS, "Night Drive");
  FINE(mac, stream_play_item(mac->core, album.id, false, got_it, &got));
  until(mac, 8, "Home", home_has_played, NULL);
  device_free(mac);
}

static const StreamLyrics *words_of(Device *d, const char *title) {
  StreamTrack track = song_named(d, title);
  const StreamLyrics *lyrics = stream_lyrics(d->core, &track);
  uint64_t since = aza_ticks_ms();
  while (lyrics->state == STREAM_LYRICS_LOOKING && !late(since, 16)) {
    aza_snap_drop(lyrics);
    aza_sleep(NULL, 2);
    lyrics = stream_lyrics(d->core, &track);
  }
  return lyrics;
}

static void lyrics_come_from_beside_the_file_and_from_the_net(void) {
  World *w = world_new();
  Device *mac = device_online(w);
  const StreamLyrics *own = words_of(mac, "Loose Song");  // the .lrc next to the song
  CHECK(own->state == STREAM_LYRICS_FOUND && own->sync == STREAM_LINES);
  if (own->line_count) CHECK_STR(aza_str(own->lines[0].text), "First line of the loose song");
  aza_snap_drop(own);
  // And it's found by what one remembers of it.
  StreamSearch *search = stream_search_open(mac->core);
  uint64_t asked_ = stream_search_for(search, "line of the lose so", STREAM_FIND_LYRICS), began = aza_ticks_ms();
  const StreamResults *r = NULL;
  while (!((r = stream_search(search)) && r->asked == asked_ && r->finished) && !late(began, 8)) {
    aza_snap_drop(r);
    aza_sleep(NULL, 2);
  }
  CHECK(r && r->items.count == 1 && r->lines);
  if (r && r->items.count == 1 && r->lines) {
    CHECK_STR(aza_str(r->items.items[0].title), "Loose Song");
    CHECK_STR(aza_str(r->lines[0]->text), "First line of the loose song");
  }
  aza_snap_drop(r);
  stream_search_close(search);
  // Nothing anywhere: remembered, as LRCLIB said so.
  size_t asked = world_requests(w, "/lyrics/");
  for (int i = 0; i < 2; i++) {
    const StreamLyrics *none = words_of(mac, "Tunnel");
    CHECK_INT(none->state, STREAM_LYRICS_NONE);
    aza_snap_drop(none);
  }
  CHECK_INT(world_requests(w, "/lyrics/"), asked + 2);
  // Offline it isn't: the next time finds them.
  world_offline(w, true);
  const StreamLyrics *none = words_of(mac, "Dew");
  CHECK_INT(none->state, STREAM_LYRICS_NONE);
  aza_snap_drop(none);
  world_offline(w, false);
  pthread_mutex_lock(&w->lock);
  w->lyrics = "{\"syncedLyrics\":\"[00:01.00]Dew <00:02.00>falls\"}";
  pthread_mutex_unlock(&w->lock);
  stream_wake(mac->core);
  uint64_t since = aza_ticks_ms();
  const StreamLyrics *found = words_of(mac, "Dew");
  while (found->state != STREAM_LYRICS_FOUND && !late(since, 8)) {
    aza_snap_drop(found);
    aza_sleep(NULL, 10);
    found = words_of(mac, "Dew");
  }
  CHECK_INT(found->state, STREAM_LYRICS_FOUND);
  aza_snap_drop(found);
  device_free(mac);
}

static bool read_picks(Device *d, void *context, AzaBuf *titles) {
  (void)context;
  const StreamItems *items = stream_picked(d->core);
  for (uint32_t i = 0; items && i < items->count; i++) add_title(titles, items->items[i].title);
  aza_snap_drop(items);
  return true;
}

#define PICKED(d, want) compare(d, read_picks, NULL, want, __FILE__, __LINE__)

static void what_you_picked_from_search_is_remembered(void) {
  Device *mac = device_mac();
  StreamTrack track = song_named(mac, "Neon Lights");
  StreamItem song = stream_item_of(&track);
  StreamItem album = item_named(mac, STREAM_UPLOADED_ALBUMS, "Night Drive");
  stream_pick(mac->core, &song);
  PICKED(mac, "Neon Lights");
  aza_sleep(NULL, 2);
  stream_pick(mac->core, &album);
  PICKED(mac, "Night Drive|Neon Lights");
  aza_sleep(NULL, 2);
  stream_pick(mac->core, &song);
  PICKED(mac, "Neon Lights|Night Drive");
  stream_forget_picked(mac->core, song.id);
  PICKED(mac, "Night Drive");
  stream_forget_picked(mac->core, 0);
  PICKED(mac, "");
  device_free(mac);
}

static void it_all_works_without_a_network_or_an_account(void) {
  Device *d = device_new((Setup){0});
  const StreamHome *home = stream_home(d->core);
  CHECK(home && !home->pins.count && !home->recents.count && !home->songs.count);
  aza_snap_drop(home);
  device_scan(d);
  StreamSearch *search = stream_search_open(d->core);
  const StreamResults *r = results_of(d, search, "tunnel", STREAM_FIND_ALL, true);
  CHECK(r->items.count && strcmp(r->items.items[0].title, "Tunnel") == 0);
  CHECK(r->problem_count == 2 && r->problems[0].service == STREAM_SPOTIFY && r->problems[1].service == STREAM_SOUNDCLOUD);
  if (r->problem_count == 2) {
    CHECK_STR(aza_str(r->problems[0].message), "Connect Spotify to search it too");
    CHECK_STR(aza_str(r->problems[1].message), "SoundCloud can't be reached");
  }
  aza_snap_drop(r);
  stream_search_close(search);
  device_free(d);
}

static bool has_description(const StreamPage *page) {
  return page->description != NULL;
}

static void a_saved_album_never_opened_is_there_without_asking(void) {
  World *w = world_new();
  world_add(w, &w->spotify_saved, DUSK_ALBUM("dusk", "dusk", DUSK_SONG("dusk", "1") "," DUSK_SONG("dusk", "2"), "null"));
  // More songs than come along: fetched on its own, before anyone opens it.
  world_add(w, &w->spotify_saved, DUSK_ALBUM("long", "long", DUSK_SONG("long", "1") "," DUSK_SONG("long", "2"), "\"more\""));
  world_add(w, &w->spotify_albums, DUSK_ALBUM("long", "long", DUSK_SONG("long", "1") "," DUSK_SONG("long", "2"), "null"));
  Device *mac = device_online(w);
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  CHECK(wait_page(mac, stream_id("spotify:album:long"), has_description));
  world_offline(w, true);
  const StreamPage *p = page_of(mac, stream_id("spotify:album:dusk"));
  CHECK(p && p->songs == 2 && strcmp(p->description, "℗ Night Label") == 0);
  aza_snap_drop(p);
  CHECK_INT(world_requests(w, "/spotify/albums/dusk"), 0);
  device_free(mac);
}

#define LIBRARY_TESTS                                                                                                                                     \
  TEST(scanning_fills_every_section), TEST(files_that_come_change_and_go_are_followed), TEST(a_song_without_a_cover_finds_its_own), TEST(a_new_song_is_found_at_once), TEST(songs_sort_and_filter_as_asked), \
      TEST(a_list_on_screen_hears_of_a_change_and_only_of_that), TEST(albums_and_artists_are_what_you_saved_and_your_files_keep_their_own),               \
      TEST(a_change_a_service_refuses_is_taken_back), TEST(an_album_opens_with_what_is_known_then_whole_and_not_again),                                   \
      TEST(a_playlist_spotify_keeps_to_itself_comes_over_the_session), TEST(an_artists_page_opens_with_what_it_said_last), TEST(pins_show_on_home_in_order), \
      TEST(home_hears_of_what_you_played), TEST(lyrics_come_from_beside_the_file_and_from_the_net), TEST(what_you_picked_from_search_is_remembered),      \
      TEST(it_all_works_without_a_network_or_an_account), TEST(a_saved_album_never_opened_is_there_without_asking)
