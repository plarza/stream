// Your own playlists, and their copies on Spotify and SoundCloud.
#include "device.h"

static StreamId make(Device *d, const char *name, uint32_t copies, const char *songs) {
  StreamList list = songs ? these(d, songs) : (StreamList){0};
  Got made = GOT(d, stream_create_playlist(d->core, name, copies, songs ? &list : NULL, got_it, &got));
  CHECK_STR(aza_str(made.title), name);
  return made.item;
}

static void take_out(Device *d, StreamId playlist, uint32_t at) {
  StreamId key = row_key(d, stream_songs_of(playlist), at);
  stream_remove_songs(d->core, playlist, &key, 1);
}

static StreamCopy copy_now(Device *d, StreamId playlist, StreamSource service) {
  StreamCopy copy = {.problem = ""};
  const StreamPage *page = page_of(d, playlist);
  for (uint32_t i = 0; page && i < page->copy_count; i++) {
    if (page->copies[i].service != service) continue;
    copy = page->copies[i];
    copy.problem = keep_text(copy.problem);
  }
  aza_snap_drop(page);
  return copy;
}

// Once the page has heard of it: that it is there, with songs in it, or that it isn't.
static StreamCopy copy_on(Device *d, StreamId playlist, StreamSource service, bool there) {
  uint64_t since = aza_ticks_ms();
  StreamCopy copy = copy_now(d, playlist, service);
  while ((copy.on != there || (there && !copy.found)) && aza_ticks_ms() - since < 16 << 10) {
    aza_sleep(NULL, 1);
    copy = copy_now(d, playlist, service);
  }
  return copy;
}

static void a_playlist_is_made_and_edited(void) {
  Device *d = device_mac();
  StreamId list = make(d, "Late", 0, "Tunnel|Sunrise|Tunnel");
  SONGS(d, stream_songs_of(list), "Tunnel|Sunrise|Tunnel");  // a song may be in it twice
  StreamItem shown = item_named(d, STREAM_PLAYLISTS, "Late");
  CHECK_STR(aza_str(shown.subtitle), "3 songs");
  CHECK(shown.art && strcmp(shown.art, song_named(d, "Tunnel").art) == 0);
  take_out(d, list, 0);
  FINE(d, stream_add_songs(d->core, list, these(d, "Dew|Kettle"), got_it, &got));
  SONGS(d, stream_songs_of(list), "Sunrise|Tunnel|Dew|Kettle");
  stream_move_song(d->core, list, row_key(d, stream_songs_of(list), 3), row_key(d, stream_songs_of(list), 0));
  SONGS(d, stream_songs_of(list), "Kettle|Sunrise|Tunnel|Dew");
  // Its new name shows at once.
  StreamShelf *shelf = stream_shelf_open(d->core, STREAM_PLAYLISTS, NULL);
  stream_rename_playlist(d->core, list, "  Later ");
  const StreamItems *items = stream_shelf(shelf);
  CHECK(items && items->count == 1 && strcmp(items->items[0].title, "Later") == 0);
  aza_snap_drop(items);
  stream_shelf_close(shelf);
  // A newer one is before it.
  make(d, "New", 0, NULL);
  SHELF(d, STREAM_PLAYLISTS, "New|Later");
  // Found by any part of its name.
  StreamSearch *search = stream_search_open(d->core);
  const StreamResults *r = results_of(d, search, "ate", STREAM_FIND_PLAYLISTS, false);
  CHECK(r->items.count && strcmp(r->items.items[0].title, "Later") == 0);
  aza_snap_drop(r);
  stream_search_close(search);
  stream_delete_playlist(d->core, list);
  SHELF(d, STREAM_PLAYLISTS, "New");
  SONGS(d, stream_songs_of(list), "");
  CHECK(no_page_of(d, list));
  // And back, one step after another.
  static const struct { const char *said; const char *songs; } BACK[] = {
      {"“Later” is back", "Kettle|Sunrise|Tunnel|Dew"}, {"Named “Late” again", "Kettle|Sunrise|Tunnel|Dew"}, {"Moved back", "Sunrise|Tunnel|Dew|Kettle"},
      {"2 songs taken out again", "Sunrise|Tunnel"},     {"1 song is back", "Tunnel|Sunrise|Tunnel"},
  };
  for (size_t i = 0; i < sizeof BACK / sizeof *BACK; i++) {
    Got back = GOT(d, stream_undo(d->core, got_it, &got));
    CHECK_STR(aza_str(back.text), BACK[i].said);
    SONGS(d, stream_songs_of(list), BACK[i].songs);
  }
  SHELF(d, STREAM_PLAYLISTS, "New|Late");
  Got nothing = GOT(d, stream_undo(d->core, got_it, &got));
  CHECK_STR(aza_str(nothing.message), "Nothing to undo");
  device_free(d);
}

