// What the services say, brought into the library: your saved albums, artists, playlists and podcasts, and the pages
// you open. Screens show what's in the library and see it change.
#include "core.h"

#include <stdio.h>
#include <stdlib.h>

enum { FRESH_MS = 600 * 1000 };  // coming back to the app asks the services again after this

static AzaStr str_at(const AzaJson *value, const char *path) {
  return aza_json_str(aza_json_path(value, path));
}

static StreamId id_at(const AzaJson *value, const char *path) {
  return stream_id_str(str_at(value, path));
}

// "abc" of `spotify:album:abc`.
static const char *bare(StreamId id) {
  const char *text = stream_text(id);
  const char *colon = strrchr(text, ':');
  return colon ? colon + 1 : text;
}

static const char *path_of(AzaArena *arena, const char *format, StreamId id) {
  AzaStr rest = aza_str(format);
  AzaStr before = aza_split(&rest, AZA_STR("%"));
  return aza_put_format(arena, "%.*s%s%.*s", AZA_ARG(before), bare(id), AZA_ARG(rest)).at;
}

// ---- words ----------------------------------------------------------------------------------------

void stream_add_thousands(AzaBuf *buf, uint64_t n) {
  char digits[24];
  int length = snprintf(digits, sizeof digits, "%llu", n);
  for (int i = 0; i < length; i++) {
    if (i && (length - i) % 3 == 0) aza_add_byte(buf, ',');
    aza_add_byte(buf, (uint8_t)digits[i]);
  }
}

const char *stream_plain(AzaArena *arena, const char *s) {
  static const struct { AzaStr what; AzaStr with; } ENTITIES[] = {
      {{"&#x27;", 6}, {"'", 1}}, {{"&#39;", 5}, {"'", 1}}, {{"&quot;", 6}, {"\"", 1}}, {{"&lt;", 4}, {"<", 1}}, {{"&gt;", 4}, {">", 1}}, {{"&amp;", 5}, {"&", 1}},
  };
  AzaBuf kept = {0};
  bool inside = false;
  for (; *s; s++) {
    bool ends = *s == '>' && inside;
    if (*s == '<') inside = true;
    else if (ends) inside = false;
    else if (!inside) aza_add_byte(&kept, (uint8_t)*s);
  }
  AzaStr out = aza_put_str(arena, aza_all(&kept));
  aza_free(&kept);
  for (size_t i = 0; i < sizeof ENTITIES / sizeof *ENTITIES; i++) out = stream_replace(arena, out, ENTITIES[i].what, ENTITIES[i].with);
  return out.at;
}

// ---- your library on the services -----------------------------------------------------------------

static bool spotify_list(AzaArena *arena, const AzaJson *p, StreamListRow *list) {
  if (!stream_web_playlist(arena, p, &list->item)) return false;
  AzaStr owner = str_at(p, "owner.display_name");
  AzaStr description = str_at(p, "description");
  list->item.subtitle = owner.at ? owner.at : "";
  list->description = description.length ? stream_plain(arena, description.at) : NULL;
  list->snapshot = str_at(p, "snapshot_id").at;
  list->made_for_you = aza_same(str_at(p, "owner.id"), AZA_STR("spotify"));
  return true;
}

// One of several lists asked for at the same time, each with memory of its own.
typedef struct {
  StreamWeb *web;
  AzaCancel *cancel;
  const char *path;
  size_t most;
  AzaArena arena;
  StreamJsonList items;
  bool good;
  AzaError error;
} Asked;

static void ask_all(void *context) {
  Asked *its = context;
  its->good = stream_web_upto(its->web, &its->arena, its->path, its->most, &its->items, its->cancel, &its->error);
}

// The songs an album came with, of which it said there are no more.
static void take_album_songs(StreamCore *core, AzaArena *arena, const AzaJson *album) {
  const AzaJson *songs = aza_json_path(album, "tracks.items");
  StreamId id = id_at(album, "uri");
  if (!id || !aza_json_is(songs, AZA_LISTED) || !songs->count || !aza_json_is_null(aza_json_path(album, "tracks.next"))) return;
  if (stream_library_is_whole(core->lib, id)) return;
  StreamStreamed *rows = AZA_PUTS(arena, StreamStreamed, songs->count);
  size_t count = 0;
  AZA_EACH(song, songs) count += stream_web_track(arena, song, album, &rows[count]);
  AzaStr label = str_at(album, "label");
  stream_library_streamed(core->lib, rows, count);
  stream_library_whole(core->lib, id, label.at ? label.at : "");
}

static void take_albums(StreamCore *core, Asked *asked) {
  StreamAlbumRows rows = {0};
  for (size_t i = 0; i < asked->items.count; i++) {
    const AzaJson *album = aza_json_get(asked->items.items[i], "album");
    StreamAlbumRow row = {.artist = id_at(album, "artists.0.uri"), .year = stream_web_year(album)};
    if (stream_web_album(&asked->arena, album, &row.item)) AZA_PUSH(&rows, row);
  }
  stream_library_save_albums(core->lib, &rows);
  free(rows.items);
  // Each comes with its songs, up to 50: then its page is here before anyone opens it.
  for (size_t i = 0; i < asked->items.count; i++) take_album_songs(core, &asked->arena, aza_json_get(asked->items.items[i], "album"));
}

static void take_artists(StreamCore *core, Asked *asked) {
  StreamItemList rows = {0};
  for (size_t i = 0; i < asked->items.count; i++) {
    StreamItem item;
    if (stream_web_artist(&asked->arena, asked->items.items[i], &item)) AZA_PUSH(&rows, item);
  }
  stream_library_save_artists(core->lib, &rows);
  free(rows.items);
}

