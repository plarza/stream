// One ranked list from every service, each song once.
//
// Each service's own order stands: Spotify's (its apps' own search, which knows what people play), SoundCloud's, your
// library's. They're merged in order of trust, your library, then Spotify, then SoundCloud (rank.c). A song on
// several services is one result. A song SoundCloud has shows as Spotify's copy when Spotify has it too, even one
// Spotify's own results left out: a release with an ISRC is looked for there by it.
#include "core.h"

#include <pthread/qos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "verses/verses.h"

enum {
  HERE = 40,       // the most from the library
  LOOKUPS = 12,    // SoundCloud's releases looked for on Spotify by ISRC per search: the rest wait for the next one
  LOOKUP_MS = 3000,
};

struct StreamSearching {
  pthread_mutex_t lock;
  StreamIds misses;  // ISRCs Spotify hasn't got
};

struct StreamSearch {
  StreamCore *core;
  AzaPlace place;
  pthread_mutex_t lock;
  uint64_t asked;
  AzaCancel *now;  // of the search going on
  uint32_t uses;
  bool closed;
};

StreamSearching *stream_searching_new(void) {
  StreamSearching *made = AZA_NEW(StreamSearching);
  pthread_mutex_init(&made->lock, NULL);
  return made;
}

void stream_searching_free(StreamSearching *searching) {
  free(searching->misses.items);
  pthread_mutex_destroy(&searching->lock);
  free(searching);
}

static bool is_miss(StreamCore *core, StreamId isrc, bool add) {
  StreamSearching *s = core->searching;
  pthread_mutex_lock(&s->lock);
  size_t i = 0;
  while (i < s->misses.count && s->misses.items[i] != isrc) i++;
  bool known = i < s->misses.count;
  if (add && !known) AZA_PUSH(&s->misses, isrc);
  pthread_mutex_unlock(&s->lock);
  return known;
}

// ---- what's stored here ---------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  AzaArena *arena;
  const char *query;
  StreamFilter filter;
  StreamItemList found;
  StreamIds copies;  // the services' playlists that are copies of yours
} Here;

static bool is_blank(const char *query) {
  return aza_trim(aza_str(query)).length == 0;
}

static bool has_id(const StreamIds *ids, StreamId id) {
  for (size_t i = 0; i < ids->count; i++) {
    if (ids->items[i] == id) return true;
  }
  return false;
}

// Your playlists are found by any part of their name; their copies on the services are themselves.
static bool read_here(AzaDb *db, void *context) {
  Here *its = context;
  uint32_t off = stream_off(its->core);
  StreamItemList all = {0};
  if ((its->filter == STREAM_FIND_ALL || its->filter == STREAM_FIND_PLAYLISTS) && !is_blank(its->query)) {
    StreamListing listing;
    stream_list_shelf(&listing, STREAM_PLAYLISTS, its->query, off);
    const StreamItems *lists = stream_read_items(db, &listing, NULL);
    for (uint32_t i = 0; i < lists->count; i++) {
      if (lists->items[i].source == STREAM_LOCAL) AZA_PUSH(&all, stream_put_item(its->arena, &lists->items[i]));
    }
    aza_snap_drop(lists);
    stream_listing_free(&listing);
  }
  stream_db_copy_ids(db, &its->copies);
  stream_db_search(db, its->arena, its->query, its->filter, HERE, &all);
  // Below what you saved or made: the rest of what your lists hold.
  stream_held_search(its->core->held, db, its->arena, its->query, its->filter, off, HERE, &all);
  for (size_t i = 0; i < all.count; i++) {
    if (!(off >> all.items[i].source & 1) && !has_id(&its->copies, all.items[i].id)) AZA_PUSH(&its->found, all.items[i]);
  }
  free(all.items);
  return aza_db_good(db);
}

// ---- the songs among them -------------------------------------------------------------------------

typedef struct {
  StreamTrack track;
  const char *isrc;  // or NULL
  const StreamPrepared *read;
} Known;

typedef struct {
  AzaArena arena;
  AZA_LIST(Known) all;
  const StreamIds *wanted;
} KnownSongs;

static const Known *known(const KnownSongs *songs, StreamId id) {
  for (size_t i = 0; i < songs->all.count; i++) {
    if (songs->all.items[i].track.id == id) return &songs->all.items[i];
  }
  return NULL;
}

static void add_known(KnownSongs *songs, const StreamTrack *track, const char *isrc) {
  if (known(songs, track->id)) return;
  Known one = {.track = *track, .isrc = isrc};
  one.read = stream_prepare(&songs->arena, &(StreamSong){.title = track->title, .artist = track->artist, .duration_ms = track->duration_ms, .isrc = isrc});
  AZA_PUSH(&songs->all, one);
}

static bool read_songs(AzaDb *db, void *context) {
  KnownSongs *its = context;
  for (size_t i = 0; i < its->wanted->count; i++) {
    StreamTrack track;
    StreamId id = its->wanted->items[i];
    if (!stream_db_track_by_id(db, &its->arena, id, &track)) continue;
    add_known(its, &track, aza_one_str(db, &its->arena, "SELECT isrc FROM tracks WHERE id = ?1", "s", stream_str(id)).at);
  }
  return aza_db_good(db);
}

static bool same_song(void *context, StreamId a, StreamId b) {
  const Known *x = known(context, a);
  const Known *y = known(context, b);
  return x && y && stream_score(x->read, y->read) >= STREAM_SAME;
}