typedef struct {
  Device *other;
  StreamSongs *here;
  StreamSongs *there;
} Both;

static bool both_have_every_song(Device *d, void *context) {
  Both *both = context;
  AzaBuf x = {0};
  AzaBuf y = {0};
  pump(both->other);
  read_songs(d, both->here, &x);
  read_songs(d, both->there, &y);
  bool same = aza_same(aza_all(&x), aza_all(&y)) && (aza_same(aza_all(&x), AZA_STR("Dew|Kettle")) || aza_same(aza_all(&x), AZA_STR("Kettle|Dew")));
  aza_free(&x);
  aza_free(&y);
  return same;
}

static void a_playlist_is_on_your_other_devices_and_both_ones_edits_stay(void) {
  FakeNode *node = fake_node_new((uint64_t)aza_now_ms(), 1 << 23);
  Device *a = device_mac();
  Device *b = device_mac();
  device_join(a, node, 1);
  StreamId list = make(a, "Both", 0, "Tunnel");
  device_join(b, node, 2);
  SONGS(b, stream_songs_of(list), "Tunnel");
  // Neither hears of the other.
  device_leave_account(a);
  device_leave_account(b);
  FINE(a, stream_add_songs(a->core, list, these(a, "Dew"), got_it, &got));
  FINE(b, stream_add_songs(b->core, list, these(b, "Kettle"), got_it, &got));
  stream_rename_playlist(b->core, list, "Later");
  take_out(b, list, 0);
  SONGS(b, stream_songs_of(list), "Kettle");
  device_join(a, node, 1);
  device_join(b, node, 2);
  Both both = {.other = b, .here = stream_songs_open(a->core, stream_songs_of(list), (StreamOrder){0}), .there = stream_songs_open(b->core, stream_songs_of(list), (StreamOrder){0})};
  until(a, 16, "both to have every song", both_have_every_song, &both);
  stream_songs_close(both.here);
  stream_songs_close(both.there);
  SHELF(a, STREAM_PLAYLISTS, "Later");
  stream_delete_playlist(a->core, list);
  SHELF(b, STREAM_PLAYLISTS, "");
  device_free(a);
  device_free(b);
  fake_node_free(node);
}

// Spotify has Tunnel and Dew, and SoundCloud has Tunnel twice (the real one and a remix), as uploads titled the way
// people title them.
static World *two_services(void) {
  World *w = world_new();
  world_song(w, "tunnel", "Tunnel", "Neon Coast", 6000, "USNC10000002");
  world_song(w, "dew", "Dew", "Ada Field", 6000, "USAF10000002");
  world_upload(w, 11, "Neon Coast - Tunnel (Remix)", "dj someone", 6000, NULL, false, "");
  world_upload(w, 12, "Neon Coast - Tunnel", "neoncoast", 6100, NULL, false, "");
  return w;
}

static void there_is(World *w, bool spotify, const char *want) {
  char *text = world_list_text(w, spotify, 0);
  CHECK_STR(aza_str(text), want);
  free(text);
}