static void take_playlists(StreamCore *core, Asked *asked) {
  StreamListRows rows = {0};
  for (size_t i = 0; i < asked->items.count; i++) {
    StreamListRow row;
    if (spotify_list(&asked->arena, asked->items.items[i], &row)) AZA_PUSH(&rows, row);
  }
  stream_library_save_lists(core->lib, "spotify:", &rows);
  free(rows.items);
}

static void take_shows(StreamCore *core, Asked *asked) {
  StreamShowRows rows = {0};
  for (size_t i = 0; i < asked->items.count; i++) {
    const AzaJson *show = aza_json_get(asked->items.items[i], "show");
    StreamShowRow row = {.description = str_at(show, "description").at};
    if (stream_web_show(&asked->arena, show, &row.item)) AZA_PUSH(&rows, row);
  }
  stream_library_save_shows(core->lib, &rows);
  free(rows.items);
}

// ---- photos ---------------------------------------------------------------------------------------

typedef struct {
  StreamId id;
  const char *name;
  const char *art;  // or NULL
  bool asked;
} Photo;

typedef struct {
  StreamCore *core;
  StreamWeb *web;
  AzaCancel *cancel;
  AzaArena arena;
  AZA_LIST(Photo) all;
  _Atomic size_t next;
} Photos;

typedef struct {
  Photos *photos;
  AzaArena arena;
} Photographer;

static bool read_without_photo(AzaDb *db, void *context) {
  Photos *its = context;
  AzaQuery *query = aza_query(db, "SELECT id, name FROM artists WHERE source = 0 AND photo = 0 LIMIT 256", "");
  while (aza_next(query)) AZA_PUSH(&its->all, ((Photo){.id = stream_id_str(aza_col_str(query, 0)), .name = aza_put_text(&its->arena, aza_col_str(query, 1))}));
  return aza_db_good(db);
}

static bool write_photos(AzaDb *db, void *context) {
  const Photos *its = context;
  for (size_t i = 0; i < its->all.count; i++) {
    const Photo *photo = &its->all.items[i];
    if (photo->asked) SQL_RUN(db, "UPDATE artists SET photo = 1, art = coalesce(?2, art) WHERE id = ?1", v_id(photo->id), v_text(photo->art));
  }
  return aza_db_good(db);
}

static void ask_photos(void *context) {
  Photographer *its = context;
  Photos *photos = its->photos;
  for (size_t i; (i = atomic_fetch_add(&photos->next, 1)) < photos->all.count && !aza_cancelled(photos->cancel);) {
    Photo *photo = &photos->all.items[i];
    AzaBuf path = {0};
    aza_add_text(&path, "/search?");
    aza_add_pair(&path, "q", aza_put_format(&its->arena, "artist:\"%s\"", photo->name));
    aza_add_text(&path, "&type=artist&limit=5");
    const AzaJson *found = aza_json_path(stream_web_get(photos->web, &its->arena, path.at, photos->cancel, NULL), "artists.items");
    aza_free(&path);
    if (!aza_json_is(found, AZA_LISTED)) continue;
    photo->asked = true;
    AZA_EACH(artist, found) {
      if (!stream_same_ascii(str_at(artist, "name"), aza_str(photo->name))) continue;
      photo->art = stream_web_image(&its->arena, artist);
      break;
    }
  }
}

// Your files' artists get their photo from Spotify when it has one of exactly that name.
static void fetch_photos(StreamCore *core, StreamWeb *web, AzaCancel *cancel) {
  Photos photos = {.core = core, .web = web, .cancel = cancel};
  stream_library_read(core->lib, read_without_photo, &photos);
  if (photos.all.count) {
    Photographer four[4] = {{.photos = &photos}, {.photos = &photos}, {.photos = &photos}, {.photos = &photos}};
    aza_together(core->pool, (AzaWork[]){ask_photos, ask_photos, ask_photos, ask_photos}, (void *[]){&four[0], &four[1], &four[2], &four[3]}, 4);
    stream_library_write(core->lib, write_photos, &photos);
    for (int i = 0; i < 4; i++) aza_arena_free(&four[i].arena);
  }
  free(photos.all.items);
  aza_arena_free(&photos.arena);
}

static bool fetch_spotify(StreamCore *core, AzaCancel *cancel, AzaError *error) {
  StreamWeb *web = stream_web_needed(core, error);
  if (!web) return false;
  Asked all[4] = {
      {.path = "/me/albums?limit=50", .most = 5000},
      {.path = "/me/following?type=artist&limit=50", .most = 5000},
      {.path = "/me/playlists?limit=50", .most = 2000},
      {.path = "/me/shows?limit=50", .most = 2000},
  };
  void *contexts[4];
  for (int i = 0; i < 4; i++) {
    all[i].web = web;
    all[i].cancel = cancel;
    contexts[i] = &all[i];
  }
  aza_together(core->pool, (AzaWork[]){ask_all, ask_all, ask_all, ask_all}, contexts, 4);
  // What couldn't be read stays as it was.
  if (all[3].good) take_shows(core, &all[3]);
  if (all[0].good) take_albums(core, &all[0]);
  if (all[1].good) take_artists(core, &all[1]);
  if (all[2].good) take_playlists(core, &all[2]);
  bool any = all[0].good || all[1].good || all[2].good || all[3].good;
  if (!any) aza_failed_with(error, all[0].error);
  for (int i = 0; i < 4; i++) aza_arena_free(&all[i].arena);
  if (any) fetch_photos(core, web, cancel);
  stream_web_drop(web);
  return any;
}