// The copy to show: your files and Spotify before SoundCloud.
static const StreamItem *best_copy(const KnownSongs *songs, const StreamRanked *ranked) {
  const StreamItem *best = ranked->copies[0];
  const Known *its = known(songs, best->id);
  for (size_t i = 1; its && i < ranked->count; i++) {
    const Known *other = known(songs, ranked->copies[i]->id);
    if (other && !stream_better_copy(&other->track, &its->track)) continue;
    best = ranked->copies[i];
    its = other;
  }
  return best;
}

static StreamItem song_item(AzaArena *arena, const StreamTrack *track) {
  StreamItem item = stream_item_of(track);
  item.subtitle = aza_put_format(arena, "Song · %s", track->artist).at;
  return item;
}

// ---- the services ---------------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  const char *query;
  StreamFilter filter;
  AzaCancel *cancel;
  StreamSession *session;  // or NULL
  StreamWeb *web;          // or NULL
  AzaArena arena;
  StreamItemList items;
  bool good;
  AzaError error;
} Asked;

static const AzaJson *graph(StreamSession *session, AzaArena *arena, const char *query, int limit, AzaCancel *cancel, AzaError *error) {
  static const char *const off[] = {"includeArtistHasConcertsField", "includeAudiobooks", "includeAuthors", "includeLocalConcertsField", "includePreReleases"};
  AzaBuf vars = {0};
  AzaJsonOut out = {.buf = &vars};
  aza_json_open(&out);
  for (size_t i = 0; i < sizeof off / sizeof *off; i++) {
    aza_json_key(&out, off[i]);
    aza_json_put_bool(&out, false);
  }
  aza_json_key(&out, "limit");
  aza_json_put_int(&out, limit);
  aza_json_key(&out, "numberOfTopResults");
  aza_json_put_int(&out, 5);
  aza_json_key(&out, "offset");
  aza_json_put_int(&out, 0);
  aza_json_key(&out, "searchTerm");
  aza_json_put_text(&out, query);
  aza_json_close(&out);
  const AzaJson *answer = session->ask(session, arena, &stream_graph_search, aza_all(&vars), cancel, error);
  aza_free(&vars);
  return answer;
}

// The search the Spotify apps run: its top results, then songs, albums, playlists and artists, and podcasts last,
// since any name is some podcast's too.
static bool ask_app(Asked *a) {
  static const uint32_t kinds[] = {
      [STREAM_FIND_ALL] = STREAM_GRAPH_TOP | STREAM_GRAPH_SONGS | STREAM_GRAPH_ALBUMS | STREAM_GRAPH_PLAYLISTS | STREAM_GRAPH_ARTISTS | STREAM_GRAPH_PODCASTS,
      [STREAM_FIND_SONGS] = STREAM_GRAPH_SONGS,         [STREAM_FIND_ALBUMS] = STREAM_GRAPH_ALBUMS,     [STREAM_FIND_ARTISTS] = STREAM_GRAPH_ARTISTS,
      [STREAM_FIND_PLAYLISTS] = STREAM_GRAPH_PLAYLISTS, [STREAM_FIND_PODCASTS] = STREAM_GRAPH_PODCASTS,
  };
  const AzaJson *answer = graph(a->session, &a->arena, a->query, a->filter == STREAM_FIND_ALL ? 10 : 30, a->cancel, &a->error);
  if (!answer) return false;
  StreamFoundList found = {0};
  stream_graph_found(&a->arena, answer, kinds[a->filter], &found);
  StreamStreamed *rows = AZA_PUTS(&a->arena, StreamStreamed, found.count + 1);
  size_t count = 0;
  for (size_t i = 0; i < found.count; i++) {
    if (found.items[i].is_song) rows[count++] = found.items[i].song;
  }
  stream_library_streamed(a->core->lib, rows, count);
  for (size_t i = 0; i < found.count; i++) {
    StreamItem item = found.items[i].item;
    if (found.items[i].is_song) {
      StreamTrack track = stream_track_of(&found.items[i].song);
      item = song_item(&a->arena, &track);
    } else if (item.kind == STREAM_SHOW) {
      AzaStr publisher = aza_str(item.subtitle);
      if (aza_starts(publisher, AZA_STR("Podcast"))) publisher = aza_from(publisher, strlen("Podcast"));
      if (aza_starts(publisher, AZA_STR(" · "))) publisher = aza_from(publisher, strlen(" · "));
      StreamShowRow show = {.item = item};
      show.item.subtitle = aza_put_text(&a->arena, publisher.at ? publisher : AZA_STR(""));
      stream_library_put_show(a->core->lib, &show, STREAM_AS_IT_WAS);
    }
    AZA_PUSH(&a->items, item);
  }
  return true;
}

typedef struct {
  Asked *a;
  int offset;
  AzaArena arena;
  const AzaJson *answer;
  AzaError error;
} PageOf;

static void ask_web_page(void *context) {
  static const char *const types[] = {
      [STREAM_FIND_ALL] = "track%2Calbum%2Cartist%2Cplaylist%2Cshow", [STREAM_FIND_SONGS] = "track",        [STREAM_FIND_ALBUMS] = "album",
      [STREAM_FIND_ARTISTS] = "artist",                               [STREAM_FIND_PLAYLISTS] = "playlist", [STREAM_FIND_PODCASTS] = "show",
  };
  PageOf *its = context;
  AzaBuf path = {0};
  aza_add_text(&path, "/search?");
  aza_add_pair(&path, "q", aza_str(its->a->query));
  aza_add_format(&path, "&type=%s&limit=10&offset=%d", types[its->a->filter], its->offset);
  its->answer = stream_web_get(its->a->web, &its->arena, path.at, its->a->cancel, &its->error);
  aza_free(&path);
}