static void a_playlist_is_kept_on_spotify_and_soundcloud(void) {
  World *w = two_services();
  Device *mac = device_online(w);
  FINE(mac, stream_soundcloud_sign_in(mac->core, SOUNDCLOUD_TOKEN, got_it, &got));
  const StreamAccount *account = stream_account(mac->core);
  CHECK_STR(aza_str(account->soundcloud_user), "aiden-sc");
  aza_snap_drop(account);

  StreamId list = make(mac, "Drive", 1 << STREAM_SPOTIFY | 1 << STREAM_SOUNDCLOUD, "Tunnel|Sunrise");
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  // Each service has the songs it has, found by title, artist and length, and not the remix.
  there_is(w, true, "Drive: spotify:track:tunnel");
  there_is(w, false, "Drive: 12");
  StreamCopy copy = copy_on(mac, list, STREAM_SPOTIFY, true);
  CHECK(copy.on && copy.found == 1 && copy.total == 2);
  CHECK_STR(aza_str(copy.problem), "");
  // The copies don't show again in Library.
  SHELF(mac, STREAM_PLAYLISTS, "Drive");

  // Added on Spotify: it comes here, and goes on to SoundCloud (which doesn't have it).
  pthread_mutex_lock(&w->lock);
  AZA_PUSH(&w->spotify_lists.items[0].songs, AZA_STR("spotify:track:dew"));
  pthread_mutex_unlock(&w->lock);
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  SONGS(mac, stream_songs_of(list), "Tunnel|Sunrise|Dew");
  // Each song plays from its best copy: your FLAC of Tunnel, but Spotify's Ogg 320 of Dew over your MP3.
  CHECK_INT(row_track(mac, stream_songs_of(list), 0).source, STREAM_LOCAL);
  CHECK_INT(row_track(mac, stream_songs_of(list), 2).source, STREAM_SPOTIFY);

  // Taken out here: gone from both.
  take_out(mac, list, 0);
  SONGS(mac, stream_songs_of(list), "Sunrise|Dew");
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  there_is(w, true, "Drive: spotify:track:dew");
  there_is(w, false, "Drive:");
  device_free(mac);
}

static bool says_deleted(const StreamPage *page) {
  return page->copy_count && page->copies[0].problem && strstr(page->copies[0].problem, "deleted");
}

static void a_copy_deleted_on_spotify_stops_being_kept(void) {
  World *w = two_services();
  Device *mac = device_online(w);
  StreamId list = make(mac, "Gone", 1 << STREAM_SPOTIFY, "Tunnel");
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  pthread_mutex_lock(&w->lock);
  w->spotify_lists.count = 0;
  pthread_mutex_unlock(&w->lock);
  FINE(mac, stream_refresh_library(mac->core, true, got_it, &got));
  CHECK(wait_page(mac, list, says_deleted));
  StreamCopy copy = copy_on(mac, list, STREAM_SPOTIFY, false);
  CHECK(!copy.on && !copy.id);
  SONGS(mac, stream_songs_of(list), "Tunnel");
  device_free(mac);
}

static void a_playlist_comes_in_from_its_link(void) {
  World *w = two_services();
  world_list(w, true, "37i9dQ", "Their Mix", "spotify:track:tunnel spotify:track:dew");
  world_list(w, false, "77", "Uploads I like", "12");
  Device *mac = device_online(w);
  Got list = GOT(mac, stream_import_link(mac->core, "https://open.spotify.com/playlist/37i9dQ?si=abc", 0, got_it, &got));
  CHECK_STR(aza_str(list.title), "Their Mix");
  CHECK(aza_starts(stream_str(list.item), AZA_STR("stream:playlist:")));
  SONGS(mac, stream_songs_of(list.item), "Tunnel|Dew");
  // Tunnel is one of your files, in FLAC: it plays from there. Dew sounds better on Spotify than your MP3.
  CHECK_INT(row_track(mac, stream_songs_of(list.item), 0).source, STREAM_LOCAL);
  CHECK_INT(row_track(mac, stream_songs_of(list.item), 1).source, STREAM_SPOTIFY);
  Got cloud = GOT(mac, stream_import_link(mac->core, "https://soundcloud.com/someone/sets/77", 0, got_it, &got));
  CHECK_STR(aza_str(cloud.title), "Uploads I like");
  SONGS(mac, stream_songs_of(cloud.item), "Neon Coast - Tunnel");
  Got bad = GOT(mac, stream_import_link(mac->core, "https://example.com/whatever", 0, got_it, &got));
  CHECK(bad.error == STREAM_FAILED && strstr(bad.message, "Spotify or SoundCloud"));
  device_free(mac);
}

#define PLAYLISTS_TESTS                                                                                                                      \
  TEST(a_playlist_is_made_and_edited), TEST(a_playlist_is_on_your_other_devices_and_both_ones_edits_stay),                                   \
      TEST(a_playlist_is_kept_on_spotify_and_soundcloud), TEST(a_copy_deleted_on_spotify_stops_being_kept), TEST(a_playlist_comes_in_from_its_link)