static StreamListRow cloud_list(const StreamItem *item, const AzaJson *v) {
  AzaStr description = str_at(v, "description");
  AzaStr changed = str_at(v, "last_modified");
  return (StreamListRow){.item = *item, .description = description.length ? description.at : NULL, .snapshot = changed.length ? changed.at : NULL};
}

// Your playlists on SoundCloud, into the library.
bool stream_fetch_cloud_library(StreamCore *core, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  const AzaJson *me = stream_cloud_get(core->cloud, &arena, "/me", cancel, error);
  int64_t user = aza_json_int(aza_json_get(me, "id"), 0);
  bool good = me && (user > 0 || aza_fail(error, AZA_FAILED, "SoundCloud didn't say who you are"));
  StreamJsonList items = {0};
  if (good && stream_cloud_upto(core->cloud, &arena, aza_put_format(&arena, "/users/%lld/playlists_without_albums?limit=200", (long long)user).at, 1000, &items, cancel, NULL)) {
    StreamListRows rows = {0};
    for (size_t i = 0; i < items.count; i++) {
      StreamItem item;
      if (stream_cloud_playlist(&arena, items.items[i], &item)) AZA_PUSH(&rows, cloud_list(&item, items.items[i]));
    }
    stream_library_save_lists(core->lib, "soundcloud:", &rows);
    free(rows.items);
  }
  aza_arena_free(&arena);
  return good;
}

// ---- before they're opened ------------------------------------------------------------------------

// What's likeliest to be opened first.
static bool read_ahead(AzaDb *db, void *context) {
  StreamIds *ids = context;
  AzaQuery *query = aza_query(db,
                              "SELECT item ->> 'id' FROM pins WHERE item ->> 'id' LIKE 'spotify:%'\n"
                              "                UNION ALL SELECT id FROM (SELECT id FROM recents WHERE id LIKE 'spotify:%' ORDER BY at DESC)\n"
                              "                UNION ALL SELECT id FROM (SELECT id FROM lists WHERE id LIKE 'spotify:%' ORDER BY position)\n"
                              "                UNION ALL SELECT id FROM (SELECT id FROM albums WHERE saved = 1 AND source = 1 AND whole IS NULL ORDER BY added DESC)\n"
                              "                UNION ALL SELECT id FROM shows WHERE saved = 1\n"
                              "                UNION ALL SELECT id FROM (SELECT id FROM artists WHERE saved = 1 AND source = 1 ORDER BY k_name)",
                              "");
  while (aza_next(query)) {
    StreamId id = stream_id_str(aza_col_str(query, 0));
    size_t i = 0;
    while (i < ids->count && ids->items[i] != id) i++;
    if (id && i == ids->count && stream_kind_of(id) != STREAM_TRACK) AZA_PUSH(ids, id);
  }
  return aza_db_good(db);
}

static bool read_shown(AzaDb *db, void *context) {
  struct {
    StreamCore *core;
    StreamId id;
    bool shown;
  } *its = context;
  AzaArena *arena;
  const StreamPage *page = stream_read_page(db, its->core->lib, its->id, stream_off(its->core), &arena, NULL);
  its->shown = page != NULL;
  aza_snap_drop(page);
  return aza_db_good(db);
}

static bool is_here(StreamCore *core, StreamId id) {
  StreamKind kind = stream_kind_of(id);
  if (stream_library_is_whole(core->lib, id)) return true;
  if (kind == STREAM_ALBUM || kind == STREAM_PLAYLIST) return false;
  struct {
    StreamCore *core;
    StreamId id;
    bool shown;
  } its = {.core = core, .id = id};
  stream_library_read(core->lib, read_shown, &its);
  return its.shown;
}

static bool fetch(StreamCore *core, StreamId id, bool again, AzaCancel *cancel, AzaError *error);

// One of the pages nobody asked for yet, unless there's no going on. Slowly enough that what's asked for on screen goes first.
static bool fetch_one_ahead(StreamCore *core, StreamId id, bool again, AzaCancel *cancel) {
  StreamWeb *web = stream_web_held(core);
  if (web) stream_web_drop(web);
  if (!web || atomic_load(&core->metered) || aza_cancelled(cancel)) return false;
  AzaError why = {0};
  bool good = fetch(core, id, again, cancel, &why);
  // A service that has had enough says so to everything: the rest waits for the next time.
  if (!good && (why.problem == AZA_NO_NETWORK || strstr(why.message, "rate limiting"))) return false;
  // An artist's page asks for all their releases, ten at a time.
  aza_sleep(cancel, stream_kind_of(id) == STREAM_ARTIST && !again ? 4096 : 1024);
  return true;
}

// Has the artists you follow brought anything out? Asked once a day. Then fetches the pages in the library that were
// never here, one after another: opened, each is there, with a network or without.
static bool fetch_ahead(StreamAsk *ask, AzaError *error) {
  (void)error;
  enum { NEWS_S = 1 << 16 };
  StreamCore *core = ask->core;
  StreamIds artists = {0};
  StreamIds pages = {0};
  stream_library_old_artists(core->lib, stream_now() - NEWS_S, &artists);
  bool on = true;
  for (size_t i = 0; on && i < artists.count; i++) {
    on = fetch_one_ahead(core, artists.items[i], is_here(core, artists.items[i]), ask->cancel);
    AzaBuf asked = {0};
    aza_add_format(&asked, "news:%s", stream_text(artists.items[i]));
    if (on) stream_library_miss(core->lib, asked.at);  // also one that has gone
    aza_free(&asked);
  }
  // What's new stands on the wall: it opens at once too.
  const StreamHome *home = on ? stream_home_held(core) : NULL;
  for (uint32_t i = 0; home && i < home->fresh.count; i++) AZA_PUSH(&pages, home->fresh.items[i].id);
  aza_snap_drop(home);
  if (on) stream_library_read(core->lib, read_ahead, &pages);
  for (size_t i = 0; on && i < pages.count; i++) on = is_here(core, pages.items[i]) || fetch_one_ahead(core, pages.items[i], false, ask->cancel);
  free(artists.items);
  free(pages.items);
  atomic_store(&core->ahead, false);
  return true;
}