typedef bool (*ReadItem)(AzaArena *arena, const AzaJson *v, StreamItem *item);

static void read_items(Asked *a, const AzaJson *v, const char *path, ReadItem read, const char *label, StreamItemList *out) {
  AZA_EACH(one, aza_json_path(v, path)) {
    StreamItem item;
    if (!read(&a->arena, one, &item)) continue;
    if (label && item.subtitle[0]) item.subtitle = aza_put_format(&a->arena, "%s · %s", label, item.subtitle).at;
    else if (label) item.subtitle = label;
    AZA_PUSH(out, item);
  }
}

static size_t read_rows(Asked *a, const AzaJson *v, StreamStreamed *rows, size_t count) {
  AZA_EACH(one, aza_json_path(v, "tracks.items")) {
    StreamStreamed *row = &rows[count];
    if (!stream_web_track(&a->arena, one, NULL, row)) continue;
    size_t i = 0;
    while (i < count && rows[i].id != row->id) i++;
    if (i == count) count++;
  }
  return count;
}

static bool by_first_song(const StreamItem *artist, const StreamStreamed *song) {
  if (song->artist_id == artist->id) return true;
  for (uint32_t i = 0; i < song->artist_count; i++) {
    if (song->artists[i].id == artist->id) return true;
  }
  return false;
}

static void push_some(StreamItemList *out, const StreamItemList *from, size_t start, size_t end) {
  for (size_t i = start; i < end && i < from->count; i++) AZA_PUSH(out, from->items[i]);
}

// The Web API's search, laid out as the apps lay out theirs: the best artist when it's who the first song is by (you
// typed an artist, not a song named like one), a few songs, albums and playlists, then the rest; podcasts last.
static bool ask_web(Asked *a) {
  // Ten of each at a time: songs alone get a second page, asked for at the same time.
  PageOf pages[2] = {{.a = a}, {.a = a, .offset = 10}};
  bool two = a->filter == STREAM_FIND_SONGS;
  if (two) aza_together(a->core->pool, (AzaWork[]){ask_web_page, ask_web_page}, (void *[]){&pages[0], &pages[1]}, 2);
  else ask_web_page(&pages[0]);
  const AzaJson *v = pages[0].answer;
  if (!v) a->error = pages[0].error;
  if (v) {
    enum { MOST = 64 };
    StreamStreamed *rows = AZA_PUTS(&a->arena, StreamStreamed, MOST);
    const AzaJson *first = aza_json_path(v, "tracks.items");
    const AzaJson *second = aza_json_path(pages[1].answer, "tracks.items");
    size_t count = !first || first->count < MOST / 2 ? read_rows(a, v, rows, 0) : 0;
    if (!second || second->count < MOST / 2) count = read_rows(a, pages[1].answer, rows, count);
    stream_library_streamed(a->core->lib, rows, count);
    StreamItemList songs = {0};
    StreamItemList artists = {0};
    StreamItemList albums = {0};
    StreamItemList playlists = {0};
    StreamItemList shows = {0};
    for (size_t i = 0; i < count; i++) {
      StreamTrack track = stream_track_of(&rows[i]);
      AZA_PUSH(&songs, song_item(&a->arena, &track));
    }
    read_items(a, v, "artists.items", stream_web_artist, NULL, &artists);
    read_items(a, v, "albums.items", stream_web_album, "Album", &albums);
    read_items(a, v, "playlists.items", stream_web_playlist, "Playlist", &playlists);
    read_items(a, v, "shows.items", stream_web_show, NULL, &shows);
    for (size_t i = 0; i < shows.count; i++) {
      StreamItem *show = &shows.items[i];
      stream_library_put_show(a->core->lib, &(StreamShowRow){.item = *show}, STREAM_AS_IT_WAS);
      show->subtitle = show->subtitle[0] ? aza_put_format(&a->arena, "Podcast · %s", show->subtitle).at : "Podcast";
    }
    size_t artist = artists.count && count && by_first_song(&artists.items[0], &rows[0]);
    push_some(&a->items, &artists, 0, artist);
    push_some(&a->items, &songs, 0, 4);
    push_some(&a->items, &albums, 0, 3);
    push_some(&a->items, &playlists, 0, 2);
    push_some(&a->items, &songs, 4, SIZE_MAX);
    push_some(&a->items, &albums, 3, SIZE_MAX);
    push_some(&a->items, &playlists, 2, SIZE_MAX);
    push_some(&a->items, &artists, artist, SIZE_MAX);
    push_some(&a->items, &shows, 0, SIZE_MAX);
    free(songs.items);
    free(artists.items);
    free(albums.items);
    free(playlists.items);
    free(shows.items);
  }
  // What was read points into the answers.
  for (size_t i = 0; i < a->items.count; i++) a->items.items[i] = stream_put_item(&a->arena, &a->items.items[i]);
  aza_arena_free(&pages[0].arena);
  aza_arena_free(&pages[1].arena);
  return v != NULL;
}

