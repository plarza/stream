// What Spotify's own apps get from its GraphQL: its search, and an artist's page.
#include "inside.h"

#include <stdlib.h>

// The one nearest 640 pixels. Some sizes have no label; their address says which is that one.
static const char *best_source(AzaArena *arena, const AzaJson *v) {
  const AzaJson *sources = aza_json_get(v, "sources");
  if (!aza_json_is(sources, AZA_LISTED)) return NULL;
  AzaStr best = AZA_NONE;
  int64_t least = INT64_MAX;
  AZA_EACH(source, sources) {
    AzaStr url = aza_json_str(aza_json_get(source, "url"));
    if (!url.at) continue;
    bool large = aza_find(url, AZA_STR("0000b273")) >= 0 || aza_find(url, AZA_STR("0000e5eb")) >= 0;
    int64_t off = llabs((int64_t)(stream_json_uint(aza_json_get(source, "width"), large ? 640 : 300) & INT64_MAX) - 640);
    if (off >= least) continue;
    best = url;
    least = off;
  }
  return aza_put_text(arena, best);
}

static const StreamCredit *credits(AzaArena *arena, const AzaJson *artists, uint32_t *count) {
  *count = 0;
  if (!aza_json_is(artists, AZA_LISTED) || !artists->count) return NULL;
  StreamCredit *all = AZA_PUTS(arena, StreamCredit, artists->count);
  AZA_EACH(artist, artists) {
    StreamId id = stream_json_id(aza_json_get(artist, "uri"));
    const char *name = stream_json_maybe(arena, aza_json_path(artist, "profile.name"));
    if (id && name) all[(*count)++] = (StreamCredit){id, name};
  }
  return *count ? all : NULL;
}

static bool graph_track(AzaArena *arena, const AzaJson *v, StreamStreamed *row) {
  *row = (StreamStreamed){0};
  AzaStr id = aza_json_str(aza_json_get(v, "uri"));
  if (!aza_starts(id, AZA_STR("spotify:track:"))) return false;
  const AzaJson *artists = aza_json_path(v, "artists.items");
  const AzaJson *album = aza_json_get(v, "albumOfTrack");
  row->id = stream_id_str(id);
  row->title = stream_json_text(arena, aza_json_get(v, "name"));
  row->artist = stream_joined(arena, artists, "profile.name");
  row->artist_id = stream_json_id(aza_json_get(aza_json_at(artists, 0), "uri"));
  row->artists = credits(arena, artists, &row->artist_count);
  row->album = stream_json_text(arena, aza_json_get(album, "name"));
  row->album_id = stream_json_id(aza_json_get(album, "uri"));
  row->art = best_source(arena, aza_json_get(album, "coverArt"));
  row->duration_ms = (uint32_t)stream_json_uint(aza_json_path(v, "duration.totalMilliseconds"), 0);
  row->disc_number = (uint32_t)stream_json_uint(aza_json_get(v, "discNumber"), 1);
  return true;
}

// ---- its search ---------------------------------------------------------------------------------------------------------------

static const char *labelled(AzaArena *arena, const char *label, const char *by) {
  return by[0] ? aza_put_format(arena, "%s · %s", label, by).at : label;
}

static bool other_found(AzaArena *arena, AzaStr type, const AzaJson *d, StreamItem *item) {
  AzaStr id = aza_json_str(aza_json_get(d, "uri"));
  item->source = STREAM_SPOTIFY;
  item->title = stream_json_text(arena, aza_json_get(d, "name"));
  if (aza_same(type, AZA_STR("ArtistResponseWrapper"))) {
    const char *name = stream_json_maybe(arena, aza_json_path(d, "profile.name"));
    if (!name) return false;
    item->kind = STREAM_ARTIST;
    item->title = name;
    item->subtitle = "Artist";
    item->art = best_source(arena, aza_json_path(d, "visuals.avatarImage"));
  } else if (aza_same(type, AZA_STR("AlbumResponseWrapper"))) {
    item->kind = STREAM_ALBUM;
    item->subtitle = labelled(arena, "Album", stream_joined(arena, aza_json_path(d, "artists.items"), "profile.name"));
    item->art = best_source(arena, aza_json_get(d, "coverArt"));
  } else if (aza_same(type, AZA_STR("PlaylistResponseWrapper"))) {
    item->kind = STREAM_PLAYLIST;
    item->subtitle = labelled(arena, "Playlist", stream_json_text(arena, aza_json_path(d, "ownerV2.data.name")));
    item->art = best_source(arena, aza_json_path(d, "images.items.0"));
  } else if (aza_same(type, AZA_STR("PodcastResponseWrapper"))) {
    item->kind = STREAM_SHOW;
    item->subtitle = labelled(arena, "Podcast", stream_json_text(arena, aza_json_path(d, "publisher.name")));
    item->art = best_source(arena, aza_json_get(d, "coverArt"));
  } else {
    return false;
  }
  item->id = stream_id_str(id);
  return id.at;
}