static void start_ahead(StreamCore *core) {
  stream_lyrics_ahead(core);
  stream_covers_ahead(core);
  if (atomic_load(&core->metered) || atomic_exchange(&core->ahead, true)) return;
  stream_go(core, fetch_ahead);
}

bool stream_fetch_library(StreamCore *core, bool force, AzaCancel *cancel, AzaError *error) {
  // Coming back to the app is also when a dropped connection is made again.
  stream_reconnect(core);
  stream_downloads_go_on(core);
  uint64_t now = aza_ticks_ms();
  uint64_t last = atomic_load(&core->refreshed);
  if (!force && last && now - last < FRESH_MS) return true;
  if (!atomic_compare_exchange_strong(&core->refreshed, &last, now) && !force) return true;
  if (stream_cloud_signed_in(core->cloud) && stream_is_on(core, STREAM_SOUNDCLOUD) && !stream_fetch_cloud_library(core, cancel, NULL)) {
    aza_log("SoundCloud's library couldn't be read");
  }
  AzaError why = {0};
  bool good = !stream_is_on(core, STREAM_SPOTIFY) || fetch_spotify(core, cancel, &why);
  // Without a sign-in there's nothing to ask: only who asked for it hears of that.
  good = good || (!force && stream_is_signed_out(&why)) || aza_failed_with(error, why);
  stream_sync_playlists(core, cancel);
  start_ahead(core);
  return good;
}

// ---- a page ---------------------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  StreamId id;
  AzaArena *arena;
  AzaCancel *cancel;
  AzaError *error;
  bool again;  // only for what's new
} Fetch;

// The songs of a list from the Web API, into the library.
static size_t take_songs(Fetch *f, const AzaJson *const *songs, size_t count, const AzaJson *album, StreamStreamed **rows) {
  StreamStreamed *all = AZA_PUTS(f->arena, StreamStreamed, count + 1);
  size_t kept = 0;
  for (size_t i = 0; i < count; i++) kept += stream_web_track(f->arena, songs[i], album, &all[kept]);
  stream_library_streamed(f->core->lib, all, kept);
  *rows = all;
  return kept;
}

static bool fetch_album(Fetch *f) {
  StreamWeb *web = stream_web_needed(f->core, f->error);
  if (!web) return false;
  const AzaJson *v = stream_web_get(web, f->arena, path_of(f->arena, "/albums/%", f->id), f->cancel, f->error);
  StreamAlbumRow album = {0};
  bool good = v && (stream_web_album(f->arena, v, &album.item) || stream_fail_not_found(f->error));
  AZA_LIST(const AzaJson *) songs = {0};
  if (good) {
    AZA_EACH(song, aza_json_path(v, "tracks.items")) AZA_PUSH(&songs, song);
    AzaStr next = str_at(v, "tracks.next");
    StreamJsonList more = {0};
    if (next.at) good = stream_web_upto(web, f->arena, next.at, 500, &more, f->cancel, f->error);
    for (size_t i = 0; i < more.count; i++) AZA_PUSH(&songs, more.items[i]);
  }
  if (good) {
    StreamStreamed *rows;
    AzaStr label = str_at(v, "label");
    take_songs(f, songs.items, songs.count, v, &rows);
    album.artist = id_at(v, "artists.0.uri");
    album.year = stream_web_year(v);
    stream_library_put_album(f->core->lib, &album, STREAM_AS_IT_WAS);
    stream_library_whole(f->core->lib, f->id, label.at ? label.at : "");
  }
  free(songs.items);
  stream_web_drop(web);
  return good;
}

// `spotify:local:<artist>:<album>:<title>:<seconds>`, a file in a Spotify playlist: yours, if it's here.
static StreamId file_named(Fetch *f, AzaStr rest) {
  AzaStr parts[3] = {0};
  for (int i = 0; i < 3; i++) {
    AzaStr part = aza_split(&rest, AZA_STR(":"));
    if (!part.at) return 0;
    AzaBuf plain = {0};
    aza_from_url(&plain, stream_replace(f->arena, part, AZA_STR("+"), AZA_STR(" ")));
    parts[i] = aza_put_str(f->arena, aza_all(&plain));
    aza_free(&plain);
  }
  return stream_library_file_like(f->core->lib, parts[0], parts[1], parts[2]);
}

static bool playlist_from_web(Fetch *f, StreamListRow *list, StreamJsonList *items) {
  StreamWeb *web = stream_web_needed(f->core, f->error);
  if (!web) return false;
  const AzaJson *v = stream_web_get(web, f->arena, path_of(f->arena, "/playlists/%?fields=uri%2Cname%2Cdescription%2Cimages%2Cowner%2Csnapshot_id", f->id), f->cancel, f->error);
  bool good = v && (spotify_list(f->arena, v, list) || stream_fail_not_found(f->error));
  good = good && stream_web_upto(web, f->arena, path_of(f->arena, "/playlists/%/items?limit=100", f->id), 10000, items, f->cancel, f->error);
  stream_web_drop(web);
  return good;
}

static StreamIds ids_of(const StreamStreamed *rows, size_t count) {
  StreamIds ids = {0};
  for (size_t i = 0; i < count; i++) AZA_PUSH(&ids, rows[i].id);
  return ids;
}