// Spotify's results in its own order: from its apps' search over the playback session, which ranks by what people
// play, else from the Web API's.
static void ask_spotify(void *context) {
  Asked *a = context;
  if (a->session) a->good = ask_app(a);
  if (a->good) return;
  if (a->session && a->web) aza_log("Spotify's own search failed: asking the Web API");
  if (a->web) {
    a->error = (AzaError){0};
    a->good = ask_web(a);
  } else if (!a->session) {
    stream_fail_signed_out(&a->error);
  }
}

// SoundCloud's own search, in its own order. For everything, the one search soundcloud.com runs: it ranks songs,
// people and playlists together by what it knows of them, so an account that only shares a name with a song doesn't
// come before the song.
static void ask_cloud(void *context) {
  static const char *const paths[] = {
      [STREAM_FIND_ALL] = "/search?limit=20&",         [STREAM_FIND_SONGS] = "/search/tracks?limit=20&", [STREAM_FIND_ALBUMS] = "/search/albums?limit=15&",
      [STREAM_FIND_ARTISTS] = "/search/users?limit=15&", [STREAM_FIND_PLAYLISTS] = "/search/playlists_without_albums?limit=15&", [STREAM_FIND_PODCASTS] = NULL,
  };
  Asked *a = context;
  a->good = !paths[a->filter];
  if (a->good) return;
  AzaBuf path = {0};
  aza_add_text(&path, paths[a->filter]);
  aza_add_pair(&path, "q", aza_str(a->query));
  const AzaJson *v = stream_cloud_get(a->core->cloud, &a->arena, path.at, a->cancel, &a->error);
  aza_free(&path);
  a->good = v != NULL;
  const AzaJson *found = aza_json_get(v, "collection");
  if (!aza_json_is(found, AZA_LISTED)) return;
  StreamStreamed *rows = AZA_PUTS(&a->arena, StreamStreamed, found->count + 1);
  size_t count = 0;
  AZA_EACH(one, found) {
    AzaStr kind = aza_json_str(aza_json_get(one, "kind"));
    StreamItem item;
    bool good = false;
    if (aza_same(kind, AZA_STR("track"))) {
      good = stream_cloud_track(&a->arena, one, &rows[count]);
      if (!good) continue;
      StreamTrack track = stream_track_of(&rows[count++]);
      item = song_item(&a->arena, &track);
    } else if (aza_same(kind, AZA_STR("user"))) {
      good = stream_cloud_user(&a->arena, one, &item);
    } else {
      good = kind.at && stream_cloud_playlist(&a->arena, one, &item);
    }
    if (good) AZA_PUSH(&a->items, item);
  }
  stream_library_streamed(a->core->lib, rows, count);
}

// ---- SoundCloud's songs that Spotify has all the same -----------------------------------------------

typedef struct {
  StreamCore *core;
  Asked *spotify;
  const Known *want;
  AzaArena arena;
  bool found;
  bool none;     // and Spotify said so
  StreamStreamed row;
} Lookup;

static void read_found(AzaArena *arena, const AzaJson *answer, StreamStreamedList *rows) {
  StreamFoundList found = {0};
  stream_graph_found(arena, answer, STREAM_GRAPH_SONGS, &found);
  rows->items = AZA_PUTS(arena, StreamStreamed, found.count + 1);
  for (size_t i = 0; i < found.count; i++) {
    if (found.items[i].is_song) rows->items[rows->count++] = found.items[i].song;
  }
}

static bool ask_by_isrc(Lookup *l, AzaCancel *cancel, StreamStreamedList *rows) {
  const char *query = aza_put_format(&l->arena, "isrc:%s", l->want->isrc).at;
  const AzaJson *v = l->spotify->session ? graph(l->spotify->session, &l->arena, query, 3, cancel, NULL) : NULL;
  if (v) {
    read_found(&l->arena, v, rows);
    return true;
  }
  if (!l->spotify->web) return false;
  AzaBuf path = {0};
  aza_add_text(&path, "/search?");
  aza_add_pair(&path, "q", aza_str(query));
  aza_add_text(&path, "&type=track&limit=3");
  v = stream_web_get(l->spotify->web, &l->arena, path.at, cancel, NULL);
  aza_free(&path);
  const AzaJson *items = aza_json_path(v, "tracks.items");
  if (!aza_json_is(items, AZA_LISTED)) return v != NULL;
  rows->items = AZA_PUTS(&l->arena, StreamStreamed, items->count + 1);
  AZA_EACH(one, items) rows->count += stream_web_track(&l->arena, one, NULL, &rows->items[rows->count]);
  return true;
}

// Spotify's song with this ISRC, if it's the song wanted: its search filter is loose.
static void look_up(void *context) {
  Lookup *l = context;
  AzaCancel *timed = stream_timed(l->core, l->spotify->cancel, LOOKUP_MS);
  StreamStreamedList rows = {0};
  bool answered = ask_by_isrc(l, timed, &rows);
  // Unknown isn't missing: asked again next time.
  l->none = answered && !aza_cancelled(timed);
  aza_cancel(timed);
  aza_cancel_drop(timed);
  for (size_t i = 0; answered && i < rows.count && !l->found; i++) {
    const StreamStreamed *row = &rows.items[i];
    StreamSong song = {.title = row->title, .artist = row->artist, .duration_ms = row->duration_ms, .isrc = row->isrc};
    if (stream_score(l->want->read, stream_prepare(&l->arena, &song)) < STREAM_SAME) continue;
    l->found = true;
    l->none = false;
    l->row = *row;
    l->row.isrc = l->want->isrc;
    stream_library_streamed(l->core->lib, &l->row, 1);
  }
}