static bool one_found(AzaArena *arena, const AzaJson *wrapper, StreamFound *found) {
  *found = (StreamFound){0};
  // Some lists wrap each result once more, with what it matched.
  const AzaJson *item = aza_json_get(wrapper, "item");
  if (aza_json_is(item, AZA_OBJECT)) wrapper = item;
  AzaStr type = aza_json_str(aza_json_get(wrapper, "__typename"));
  const AzaJson *d = aza_json_get(wrapper, "data");
  found->is_song = aza_same(type, AZA_STR("TrackResponseWrapper"));
  return found->is_song ? graph_track(arena, d, &found->song) : other_found(arena, type, d, &found->item);
}

static StreamId id_of(const StreamFound *found) {
  return found->is_song ? found->song.id : found->item.id;
}

static bool among(const StreamFoundList *list, StreamId id) {
  for (size_t i = 0; i < list->count; i++) {
    if (id_of(&list->items[i]) == id) return true;
  }
  return false;
}

void stream_graph_found(AzaArena *arena, const AzaJson *v, uint32_t kinds, StreamFoundList *found) {
  static const struct {
    StreamGraphKind kind;
    const char *path;
  } LISTS[] = {
      {STREAM_GRAPH_TOP, "data.searchV2.topResultsV2.itemsV2"}, {STREAM_GRAPH_SONGS, "data.searchV2.tracksV2.items"},
      {STREAM_GRAPH_ALBUMS, "data.searchV2.albumsV2.items"},    {STREAM_GRAPH_PLAYLISTS, "data.searchV2.playlists.items"},
      {STREAM_GRAPH_ARTISTS, "data.searchV2.artists.items"},    {STREAM_GRAPH_PODCASTS, "data.searchV2.podcasts.items"},
  };
  *found = (StreamFoundList){0};
  for (size_t i = 0; i < sizeof LISTS / sizeof *LISTS; i++) {
    if (!(kinds & LISTS[i].kind)) continue;
    const AzaJson *list = aza_json_path(v, LISTS[i].path);
    if (!aza_json_is(list, AZA_LISTED)) continue;
    AZA_EACH(wrapper, list) {
      StreamFound one;
      if (one_found(arena, wrapper, &one) && !among(found, id_of(&one))) AZA_PUSH(found, one);
    }
  }
  STREAM_KEEP(arena, found);
}

// ---- an artist's page -----------------------------------------------------------------------------------------------------------

// Cut to what Spotify knows of it.
static const char *graph_date(AzaArena *arena, const AzaJson *v) {
  AzaStr iso = aza_json_str(aza_json_get(v, "isoString"));
  AzaStr precision = aza_json_str(aza_json_get(v, "precision"));
  size_t length = aza_same(precision, AZA_STR("DAY")) ? 10 : aza_same(precision, AZA_STR("MONTH")) ? 7 : 4;
  if (iso.length >= length && aza_is_utf8(aza_upto(iso, length))) return aza_put_text(arena, aza_upto(iso, length));
  const AzaJson *year = aza_json_get(v, "year");
  uint64_t n = stream_json_uint(year, UINT64_MAX);
  return n == UINT64_MAX ? "" : aza_put_format(arena, "%llu", n).at;
}

static StreamReleaseKind release_kind(AzaStr type) {
  if (aza_same(type, AZA_STR("SINGLE"))) return STREAM_RELEASE_SINGLE;
  if (aza_same(type, AZA_STR("EP"))) return STREAM_RELEASE_EP;
  if (aza_same(type, AZA_STR("COMPILATION"))) return STREAM_RELEASE_COMPILATION;
  return STREAM_RELEASE_ALBUM;
}