// Those Spotify made are closed to apps like yours: they come over the session.
static bool playlist_from_session(Fetch *f) {
  StreamSession *session = stream_session_held(f->core);
  if (!session) return false;
  const char *name = "";
  StreamStreamedList songs = {0};
  bool good = session->playlist(session, f->arena, f->id, &name, &songs, f->cancel, NULL);
  session->drop(session);
  if (!good) return false;
  stream_library_streamed(f->core->lib, songs.items, songs.count);
  StreamListRow list = {.made_for_you = true};
  if (!stream_library_item(f->core->lib, f->arena, f->id, &list.item)) {
    list.item = (StreamItem){
        .id = f->id, .kind = STREAM_PLAYLIST, .source = STREAM_SPOTIFY, .title = name, .subtitle = "Spotify", .art = songs.count ? songs.items[0].art : NULL};
  }
  StreamIds ids = ids_of(songs.items, songs.count);
  stream_library_set_list_songs(f->core->lib, &list, ids.items, ids.count);
  free(ids.items);
  return true;
}

static bool fetch_playlist(Fetch *f) {
  StreamListRow list = {0};
  StreamJsonList items = {0};
  if (!playlist_from_web(f, &list, &items)) {
    if (!playlist_from_session(f)) return false;
    *f->error = (AzaError){0};
    return true;
  }
  StreamStreamed *rows = AZA_PUTS(f->arena, StreamStreamed, items.count + 1);
  size_t count = 0;
  StreamIds ids = {0};
  AzaStr local = AZA_STR("spotify:local:");
  for (size_t i = 0; i < items.count; i++) {
    const AzaJson *song = aza_json_get(items.items[i], "item");
    if (!aza_json_is(song, AZA_OBJECT)) song = aza_json_get(items.items[i], "track");
    AzaStr uri = str_at(song, "uri");
    StreamId id = 0;
    if (aza_starts(uri, local)) id = file_named(f, aza_from(uri, local.length));
    else if (stream_web_track(f->arena, song, NULL, &rows[count])) id = rows[count++].id;
    if (id) AZA_PUSH(&ids, id);
  }
  stream_library_streamed(f->core->lib, rows, count);
  stream_library_set_list_songs(f->core->lib, &list, ids.items, ids.count);
  free(ids.items);
  return true;
}

// The session, waiting a little for one still connecting: a link can open a page before it's up.
static StreamSession *session_for_page(Fetch *f) {
  StreamCore *core = f->core;
  StreamSession *session = stream_session_held(core);
  for (int i = 0; i < 64 && !session && stream_is_on(core, STREAM_SPOTIFY) && stream_is_reconnecting(core); i++) {
    if (!aza_sleep(f->cancel, 128)) break;
    session = stream_session_held(core);
  }
  return session ? session : stream_session_held(core);
}

typedef struct {
  Fetch *f;
  StreamWeb *web;  // or NULL
  AzaArena arena;
  StreamReleaseList releases;
  bool good;
} AllReleases;

static void ask_releases(void *context) {
  AllReleases *its = context;
  StreamJsonList items = {0};
  // At most ten a page, for apps like yours.
  static const char *const ALL[] = {"/artists/%/albums?include_groups=album%2Csingle%2Ccompilation&limit=10&market=from_token"};
  // Only for what's new, the first page of each kind: they come newest first.
  static const char *const NEW[] = {"/artists/%/albums?include_groups=album&limit=10&market=from_token", "/artists/%/albums?include_groups=single&limit=10&market=from_token"};
  bool again = its->f->again;
  its->good = its->web;
  for (int i = 0; its->good && i < (again ? 2 : 1); i++)
    its->good = stream_web_upto(its->web, &its->arena, path_of(&its->arena, again ? NEW[i] : ALL[i], its->f->id), again ? 10 : 1000, &items, its->f->cancel, NULL);
  for (size_t i = 0; its->good && i < items.count; i++) {
    StreamRelease release;
    if (stream_web_release(&its->arena, items.items[i], &release)) AZA_PUSH(&its->releases, release);
  }
}

typedef struct {
  StreamRelease release;
  size_t order;
} Dated;

static int newest_first(const void *a, const void *b) {
  const Dated *x = a;
  const Dated *y = b;
  int order = strcmp(y->release.date, x->release.date);
  if (order) return order;
  return x->order < y->order ? -1 : 1;
}

// Every release, newest first, by the kind the overview gives it (it knows EPs), without the copies Spotify has of
// the same one.
static StreamReleaseList merge(AzaArena *arena, const StreamReleaseList *overview, const StreamReleaseList *all) {
  AZA_LIST(Dated) dated = {0};
  for (size_t i = 0; i < all->count; i++) {
    StreamRelease release = all->items[i];
    for (size_t k = 0; k < overview->count; k++) {
      if (overview->items[k].item.id != release.item.id || overview->items[k].kind == release.kind) continue;
      release.kind = overview->items[k].kind;
      release.item.subtitle = stream_release_subtitle(arena, release.date, release.kind);
    }
    AZA_PUSH(&dated, ((Dated){.release = release, .order = dated.count}));
  }
  for (size_t i = 0; i < overview->count; i++) {
    size_t k = 0;
    while (k < all->count && all->items[k].item.id != overview->items[i].item.id) k++;
    if (k == all->count) AZA_PUSH(&dated, ((Dated){.release = overview->items[i], .order = dated.count}));
  }
  if (dated.count) qsort(dated.items, dated.count, sizeof *dated.items, newest_first);
  StreamReleaseList out = {0};
  StreamTexts titles = {0};
  for (size_t i = 0; i < dated.count; i++) {
    const StreamRelease *release = &dated.items[i].release;
    AzaStr title = stream_lowered(arena, aza_str(release->item.title));
    size_t k = 0;
    while (k < out.count && !(out.items[k].kind == release->kind && aza_same(titles.items[k], title))) k++;
    if (k < out.count) continue;
    AZA_PUSH(&out, *release);
    AZA_PUSH(&titles, title);
  }
  free(titles.items);
  free(dated.items);
  return out;
}