typedef struct {
  AzaArena *arena;
  const Known *want;
  StreamTrack found;
  bool good;
} Titled;

static AzaStr without_brackets(AzaStr title) {
  size_t end = 0;
  while (end < title.length && title.at[end] != '(' && title.at[end] != '[') end++;
  return aza_trim(aza_upto(title, end));
}

static bool find_titled(AzaDb *db, Titled *its, AzaStr title) {
  if (!title.length) return false;
  AzaQuery *query = SQL_ASK(db, "SELECT " STREAM_SONG " FROM tracks t WHERE t.source IN (0, 1, 2) AND t.k_title = ?1 LIMIT 10", v_text(stream_sorting(its->arena, title)));
  while (!its->good && aza_next(query)) {
    StreamTrack track = stream_row_track(its->arena, query);
    if (track.source != STREAM_SPOTIFY) continue;
    StreamSong song = {.title = track.title, .artist = track.artist, .duration_ms = track.duration_ms};
    if (stream_score(its->want->read, stream_prepare(its->arena, &song)) < STREAM_SAME) continue;
    its->found = track;
    its->good = true;
    aza_done(query);
  }
  return its->good;
}

// Spotify's copy as it was seen before: by its ISRC, or as titled, as "Artist - Title", and either without what's in
// brackets.
static bool read_seen(AzaDb *db, void *context) {
  Titled *its = context;
  const Known *want = its->want;
  if (want->isrc) {
    its->good = stream_db_track(db, its->arena, &its->found, "SELECT " STREAM_SONG " FROM tracks t WHERE t.isrc = ?1 AND t.source = 1 LIMIT 1", STREAM_VALUES(v_text(want->isrc)));
  }
  AzaStr title = aza_str(want->track.title);
  ptrdiff_t dash = aza_find(title, AZA_STR(" - "));
  AzaStr after = dash < 0 ? AZA_NONE : aza_from(title, (size_t)dash + 3);
  if (!its->good) (void)(find_titled(db, its, title) || find_titled(db, its, after) || find_titled(db, its, without_brackets(title)) || find_titled(db, its, without_brackets(after)));
  return aza_db_good(db);
}

// From what's been seen before, else asked for by ISRC.
static void spotify_copies(StreamCore *core, Asked *spotify, const StreamItemList *lone, KnownSongs *songs) {
  Lookup lookups[LOOKUPS] = {0};
  AzaWork works[LOOKUPS];
  void *contexts[LOOKUPS];
  size_t count = 0;
  StreamItemList found = {0};
  // `songs` grows below: what's asked for has a copy of its own.
  Known *wants = AZA_PUTS(&songs->arena, Known, lone->count + 1);
  for (size_t i = 0; i < lone->count; i++) {
    wants[i] = *known(songs, lone->items[i].id);
    Titled seen = {.arena = &songs->arena, .want = &wants[i]};
    stream_library_read(core->lib, read_seen, &seen);
    if (seen.good) {
      AZA_PUSH(&found, song_item(&songs->arena, &seen.found));
      add_known(songs, &seen.found, NULL);
    } else if (wants[i].isrc && count < LOOKUPS && !is_miss(core, stream_id(wants[i].isrc), false)) {
      lookups[count] = (Lookup){.core = core, .spotify = spotify, .want = &wants[i]};
      works[count] = look_up;
      contexts[count] = &lookups[count];
      count++;
    }
  }
  if (count) aza_together(core->pool, works, contexts, count);
  for (size_t i = 0; i < count; i++) {
    if (lookups[i].none) is_miss(core, stream_id(lookups[i].want->isrc), true);
    if (lookups[i].found) {
      StreamTrack track = stream_track_of(&lookups[i].row);
      track = stream_put_track(&songs->arena, &track);
      AZA_PUSH(&found, song_item(&songs->arena, &track));
      add_known(songs, &track, lookups[i].want->isrc);
    }
    aza_arena_free(&lookups[i].arena);
  }
  // Among Spotify's songs, after its own.
  size_t at = spotify->items.count < 1 ? spotify->items.count : 1;
  for (size_t i = 0; i < spotify->items.count; i++) {
    if (spotify->items.items[i].kind == STREAM_TRACK) at = i + 1;
  }
  StreamItemList all = {0};
  push_some(&all, &spotify->items, 0, at);
  push_some(&all, &found, 0, SIZE_MAX);
  push_some(&all, &spotify->items, at, SIZE_MAX);
  free(spotify->items.items);
  free(found.items);
  spotify->items = all;
}

// ---- a search -------------------------------------------------------------------------------------

typedef struct {
  StreamSearch *search;
  const char *query;
  StreamFilter filter;
  uint64_t asked;
  AzaCancel *cancel;
  AzaCancel *before;  // of the search it stops
} Wanted;

static void drop_search(StreamSearch *search) {
  pthread_mutex_lock(&search->lock);
  bool last = --search->uses == 0;
  pthread_mutex_unlock(&search->lock);
  if (!last) return;
  aza_publish(&search->place, NULL);
  aza_cancel_drop(search->now);
  pthread_mutex_destroy(&search->lock);
  free(search);
}

// Only while it's still what's asked.
typedef struct { StreamItem item; StreamFoundLine line; float score; } Sung;
typedef struct { Sung all[HERE]; size_t count; bool first; } SungList;  // first: it's a line that was typed, not a name