static void add_releases(AzaArena *arena, const AzaJson *list, StreamReleaseList *releases) {
  if (!aza_json_is(list, AZA_LISTED)) return;
  AZA_EACH(group, list) {
    const AzaJson *r = aza_json_path(group, "releases.items.0");
    AzaStr id = aza_json_str(aza_json_get(r, "uri"));
    if (!id.at) continue;
    StreamRelease release = {.kind = release_kind(aza_json_str(aza_json_get(r, "type")))};
    release.date = graph_date(arena, aza_json_get(r, "date"));
    release.item = (StreamItem){
        .id = stream_id_str(id),
        .kind = STREAM_ALBUM,
        .source = STREAM_SPOTIFY,
        .title = stream_json_text(arena, aza_json_get(r, "name")),
        .subtitle = stream_release_subtitle(arena, release.date, release.kind),
        .art = best_source(arena, aza_json_get(r, "coverArt")),
    };
    AZA_PUSH(releases, release);
  }
}

static int newest_first(const void *a, const void *b) {
  return strcmp(((const StreamRelease *)b)->date, ((const StreamRelease *)a)->date);
}

static void read_cities(AzaArena *arena, const AzaJson *list, StreamArtist *about) {
  if (!aza_json_is(list, AZA_LISTED) || !list->count) return;
  StreamCity *cities = AZA_PUTS(arena, StreamCity, list->count);
  AZA_EACH(v, list) {
    const char *city = stream_json_maybe(arena, aza_json_get(v, "city"));
    if (!city) continue;
    cities[about->city_count++] = (StreamCity){
        .city = city,
        .country = stream_json_text(arena, aza_json_get(v, "country")),
        .listeners = stream_json_uint(aza_json_get(v, "numberOfListeners"), 0),
    };
  }
  about->cities = about->city_count ? cities : NULL;
}

static void read_about(AzaArena *arena, const AzaJson *artist, StreamArtist *about) {
  const AzaJson *stats = aza_json_get(artist, "stats");
  AzaStr biography = aza_json_str_at(artist, "profile.biography.text");
  if (aza_trim(biography).length) about->biography = aza_put_text(arena, biography);
  about->header = best_source(arena, aza_json_path(artist, "visuals.headerImage"));
  about->monthly_listeners = stream_json_uint(aza_json_get(stats, "monthlyListeners"), 0);
  about->followers = stream_json_uint(aza_json_get(stats, "followers"), 0);
  about->world_rank = (uint32_t)stream_json_uint(aza_json_get(stats, "worldRank"), 0);
  read_cities(arena, aza_json_path(stats, "topCities.items"), about);
}

bool stream_graph_overview(AzaArena *arena, const AzaJson *v, StreamOverview *overview) {
  *overview = (StreamOverview){0};
  const AzaJson *artist = aza_json_path(v, "data.artistUnion");
  AzaStr id = aza_json_str(aza_json_get(artist, "uri"));
  if (!id.at) return false;
  overview->item = (StreamItem){
      .id = stream_id_str(id),
      .kind = STREAM_ARTIST,
      .source = STREAM_SPOTIFY,
      .title = stream_json_text(arena, aza_json_path(artist, "profile.name")),
      .subtitle = "Artist",
      .art = best_source(arena, aza_json_path(artist, "visuals.avatarImage")),
  };
  read_about(arena, artist, &overview->about);
  const AzaJson *top = aza_json_path(artist, "discography.topTracks.items");
  if (aza_json_is(top, AZA_LISTED)) {
    AZA_EACH(item, top) {
      StreamStreamed song;
      if (graph_track(arena, aza_json_get(item, "track"), &song)) AZA_PUSH(&overview->songs, song);
    }
  }
  add_releases(arena, aza_json_path(artist, "discography.albums.items"), &overview->releases);
  add_releases(arena, aza_json_path(artist, "discography.singles.items"), &overview->releases);
  add_releases(arena, aza_json_path(artist, "discography.compilations.items"), &overview->releases);
  if (overview->releases.count) mergesort(overview->releases.items, overview->releases.count, sizeof *overview->releases.items, newest_first);
  STREAM_KEEP(arena, &overview->songs);
  STREAM_KEEP(arena, &overview->releases);
  return true;
}