static void set_page(StreamCore *core, StreamId id, const StreamKeptPage *kept) {
  AzaBuf json = {0};
  stream_write_kept(&json, kept);
  stream_library_set_page(core->lib, id, aza_all(&json));
  aza_free(&json);
}

typedef struct {
  Fetch *f;
  StreamSession *session;
  StreamWeb *web;
  const AzaJson *answer;
} AskArtist;

static void ask_overview(void *context) {
  AskArtist *its = context;
  AzaBuf vars = {0};
  AzaJsonOut out = {.buf = &vars};
  aza_json_open(&out);
  aza_json_key(&out, "includePrerelease");
  aza_json_put_bool(&out, true);
  aza_json_key(&out, "locale");
  aza_json_put_text(&out, "");
  aza_json_key(&out, "uri");
  aza_json_put_str(&out, stream_str(its->f->id));
  aza_json_close(&out);
  its->answer = its->session->ask(its->session, its->f->arena, &stream_graph_artist, aza_all(&vars), its->f->cancel, its->f->error);
  aza_free(&vars);
}

static void ask_artist(void *context) {
  AskArtist *its = context;
  its->answer = stream_web_get(its->web, its->f->arena, path_of(its->f->arena, "/artists/%", its->f->id), its->f->cancel, its->f->error);
}

static bool artist_from_overview(Fetch *f, const AzaJson *answer, const AllReleases *all) {
  StreamOverview *overview = AZA_PUT(f->arena, StreamOverview);
  if (!stream_graph_overview(f->arena, answer, overview)) return stream_fail_not_found(f->error);
  if (overview->about.biography) {
    overview->about.biography = aza_put_text(f->arena, aza_trim(aza_str(stream_plain(f->arena, overview->about.biography))));
  }
  stream_library_put_artist(f->core->lib, &overview->item, STREAM_AS_IT_WAS);
  stream_library_streamed(f->core->lib, overview->songs.items, overview->songs.count);
  AzaBuf detail = {0};
  if (overview->about.monthly_listeners) {
    stream_add_thousands(&detail, overview->about.monthly_listeners);
    aza_add_text(&detail, " monthly listeners");
  }
  StreamKeptPage kept = {
      .songs = ids_of(overview->songs.items, overview->songs.count),
      .detail = aza_all(&detail).at,
      .releases = merge(f->arena, &overview->releases, &all->releases),
      .artist = &overview->about,
  };
  set_page(f->core, f->id, &kept);
  stream_free_kept(&kept);
  aza_free(&detail);
  return true;
}

static bool artist_from_web(Fetch *f, const AzaJson *answer, const AllReleases *all) {
  StreamItem item;
  if (!stream_web_artist(f->arena, answer, &item)) return stream_fail_not_found(f->error);
  stream_library_put_artist(f->core->lib, &item, STREAM_AS_IT_WAS);
  // The songs and the bio of last time are better than none.
  StreamKeptPage last;
  stream_read_kept(f->arena, aza_str(stream_library_page(f->core->lib, f->arena, f->id)), &last);
  StreamReleaseList before = last.releases;
  last.releases = merge(f->arena, &before, &all->releases);
  set_page(f->core, f->id, &last);
  free(before.items);
  stream_free_kept(&last);
  return true;
}

// From the Spotify apps' own query, which has the popular songs, the bio and the numbers; every release from the Web
// API, of which the query only gives some.
static bool fetch_artist(Fetch *f) {
  AskArtist ask = {.f = f, .web = stream_web_held(f->core), .session = session_for_page(f)};
  AllReleases all = {.f = f, .web = ask.web};
  bool good = ask.session || ask.web || stream_fail_signed_out(f->error);
  StreamKeptPage last = {0};
  if (f->again && ask.session) {
    // The query has the newest; what came before is known.
    if (stream_read_kept(&all.arena, aza_str(stream_library_page(f->core->lib, &all.arena, f->id)), &last)) all.releases = last.releases, last.releases = (typeof(last.releases)){0};
    stream_free_kept(&last);
    ask_overview(&ask);
    good = ask.answer && artist_from_overview(f, ask.answer, &all);
  } else if (good) {
    aza_together(f->core->pool, (AzaWork[]){ask_releases, ask.session ? ask_overview : ask_artist}, (void *[]){&all, &ask}, 2);
    good = ask.answer && (ask.session ? artist_from_overview(f, ask.answer, &all) : artist_from_web(f, ask.answer, &all));
  }
  if (ask.session) ask.session->drop(ask.session);
  if (ask.web) stream_web_drop(ask.web);
  free(all.releases.items);
  aza_arena_free(&all.arena);
  return good;
}

static void show_from_web(Fetch *f, StreamWeb *web, StreamEpisodeList *episodes) {
  const AzaJson *v = stream_web_get(web, f->arena, path_of(f->arena, "/shows/%", f->id), f->cancel, NULL);
  StreamShowRow show = {.description = str_at(v, "description").at};
  if (!v || !stream_web_show(f->arena, v, &show.item)) return;
  stream_library_put_show(f->core->lib, &show, STREAM_AS_IT_WAS);
  const AzaJson *list = aza_json_get(stream_web_get(web, f->arena, path_of(f->arena, "/shows/%/episodes?limit=50", f->id), f->cancel, NULL), "items");
  if (!aza_json_is(list, AZA_LISTED) || !list->count) return;
  episodes->items = AZA_PUTS(f->arena, StreamEpisodeRow, list->count);
  AZA_EACH(one, list) episodes->count += stream_web_episode(f->arena, one, &show.item, &episodes->items[episodes->count]);
}

