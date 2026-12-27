// What was found, as text: to hold against what the Rust core found.
#pragma once

static void tell_id(AzaJsonOut *out, const char *key, StreamId id) {
  aza_json_key(out, key);
  aza_json_put_str(out, id ? stream_str(id) : AZA_NONE);
}

static void tell_text(AzaJsonOut *out, const char *key, const char *text) {
  aza_json_key(out, key);
  aza_json_put_text(out, text);
}

static void tell_uint(AzaJsonOut *out, const char *key, uint64_t n) {
  aza_json_key(out, key);
  aza_json_put_uint(out, n);
}

static void tell_row(AzaJsonOut *out, const StreamStreamed *row) {
  aza_json_open(out);
  tell_id(out, "id", row->id);
  tell_text(out, "title", row->title);
  tell_text(out, "artist", row->artist);
  tell_id(out, "artist_id", row->artist_id);
  aza_json_key(out, "artists");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < row->artist_count; i++) {
    aza_json_put_str(out, stream_str(row->artists[i].id));
    aza_json_put_text(out, row->artists[i].name);
  }
  aza_json_close_list(out);
  tell_text(out, "album", row->album);
  tell_id(out, "album_id", row->album_id);
  tell_text(out, "art", row->art);
  tell_uint(out, "ms", row->duration_ms);
  tell_uint(out, "track", row->track_number);
  tell_uint(out, "disc", row->disc_number);
  tell_text(out, "isrc", row->isrc);
  aza_json_close(out);
}

static void tell_rows(AzaJsonOut *out, const StreamStreamedList *rows) {
  aza_json_open_list(out);
  for (size_t i = 0; i < rows->count; i++) tell_row(out, &rows->items[i]);
  aza_json_close_list(out);
}

static void tell_item(AzaJsonOut *out, const StreamItem *item) {
  static const char *const KINDS[] = {"Track", "Album", "Artist", "Playlist", "Show"};
  aza_json_open(out);
  tell_id(out, "id", item->id);
  tell_text(out, "kind", KINDS[item->kind]);
  tell_text(out, "title", item->title);
  tell_text(out, "subtitle", item->subtitle);
  tell_text(out, "art", item->art);
  aza_json_close(out);
}

static void tell_episode(AzaJsonOut *out, const StreamEpisodeRow *row) {
  aza_json_open(out);
  aza_json_key(out, "row");
  tell_row(out, &row->row);
  tell_text(out, "released", row->released);
  tell_text(out, "description", row->description);
  aza_json_key(out, "left");
  if (row->has_left) {
    aza_json_open_list(out);
    aza_json_put_uint(out, row->left_ms);
    aza_json_put_bool(out, row->played);
    aza_json_close_list(out);
  } else {
    aza_json_put_null(out);
  }
  aza_json_close(out);
}

static void tell_release(AzaJsonOut *out, const StreamRelease *release) {
  static const char *const KINDS[] = {"Album", "Single", "Ep", "Compilation"};
  aza_json_open(out);
  aza_json_key(out, "item");
  tell_item(out, &release->item);
  tell_text(out, "kind", KINDS[release->kind]);
  tell_text(out, "date", release->date);
  aza_json_close(out);
}

static void tell_lyrics(AzaJsonOut *out, const StreamLyrics *lyrics) {
  aza_json_open(out);
  tell_uint(out, "sync", lyrics->sync);
  tell_text(out, "source", lyrics->source);
  aza_json_key(out, "lines");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < lyrics->line_count; i++) {
    const StreamLyricLine *line = &lyrics->lines[i];
    aza_json_open_list(out);
    if (line->start_ms < 0) aza_json_put_null(out);
    else aza_json_put_int(out, line->start_ms);
    aza_json_put_text(out, line->text);
    for (uint32_t k = 0; k < line->word_count; k++) {
      aza_json_put_uint(out, line->words[k].start_ms);
      aza_json_put_text(out, line->words[k].text);
    }
    aza_json_close_list(out);
  }
  aza_json_close_list(out);
  aza_json_close(out);
}

static void tell_overview(AzaJsonOut *out, const StreamOverview *o) {
  aza_json_open(out);
  aza_json_key(out, "item");
  tell_item(out, &o->item);
  tell_text(out, "biography", o->about.biography);
  tell_text(out, "header", o->about.header);
  tell_uint(out, "monthly", o->about.monthly_listeners);
  tell_uint(out, "followers", o->about.followers);
  tell_uint(out, "rank", o->about.world_rank);
  aza_json_key(out, "cities");
  aza_json_open_list(out);
  for (uint32_t i = 0; i < o->about.city_count; i++) {
    aza_json_put_text(out, o->about.cities[i].city);
    aza_json_put_text(out, o->about.cities[i].country);
    aza_json_put_uint(out, o->about.cities[i].listeners);
  }
  aza_json_close_list(out);
  aza_json_key(out, "songs");
  tell_rows(out, &o->songs);
  aza_json_key(out, "releases");
  aza_json_open_list(out);
  for (size_t i = 0; i < o->releases.count; i++) tell_release(out, &o->releases.items[i]);
  aza_json_close_list(out);
  aza_json_close(out);
}