typedef struct { const Verse *verses; size_t count; AzaArena *arena; SungList *out; uint32_t off; } Singers;
static bool read_singers(AzaDb *db, void *context) {
  Singers *its = context;
  for (size_t i = 0; i < its->count && its->out->count < HERE; i++) {
    const Verse *v = &its->verses[i];
    // The same words can be several songs': one that's known, best one that is here.
    StreamTrack best;
    int best_of = -1;
    for (uint32_t k = 0; k < v->song_count && k < 16; k++) {
      StreamTrack track;
      if (!stream_db_track_by_id(db, its->arena, stream_id(v->songs[k]), &track) || its->off >> track.source & 1) continue;
      int worth = track.downloaded + (track.source == STREAM_LOCAL);
      if (worth > best_of) best = track, best_of = worth;
    }
    if (best_of < 0) continue;
    Sung *sung = &its->out->all[its->out->count++];
    *sung = (Sung){.item = song_item(its->arena, &best), .line = {.text = v->line, .start_ms = v->start_ms, .mark_count = v->mark_count}, .score = v->score + .01f * (float)best_of};
    memcpy(sung->line.marks, v->marks, sizeof v->marks);
  }
  return aza_db_good(db);
}
static int best_sung(const void *a, const void *b) {
  const Sung *x = a, *y = b;
  return (x->score < y->score) - (x->score > y->score);
}
static void find_sung(StreamCore *core, AzaArena *arena, const char *query, StreamFilter filter, SungList *sung) {
  sung->count = 0;
  if (filter != STREAM_FIND_ALL && filter != STREAM_FIND_SONGS && filter != STREAM_FIND_LYRICS) return;
  Verse *verses = AZA_PUTS(arena, Verse, HERE);
  size_t count = verses_find(stream_verses(core), arena, query, verses, HERE);
  if (count) stream_library_read(core->lib, read_singers, &(Singers){verses, count, arena, sung, stream_off(core)});
  qsort(sung->all, sung->count, sizeof *sung->all, best_sung);
  // Among names only what fits well: there anything looks a little like some line.
  size_t kept = 0;
  while (filter != STREAM_FIND_LYRICS && kept < sung->count && kept < 4 && sung->all[kept].score >= .72f) kept++;
  if (filter != STREAM_FIND_LYRICS) sung->count = kept;
  size_t words = 0;
  for (const char *p = query; *p; p++) words += *p != ' ' && (p == query || p[-1] == ' ');
  sung->first = filter == STREAM_FIND_LYRICS || (words >= 4 && sung->count && sung->all[0].score >= .9f);
}
// Whether a name says what was typed, so that this is what was meant.
static bool names_it(AzaArena *arena, const StreamItem *item, const char *query) {
  AzaBuf title = {0}, wanted = {0};
  stream_add_folded(&title, stream_lowered(arena, aza_str(item->title)));
  stream_add_folded(&wanted, stream_lowered(arena, aza_trim(aza_str(query))));
  bool has = wanted.length && aza_find(aza_all(&title), aza_all(&wanted)) >= 0;
  aza_free(&title);
  aza_free(&wanted);
  return has;
}

static void publish(const Wanted *w, const SungList *sung, const StreamRankedList *ranked, const KnownSongs *songs, const StreamProblem *problems, uint32_t problem_count, bool finished) {
  AzaArena *arena;
  StreamResults *results = aza_snap_with_arena(sizeof *results, &arena);
  StreamItem *items = AZA_PUTS(arena, StreamItem, ranked->count + sung->count + 1);
  const StreamFoundLine **lines = AZA_PUTS(arena, const StreamFoundLine *, ranked->count + sung->count + 1);
  size_t count = 0;
  const StreamItem *top = ranked->count ? songs ? best_copy(songs, &ranked->items[0]) : ranked->items[0].copies[0] : NULL;
  size_t at = sung->first && !(top && names_it(arena, top, w->query)) ? 0 : ranked->count < 5 ? ranked->count : 5;
  for (size_t i = 0; i <= ranked->count; i++) {
    for (size_t k = 0; i == at && k < sung->count; k++) {
      bool named = false;                       // found by its name already
      for (size_t r = 0; at && r < ranked->count && !named; r++) named = (songs ? best_copy(songs, &ranked->items[r]) : ranked->items[r].copies[0])->id == sung->all[k].item.id;
      if (named) continue;
      StreamFoundLine *line = AZA_PUT(arena, StreamFoundLine);
      *line = sung->all[k].line;
      line->text = aza_put_text(arena, aza_str(line->text));
      lines[count] = line;
      items[count++] = stream_put_item(arena, &sung->all[k].item);
    }
    if (i == ranked->count) break;
    const StreamItem *item = songs ? best_copy(songs, &ranked->items[i]) : ranked->items[i].copies[0];
    bool there = false;
    for (size_t k = 0; at == 0 && k < sung->count && !there; k++) there = sung->all[k].item.id == item->id;
    if (!there) items[count++] = stream_put_item(arena, item);
  }
  StreamProblem *kept = AZA_PUTS(arena, StreamProblem, problem_count + 1);
  for (uint32_t i = 0; i < problem_count; i++) kept[i] = (StreamProblem){.service = problems[i].service, .message = aza_put_text(arena, aza_str(problems[i].message))};
  *results = (StreamResults){
      .asked = w->asked,
      .finished = finished,
      .items = {.count = (uint32_t)count, .items = items},
      .lines = sung->count ? lines : NULL,
      .problems = problem_count ? kept : NULL,
      .problem_count = problem_count,
  };
  pthread_mutex_lock(&w->search->lock);
  bool wanted = w->search->asked == w->asked && !w->search->closed;
  if (wanted) aza_publish(&w->search->place, results);
  pthread_mutex_unlock(&w->search->lock);
  if (wanted) stream_lists_moved(w->search->core);
  else aza_snap_drop(results);
}