static bool show_from_session(Fetch *f, StreamEpisodeList *episodes) {
  StreamSession *session = session_for_page(f);
  StreamShow show = {0};
  bool good = session && session->show(session, f->arena, f->id, &show, f->cancel, NULL);
  if (session) session->drop(session);
  if (!good) return false;
  stream_library_put_show(f->core->lib, &(StreamShowRow){.item = show.item, .description = show.description}, STREAM_AS_IT_WAS);
  *episodes = show.episodes;
  return true;
}

static bool fetch_show(Fetch *f) {
  StreamLibrary *lib = f->core->lib;
  StreamWeb *web = stream_web_held(f->core);
  StreamEpisodeList episodes = {0};
  bool signed_in = web != NULL;
  if (web) show_from_web(f, web, &episodes);
  if (web) stream_web_drop(web);
  if (!episodes.count) show_from_session(f, &episodes);
  StreamItem item;
  if (!stream_library_item(lib, f->arena, f->id, &item)) return signed_in ? stream_fail_not_found(f->error) : stream_fail_signed_out(f->error);
  if (!episodes.count && stream_library_page(lib, f->arena, f->id)) return aza_fail(f->error, AZA_FAILED, "Spotify can't be reached");
  StreamStreamed *rows = AZA_PUTS(f->arena, StreamStreamed, episodes.count + 1);
  StreamKeptPage kept = {.detail = "", .episodes = aza_put(f->arena, (episodes.count + 1) * sizeof *kept.episodes), .episode_count = episodes.count};
  for (size_t i = 0; i < episodes.count; i++) {
    const StreamEpisodeRow *episode = &episodes.items[i];
    uint32_t ms;
    bool played;
    rows[i] = episode->row;
    kept.episodes[i].released = episode->released ? episode->released : "";
    kept.episodes[i].description = episode->description ? episode->description : "";
    AZA_PUSH(&kept.songs, episode->row.id);
    // Spotify's place in an episode that wasn't started here.
    bool left = episode->has_left && (episode->left_ms || episode->played);
    if (left && !stream_library_episode(lib, episode->row.id, &ms, &played)) stream_library_set_episode(lib, episode->row.id, episode->left_ms, episode->played);
  }
  stream_library_streamed(lib, rows, episodes.count);
  set_page(f->core, f->id, &kept);
  stream_free_kept(&kept);
  return true;
}

typedef struct {
  Fetch *f;
  AzaArena arena;
  const char *path;
  StreamJsonList items;
  bool good;
  AzaError error;
} CloudSongs;

static void ask_cloud_songs(void *context) {
  CloudSongs *its = context;
  its->good = stream_cloud_upto(its->f->core->cloud, &its->arena, its->path, 200, &its->items, its->f->cancel, &its->error);
}

typedef struct {
  Fetch *f;
  const char *path;
  const AzaJson *answer;
} CloudUser;

static void ask_cloud_user(void *context) {
  CloudUser *its = context;
  its->answer = stream_cloud_get(its->f->core->cloud, its->f->arena, its->path, its->f->cancel, its->f->error);
}

// Who uploads to SoundCloud: their songs, newest first.
static bool fetch_uploader(Fetch *f, uint64_t n) {
  CloudUser user = {.f = f, .path = aza_put_format(f->arena, "/users/%llu", n).at};
  CloudSongs songs = {.f = f, .path = aza_put_format(f->arena, "/users/%llu/tracks?limit=50", n).at};
  aza_together(f->core->pool, (AzaWork[]){ask_cloud_songs, ask_cloud_user}, (void *[]){&songs, &user}, 2);
  StreamItem item;
  bool good = user.answer && (songs.good || aza_failed_with(f->error, songs.error)) && (stream_cloud_user(f->arena, user.answer, &item) || stream_fail_not_found(f->error));
  if (good) {
    StreamStreamed *rows = AZA_PUTS(f->arena, StreamStreamed, songs.items.count + 1);
    size_t count = 0;
    for (size_t i = 0; i < songs.items.count; i++) count += stream_cloud_track(f->arena, songs.items.items[i], &rows[count]);
    stream_library_put_artist(f->core->lib, &item, STREAM_AS_IT_WAS);
    stream_library_streamed(f->core->lib, rows, count);
    int64_t followers = aza_json_int(aza_json_get(user.answer, "followers_count"), 0);
    AzaStr description = str_at(user.answer, "description");
    AzaBuf detail = {0};
    stream_add_thousands(&detail, followers > 0 ? (uint64_t)followers : 0);
    aza_add_text(&detail, " followers on SoundCloud");
    StreamArtist about = {.biography = description.length ? description.at : NULL, .followers = followers > 0 ? (uint64_t)followers : 0};
    StreamKeptPage kept = {.songs = ids_of(rows, count), .detail = detail.at, .artist = &about};
    set_page(f->core, f->id, &kept);
    stream_free_kept(&kept);
    aza_free(&detail);
  }
  aza_arena_free(&songs.arena);
  return good;
}