static void drop_copies(StreamItemList *items, const StreamIds *copies) {
  size_t kept = 0;
  for (size_t i = 0; i < items->count; i++) {
    if (!has_id(copies, items->items[i].id)) items->items[kept++] = items->items[i];
  }
  items->count = kept;
}

static void note_problem(Asked *a, StreamSource service, StreamProblem *problems, uint32_t *count) {
  static const char *const names[] = {"your music", "Spotify", "SoundCloud"};
  if (a->good) return;
  const char *message = aza_put_text(&a->arena, aza_str(a->error.message));
  if (stream_answer_of(&a->error) == STREAM_NOT_SIGNED_IN) message = "Connect Spotify to search it too";
  else if (a->error.problem == AZA_NO_NETWORK) message = aza_put_format(&a->arena, "%s can't be reached", names[service]).at;
  problems[(*count)++] = (StreamProblem){.service = service, .message = message};
}

static void want_songs(StreamIds *ids, const StreamItemList *items) {
  for (size_t i = 0; i < items->count; i++) {
    if (items->items[i].kind == STREAM_TRACK) AZA_PUSH(ids, items->items[i].id);
  }
}

static bool has_same(KnownSongs *songs, const StreamItemList *items, StreamId id) {
  for (size_t i = 0; i < items->count; i++) {
    if (same_song(songs, items->items[i].id, id)) return true;
  }
  return false;
}

// Every service that's on, each song once, best match first.
static void search_everywhere(StreamCore *core, const Wanted *w, Here *here, const SungList *sung) {
  Asked spotify = {.core = core, .query = w->query, .filter = w->filter, .cancel = w->cancel, .good = false};
  Asked cloud = spotify;
  bool spotify_on = stream_is_on(core, STREAM_SPOTIFY);
  bool cloud_on = stream_is_on(core, STREAM_SOUNDCLOUD);
  if (spotify_on) spotify.session = stream_session_held(core);
  if (spotify_on) spotify.web = stream_web_held(core);
  AzaWork works[2];
  void *contexts[2];
  size_t count = 0;
  if (spotify_on) works[count] = ask_spotify, contexts[count++] = &spotify;
  if (cloud_on) works[count] = ask_cloud, contexts[count++] = &cloud;
  if (count) aza_together(core->pool, works, contexts, count);
  StreamProblem problems[2];
  uint32_t problem_count = 0;
  if (spotify_on) note_problem(&spotify, STREAM_SPOTIFY, problems, &problem_count);
  if (cloud_on) note_problem(&cloud, STREAM_SOUNDCLOUD, problems, &problem_count);
  if (!spotify.good) spotify.items.count = 0;
  if (!cloud.good) cloud.items.count = 0;
  drop_copies(&spotify.items, &here->copies);
  drop_copies(&cloud.items, &here->copies);

  KnownSongs songs = {0};
  StreamIds wanted = {0};
  want_songs(&wanted, &here->found);
  want_songs(&wanted, &spotify.items);
  want_songs(&wanted, &cloud.items);
  songs.wanted = &wanted;
  stream_library_read(core->lib, read_songs, &songs);
  // SoundCloud's songs that nothing else found: Spotify may have them all the same.
  if ((spotify.session || spotify.web) && !aza_cancelled(w->cancel)) {
    StreamItemList lone = {0};
    for (size_t i = 0; i < cloud.items.count; i++) {
      StreamId id = cloud.items.items[i].id;
      if (known(&songs, id) && !has_same(&songs, &here->found, id) && !has_same(&songs, &spotify.items, id)) AZA_PUSH(&lone, cloud.items.items[i]);
    }
    spotify_copies(core, &spotify, &lone, &songs);
    free(lone.items);
  }
  AzaArena arena = {0};
  StreamRankedList ranked = {0};
  stream_rank(&arena, w->query, (StreamItemList[]){here->found, spotify.items, cloud.items}, 3, same_song, &songs, &ranked);
  if (!aza_cancelled(w->cancel)) publish(w, sung, &ranked, &songs, problems, problem_count, true);
  free(ranked.items);
  free(wanted.items);
  free(songs.all.items);
  free(spotify.items.items);
  free(cloud.items.items);
  if (spotify.session) spotify.session->drop(spotify.session);
  if (spotify.web) stream_web_drop(spotify.web);
  aza_arena_free(&arena);
  aza_arena_free(&songs.arena);
  aza_arena_free(&spotify.arena);
  aza_arena_free(&cloud.arena);
}