// A playlist and its songs. Only the first few come in full; the rest are numbers to look up.
static bool fetch_cloud_playlist(Fetch *f, uint64_t n) {
  const AzaJson *v = stream_cloud_get(f->core->cloud, f->arena, aza_put_format(f->arena, "/playlists/%llu", n).at, f->cancel, f->error);
  StreamItem item;
  if (!v) return false;
  if (!stream_cloud_playlist(f->arena, v, &item)) return aza_fail(f->error, AZA_FAILED, "SoundCloud doesn't have this anymore");
  const AzaJson *listed = aza_json_get(v, "tracks");
  size_t most = aza_json_is(listed, AZA_LISTED) ? listed->count : 0;
  uint64_t *missing = AZA_PUTS(f->arena, uint64_t, most + 1);
  size_t missing_count = 0;
  AZA_EACH(song, most ? listed : NULL) {
    int64_t number = aza_json_int(aza_json_get(song, "id"), 0);
    if (number > 0 && aza_json_is_null(aza_json_get(song, "title"))) missing[missing_count++] = (uint64_t)number;
  }
  StreamStreamedList fetched = {0};
  if (missing_count) stream_cloud_tracks(f->core->cloud, f->arena, missing, missing_count, &fetched, f->cancel, NULL);
  StreamStreamed *rows = AZA_PUTS(f->arena, StreamStreamed, most + 1);
  size_t count = 0;
  AZA_EACH(song, most ? listed : NULL) {
    if (!aza_json_is_null(aza_json_get(song, "title"))) {
      count += stream_cloud_track(f->arena, song, &rows[count]);
      continue;
    }
    StreamId id = stream_id_format("soundcloud:track:%lld", (long long)aza_json_int(aza_json_get(song, "id"), 0));
    size_t i = 0;
    while (i < fetched.count && fetched.items[i].id != id) i++;
    if (i < fetched.count) rows[count++] = fetched.items[i];
  }
  stream_library_streamed(f->core->lib, rows, count);
  StreamListRow list = cloud_list(&item, v);
  StreamIds ids = ids_of(rows, count);
  stream_library_set_list_songs(f->core->lib, &list, ids.items, ids.count);
  free(ids.items);
  return true;
}

// Brings a page up to date from its service. A page that's only here needs nothing.
static bool fetch(StreamCore *core, StreamId id, bool again, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  Fetch f = {.core = core, .id = id, .again = again, .arena = &arena, .cancel = cancel, .error = error};
  StreamSource source = stream_source_of(id);
  StreamKind kind = stream_kind_of(id);
  bool good = true;
  if (source == STREAM_SOUNDCLOUD) {
    uint64_t n = stream_cloud_number(id);
    if (!n) good = stream_fail_not_found(error);
    else good = kind == STREAM_ARTIST ? fetch_uploader(&f, n) : fetch_cloud_playlist(&f, n);
  } else if (source == STREAM_SPOTIFY) {
    switch (kind) {
      // An album fetched whole once doesn't change.
      case STREAM_ALBUM: good = stream_library_is_whole(core->lib, id) || fetch_album(&f); break;
      case STREAM_PLAYLIST: good = fetch_playlist(&f); break;
      case STREAM_ARTIST: good = fetch_artist(&f); break;
      case STREAM_SHOW: good = fetch_show(&f); break;
      default: good = stream_fail_not_found(error); break;
    }
  }
  aza_arena_free(&arena);
  return good;
}

bool stream_fetch_page(StreamCore *core, StreamId id, AzaCancel *cancel, AzaError *error) {
  return fetch(core, id, false, cancel, error);
}

// ---- saving ---------------------------------------------------------------------------------------

typedef struct {
  StreamId id;
  bool on;
  uint64_t showing;
} Saving;

static bool save_there(StreamCore *core, StreamWeb *web, const Saving *its, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  AzaBuf path = {0};
  aza_add_text(&path, "/me/library?");
  aza_add_pair(&path, "uris", stream_str(its->id));
  AzaError why = {0};
  stream_web_send(web, &arena, its->on ? "PUT" : "DELETE", path.at, AZA_NONE, cancel, &why);
  bool good = why.problem == AZA_OK || aza_failed_with(error, why);
  if (!good) stream_library_set_saved(core->lib, its->id, !its->on);
  aza_free(&path);
  aza_arena_free(&arena);
  return good;
}

// Shown at once, and taken back if it's refused.
static bool save(StreamAsk *ask, AzaError *error) {
  const Saving *its = STREAM_WITH(Saving, ask);
  StreamCore *core = ask->core;
  StreamWeb *web = stream_web_needed(core, error);
  if (web) stream_library_set_saved(core->lib, its->id, its->on);
  stream_shown(core, its->showing);
  if (!web) return false;
  bool good = save_there(core, web, its, ask->cancel, error);
  stream_web_drop(web);
  // Followed from a list, their page may never have been here.
  if (good && its->on && stream_kind_of(its->id) == STREAM_ARTIST) start_ahead(core);
  return good;
}

StreamTicket stream_set_saved(StreamCore *core, StreamId id, bool saved, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Saving));
  *STREAM_WITH(Saving, ask) = (Saving){.id = id, .on = saved, .showing = stream_show(core, STREAM_SHOW_SAVED, id, saved, NULL, NULL)};
  return stream_ask_go(ask, save);
}

typedef struct {
  bool force;
} Refreshing;

static bool refresh_library(StreamAsk *ask, AzaError *error) {
  return stream_fetch_library(ask->core, STREAM_WITH(Refreshing, ask)->force, ask->cancel, error);
}

StreamTicket stream_refresh_library(StreamCore *core, bool force, StreamDone done, void *context) {
  StreamAsk *ask = stream_ask_new(core, done, context, sizeof(Refreshing));
  STREAM_WITH(Refreshing, ask)->force = force;
  return stream_ask_go(ask, refresh_library);
}