static bool search(StreamAsk *ask, AzaError *error) {
  (void)error;
  Wanted *w = STREAM_WITH(Wanted, ask);
  aza_cancel(w->before);
  if (!aza_cancelled(w->cancel)) {
    Here here = {.core = ask->core, .arena = &ask->arena, .query = w->query, .filter = w->filter};
    StreamRankedList ranked = {0};
    SungList *sung = AZA_PUT(&ask->arena, SungList);
    bool blank = is_blank(w->query), only_lines = w->filter == STREAM_FIND_LYRICS;
    if (!blank) find_sung(ask->core, &ask->arena, w->query, w->filter, sung);
    if (!blank && !only_lines) stream_library_read(ask->core->lib, read_here, &here);
    stream_rank(&ask->arena, w->query, &here.found, 1, NULL, NULL, &ranked);
    publish(w, sung, &ranked, NULL, NULL, 0, blank || only_lines);
    if (!blank && !only_lines) search_everywhere(ask->core, w, &here, sung);
    free(ranked.items);
    free(here.found.items);
    free(here.copies.items);
  }
  aza_cancel_drop(w->before);
  aza_cancel_drop(w->cancel);
  drop_search(w->search);
  return true;
}

StreamSearch *stream_search_open(StreamCore *core) {
  StreamSearch *made = AZA_NEW(StreamSearch);
  made->core = core;
  made->uses = 1;
  pthread_mutex_init(&made->lock, NULL);
  return made;
}

uint64_t stream_search_for(StreamSearch *its, const char *query, StreamFilter filter) {
  StreamAsk *ask = stream_ask_new(its->core, NULL, NULL, sizeof(Wanted));
  Wanted *w = STREAM_WITH(Wanted, ask);
  ask->quiet = true;
  w->search = its;
  w->query = aza_put_text(&ask->arena, aza_str(query));
  w->filter = filter;
  w->cancel = aza_cancel_new(its->core->life);
  pthread_mutex_lock(&its->lock);
  w->before = its->now;
  its->now = aza_cancel_hold(w->cancel);
  its->uses++;
  uint64_t asked = w->asked = ++its->asked;
  pthread_mutex_unlock(&its->lock);
  stream_ask_go(ask, search);
  return asked;
}

uint64_t stream_search_generation(const StreamSearch *its) {
  return aza_generation(&its->place);
}

const StreamResults *stream_search(const StreamSearch *its) {
  return aza_look(&its->place);
}

static bool stop_search(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamSearch *its = ask->with;
  aza_cancel(its->now);
  drop_search(its);
  return true;
}

void stream_search_close(StreamSearch *its) {
  if (!its) return;
  pthread_mutex_lock(&its->lock);
  its->closed = true;
  pthread_mutex_unlock(&its->lock);
  StreamAsk *ask = stream_ask_new(its->core, NULL, NULL, 0);
  ask->with = its;
  ask->quiet = true;
  stream_ask_go(ask, stop_search);
}

// ---- what your lists hold ----------------------------------------------------------------------------

static void keep_held(StreamCore *core) {
  AzaRow *rows;
  size_t count;
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
  bool known = aza_watch_take(core->held_watch, &rows, &count) && core->held_built;
  if (known && count) known = stream_held_take(core->held, core->lib, rows, count, core->life);
  if (!known) known = stream_held_build(core->held, core->lib, core->life);
  core->held_built = known;
  free(rows);
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
}

void stream_begin_held(StreamCore *core) {
  if (core->held_watch) return;
  stream_again_init(&core->held_again, core, 256, keep_held);
  core->held_watch = aza_watch_new(core->lib->store, stream_again_raise, &core->held_again);
  for (int i = 0; i < 4; i++) aza_watch_rows(core->held_watch, stream_held_tables[i]);
  stream_again_raise(&core->held_again);
}

// ---- what was picked from the results ---------------------------------------------------------------

typedef struct {
  StreamCore *core;
  const StreamItems *items;
} Picked;

static bool read_picked(AzaDb *db, void *context) {
  Picked *its = context;
  its->items = stream_read_picked(db, its->core->picked_watch);
  return aza_db_good(db);
}

static void take_picked(StreamCore *core) {
  Picked its = {.core = core};
  if (!stream_library_read(core->lib, read_picked, &its)) return aza_snap_drop(its.items);
  const StreamItems *before = aza_look(&core->picked);
  bool same = before && stream_same_items(before, its.items);
  aza_snap_drop(before);
  if (same) return aza_snap_drop(its.items);
  aza_publish(&core->picked, its.items);
  stream_tell(core, STREAM_PICKED);
}

void stream_watch_picked(StreamCore *core) {
  stream_again_init(&core->picked_again, core, 16, take_picked);
  core->picked_watch = aza_watch_new(core->lib->store, stream_again_raise, &core->picked_again);
  take_picked(core);
}

const StreamItems *stream_picked(const StreamCore *core) {
  return aza_look(&core->picked);
}

static bool pick(StreamAsk *ask, AzaError *error) {
  (void)error;
  stream_library_add_picked(ask->core->lib, ask->with);
  return true;
}

void stream_pick(StreamCore *core, const StreamItem *item) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, 0);
  ask->with = (void *)stream_put_item_of(&ask->arena, item);
  ask->quiet = true;
  stream_ask_in_order(ask, pick);
}

static bool forget(StreamAsk *ask, AzaError *error) {
  (void)error;
  LIBRARY_RUN(ask->core->lib, "DELETE FROM picked WHERE ?1 IS NULL OR id = ?1", v_id(*STREAM_WITH(StreamId, ask)));
  return true;
}

void stream_forget_picked(StreamCore *core, StreamId id) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(StreamId));
  *STREAM_WITH(StreamId, ask) = id;
  ask->quiet = true;
  stream_ask_in_order(ask, forget);
}
