// What the Rust core made of the same input: vectors.txt, by c/oracle/services.
#pragma once

typedef struct {
  AzaArena *arena;
  AzaStr kind;
  AzaStr input;
  AzaStr bytes;  // the input, where it's base64
} Vector;

// Calls `made` for every line whose kind begins with `kinds`, and holds what it writes against the Rust's.
static size_t each_vector(const char *kinds, bool binary, void (*made)(Vector *v, AzaBuf *out)) {
  AzaArena all = {0};
  AzaStr text;
  AzaBuf wide = {0};
  if (getenv("STREAM_VECTORS")) {
    CHECK(aza_read_file(&wide, getenv("STREAM_VECTORS"), NULL));
    text = aza_all(&wide);
  } else {
    text = vectors(&all, "vectors.txt");
  }
  size_t count = 0;
  while (text.length) {
    AzaStr line = aza_split(&text, AZA_STR("\n"));
    if (!aza_starts(aza_from(line, 2), aza_str(kinds))) continue;
    AzaArena arena = {0};
    const AzaJson *v = aza_json_read(&arena, line, NULL);
    Vector vector = {.arena = &arena, .kind = aza_json_str(aza_json_at(v, 0)), .input = aza_json_str(aza_json_at(v, 1))};
    AzaBuf bytes = {0};
    if (binary) CHECK(aza_from_base64(&bytes, vector.input, AZA_BASE64));
    vector.bytes = aza_all(&bytes);
    AzaBuf out = {0};
    int before = aza_failures;
    made(&vector, &out);
    CHECK_STR(aza_all(&out), aza_json_str(aza_json_at(v, 2)).at);
    if (aza_failures != before && aza_failures < 40) fprintf(stderr, "  %.*s: %.*s\n", AZA_ARG(vector.kind), AZA_ARG(vector.input));
    aza_free(&out);
    aza_free(&bytes);
    aza_arena_free(&arena);
    count++;
  }
  CHECK(count);
  aza_free(&wide);
  aza_arena_free(&all);
  return count;
}

// ---- primitives ------------------------------------------------------------------------------------------------------

static size_t below(uint64_t *state, size_t n) {
  return world_dice(state) % n;
}

static uint8_t *dice_bytes(uint64_t *state, size_t n) {
  uint8_t *bytes = aza_alloc(n + 1);
  for (size_t i = 0; i < n; i++) bytes[i] = (uint8_t)world_dice(state);
  return bytes;
}

static uint64_t primitive_state = 1;

static void hash_shannon(CC_SHA256_CTX *all) {
  uint64_t *d = &primitive_state;
  for (int k = 0; k < 64; k++) {
    uint8_t *key = dice_bytes(d, 32);
    size_t length = 1 + below(d, 32);
    StreamShannon there;
    StreamShannon back;
    stream_shannon_key(&there, key, length);
    stream_shannon_key(&back, key, length);
    free(key);
    for (uint32_t nonce = 0; nonce < 32; nonce++) {
      size_t size = below(d, 300);
      uint8_t *plain = dice_bytes(d, size);
      uint8_t *bytes = aza_alloc(size + 1);
      memcpy(bytes, plain, size);
      size_t cut = below(d, size + 1);
      cut = (cut | 3) <= size ? cut | 3 : cut & ~(size_t)3;
      stream_shannon_nonce(&there, nonce);
      stream_shannon_encrypt(&there, bytes, cut);
      stream_shannon_encrypt(&there, bytes + cut, size - cut);
      uint8_t mac[8];
      size_t some = 1 + below(d, 7);
      stream_shannon_mac(&there, mac, some);
      CC_SHA256_Update(all, bytes, (CC_LONG)size);
      CC_SHA256_Update(all, mac, (CC_LONG)some);
      stream_shannon_nonce(&back, nonce);
      stream_shannon_decrypt(&back, bytes, size);
      CHECK(memcmp(bytes, plain, size) == 0);
      free(bytes);
      free(plain);
    }
  }
}

static void hash_dh(CC_SHA256_CTX *all) {
  uint64_t *d = &primitive_state;
  for (int i = 0; i < 128; i++) {
    uint8_t *secret = dice_bytes(d, STREAM_DH_SECRET);
    size_t length = 1 + below(d, 96);
    AzaBuf theirs = {0};
    if (i % 8 == 1) aza_add(&theirs, aza_bytes("\0\0", 2));
    if (i % 4 == 0) {
      memset(aza_add_space(&theirs, 96), 0xff, 96);
    } else {
      uint8_t *bytes = dice_bytes(d, length);
      aza_add(&theirs, aza_bytes(bytes, length));
      free(bytes);
    }
    uint8_t number[STREAM_DH];
    stream_dh_public(number, secret);
    AzaStr brief = stream_short_number(number, sizeof number);
    CC_SHA256_Update(all, brief.at, (CC_LONG)brief.length);
    CHECK(stream_dh(number, aza_all(&theirs), secret));
    brief = stream_short_number(number, sizeof number);
    CC_SHA256_Update(all, brief.at, (CC_LONG)brief.length);
    aza_free(&theirs);
    free(secret);
  }
}

static void hash_keys(CC_SHA256_CTX *all) {
  uint64_t *d = &primitive_state;
  for (int i = 0; i < 64; i++) {
    size_t n = 1 + below(d, 200);
    size_t k = below(d, 600);
    uint8_t *shared = dice_bytes(d, n);
    uint8_t *packets = dice_bytes(d, k);
    StreamLineKeys keys;
    stream_line_keys(&keys, aza_bytes(shared, n), aza_bytes(packets, k));
    CC_SHA256_Update(all, keys.answer, sizeof keys.answer);
    CC_SHA256_Update(all, keys.send, sizeof keys.send);
    CC_SHA256_Update(all, keys.receive, sizeof keys.receive);
    free(shared);
    free(packets);
  }
}

static void hash_hashcash(CC_SHA256_CTX *all) {
  uint64_t *d = &primitive_state;
  for (int i = 0; i < 64; i++) {
    size_t n = below(d, 40);
    size_t k = below(d, 40);
    uint8_t *context = dice_bytes(d, n);
    uint8_t *prefix = dice_bytes(d, k);
    uint8_t suffix[16];
    CHECK_INT(stream_hashcash(aza_bytes(context, n), aza_bytes(prefix, k), i % 12, suffix, NULL), STREAM_SOLVED);
    CC_SHA256_Update(all, suffix, sizeof suffix);
    free(context);
    free(prefix);
  }
}

static void make_hash(Vector *v, AzaBuf *out) {
  CC_SHA256_CTX all;
  CC_SHA256_Init(&all);
  if (aza_same(v->kind, AZA_STR("shannon"))) hash_shannon(&all);
  if (aza_same(v->kind, AZA_STR("dh"))) hash_dh(&all);
  if (aza_same(v->kind, AZA_STR("keys"))) hash_keys(&all);
  if (aza_same(v->kind, AZA_STR("hashcash"))) hash_hashcash(&all);
  uint8_t digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256_Final(digest, &all);
  aza_add_hex(out, aza_bytes(digest, sizeof digest));
}

static void primitives(void) {
  // One goes on with the dice where the other left off.
  primitive_state = 1;
  each_vector("shannon", false, make_hash);
  each_vector("dh", false, make_hash);
  each_vector("keys", false, make_hash);
  each_vector("hashcash", false, make_hash);
  uint8_t out[STREAM_DH];
  uint8_t secret[STREAM_DH_SECRET] = {1};
  uint8_t longer[STREAM_DH + 1] = {1};
  CHECK(!stream_dh(out, aza_bytes(longer, sizeof longer), secret));
  CHECK(stream_dh(out, AZA_STR(""), secret));
  CHECK_INT(stream_short_number(out, sizeof out).length, 0);
  AzaBuf sign = world_sign(AZA_STR("said"));
  CHECK(stream_rsa_signed(WORLD_PUBLIC, AZA_STR("said"), aza_all(&sign)));
  CHECK(!stream_rsa_signed(WORLD_PUBLIC, AZA_STR("Said"), aza_all(&sign)));
  sign.at[7] ^= 1;
  CHECK(!stream_rsa_signed(WORLD_PUBLIC, AZA_STR("said"), aza_all(&sign)));
  CHECK(!stream_rsa_signed(WORLD_PUBLIC, AZA_STR("said"), AZA_STR("")));
  aza_free(&sign);
  AzaCancel *cancel = aza_cancel_new(NULL);
  aza_cancel(cancel);
  uint8_t suffix[16];
  CHECK_INT(stream_hashcash(AZA_STR(""), AZA_STR(""), 60, suffix, cancel), STREAM_UNWANTED);
  aza_cancel_drop(cancel);
}

// ---- ids and credentials ------------------------------------------------------------------------------------------------

static void make_uri(Vector *v, AzaBuf *out) {
  StreamUri uri;
  char text[64];
  if (!stream_uri_read(v->input, &uri)) return aza_add_text(out, "none");
  stream_uri_text(&uri, text);
  aza_add_text(out, uri.kind == STREAM_URI_OTHER ? "other" : text);
}

static void make_credentials(Vector *v, AzaBuf *out) {
  StreamCredentials credentials;
  if (stream_credentials_read(v->arena, v->input, &credentials)) stream_credentials_write(out, &credentials);
  else aza_add_text(out, "none");
}

static void ids_and_credentials(void) {
  each_vector("uri", false, make_uri);
  each_vector("credentials", false, make_credentials);
}

// ---- protocol buffers -------------------------------------------------------------------------------------------------------

static void make_track(Vector *v, AzaBuf *out) {
  StreamStreamed row;
  CHECK(stream_track_read(v->arena, v->bytes, &row));
  tell_row(&(AzaJsonOut){.buf = out}, &row);
}

static void make_episode(Vector *v, AzaBuf *out) {
  StreamEpisodeRow row;
  int64_t published = 0;
  CHECK(stream_episode_read(v->arena, v->bytes, &row, &published));
  AzaJsonOut json = {.buf = out};
  aza_json_open_list(&json);
  tell_episode(&json, &row);
  aza_json_put_int(&json, published);
  aza_json_close_list(&json);
}

static void put_uri(AzaJsonOut *json, StreamUriKind kind, const uint8_t id[16]) {
  StreamUri uri = {.kind = kind};
  char text[64];
  memcpy(uri.id, id, 16);
  stream_uri_text(&uri, text);
  aza_json_put_text(json, text);
}

static void make_playable(Vector *v, AzaBuf *out) {
  // Whatever is out by now, and won't be for long.
  StreamCustomer who = {.country = "AU", .catalogue = "premium", .now = 1798416000000};
  StreamPlayable item;
  bool song = aza_ends(v->kind, AZA_STR("track"));
  CHECK(stream_playable_read(v->arena, song ? STREAM_URI_TRACK : STREAM_URI_EPISODE, v->bytes, &who, &item));
  AzaJsonOut json = {.buf = out};
  aza_json_open(&json);
  aza_json_key(&json, "available");
  aza_json_put_bool(&json, item.available);
  aza_json_key(&json, "ms");
  aza_json_put_int(&json, item.duration);
  aza_json_key(&json, "files");
  aza_json_open_list(&json);
  for (int i = 0; i < STREAM_FORMATS; i++) {
    if (!item.has[i]) continue;
    AzaBuf hex = world_hex(aza_bytes(item.files[i].bytes, 20));
    aza_json_open_list(&json);
    aza_json_put_int(&json, i);
    aza_json_put_str(&json, aza_all(&hex));
    aza_json_close_list(&json);
    aza_free(&hex);
  }
  aza_json_close_list(&json);
  aza_json_key(&json, "any");
  aza_json_put_bool(&json, item.file_count > 0);
  aza_json_key(&json, "others");
  aza_json_open_list(&json);
  for (size_t i = 0; i < item.other_count; i++) put_uri(&json, STREAM_URI_TRACK, item.others[i]);
  aza_json_close_list(&json);
  aza_json_key(&json, "explicit");
  aza_json_put_bool(&json, item.explicit_words);
  aza_json_close(&json);
}

static void make_show(Vector *v, AzaBuf *out) {
  StreamShowRead show;
  CHECK(stream_show_read(v->arena, v->bytes, &show));
  AzaJsonOut json = {.buf = out};
  aza_json_open_list(&json);
  aza_json_put_text(&json, show.name);
  aza_json_put_text(&json, show.description);
  aza_json_put_text(&json, show.publisher);
  aza_json_put_text(&json, show.art);
  aza_json_open_list(&json);
  for (size_t i = 0; i < show.episode_count; i++) put_uri(&json, STREAM_URI_EPISODE, show.episodes[i]);
  aza_json_close_list(&json);
  aza_json_close_list(&json);
}

static void make_playlist(Vector *v, AzaBuf *out) {
  const char *name;
  StreamUris uris = {0};
  CHECK(stream_playlist_read(v->arena, v->bytes, &name, &uris));
  AzaJsonOut json = {.buf = out};
  aza_json_open_list(&json);
  aza_json_put_text(&json, name);
  aza_json_open_list(&json);
  for (size_t i = 0; i < uris.count; i++) {
    if (uris.items[i].kind == STREAM_URI_TRACK) put_uri(&json, STREAM_URI_TRACK, uris.items[i].id);
  }
  aza_json_close_list(&json);
  aza_json_close_list(&json);
  free(uris.items);
}

static void found_in_protobuf(void) {
  each_vector("track", true, make_track);
  each_vector("episode", true, make_episode);
  each_vector("playable", true, make_playable);
  each_vector("show", true, make_show);
  each_vector("playlist", true, make_playlist);
}

static void make_cdn(Vector *v, AzaBuf *out) {
  StreamCdnUrls urls;
  if (!stream_cdn_read(v->arena, v->bytes, &urls, NULL)) return aza_add_text(out, "none");
  AzaJsonOut json = {.buf = out};
  aza_json_open_list(&json);
  for (size_t i = 0; i < urls.count; i++) {
    aza_json_open_list(&json);
    aza_json_put_text(&json, urls.items[i].url);
    if (urls.items[i].until == INT64_MAX) aza_json_put_null(&json);
    else aza_json_put_int(&json, urls.items[i].until);
    aza_json_close_list(&json);
  }
  aza_json_close_list(&json);
}

static int64_t wait_for(const char *name, const char *value) {
  AzaHeader header = {name, value};
  return stream_retry_after(&(AzaAnswer){.headers = &header, .header_count = 1});
}

static void cdn_addresses(void) {
  each_vector("cdn", true, make_cdn);
  CHECK_INT(wait_for("retry-after", "3"), 3000);
  CHECK_INT(wait_for("retry-after", "10"), 10000);
  CHECK_INT(wait_for("retry-after", "11"), -1);
  CHECK_INT(wait_for("retry-after", "-1"), -1);
  CHECK_INT(wait_for("retry-after", "soon"), -1);
  CHECK_INT(wait_for("other", "1"), -1);
  char text[64];
  int64_t now = aza_now_ms();
  snprintf(text, sizeof text, "%lld", now + 5000);
  CHECK(llabs(wait_for("fastly-ratelimit-reset", text) - 5000) < 500);
  time_t then = (time_t)(now / 1000 + 6);
  struct tm parts;
  gmtime_r(&then, &parts);
  strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S.500Z", &parts);
  CHECK(llabs(wait_for("x-ratelimit-next", text) - 6000) < 1200);
  strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%S+00:00", &parts);
  CHECK(llabs(wait_for("x-ratelimit-next", text) - 5500) < 1200);
  CHECK_INT(wait_for("x-ratelimit-next", "2019-01-01T00:00:00Z") < 0, 1);
  CHECK_INT(wait_for("x-ratelimit-next", "tomorrow"), -1);
}

// ---- JSON --------------------------------------------------------------------------------------------------------------------------

static void make_album(AzaArena *arena, const AzaJson *v, AzaJsonOut *out, AzaBuf *buf) {
  StreamItem item;
  StreamRelease release;
  if (!stream_web_album(arena, v, &item)) return aza_add_text(buf, "none");
  aza_json_open_list(out);
  tell_item(out, &item);
  aza_json_put_uint(out, stream_web_year(v));
  if (stream_web_release(arena, v, &release)) tell_release(out, &release);
  else aza_json_put_null(out);
  aza_json_close_list(out);
}

static void make_search(AzaArena *arena, const AzaJson *v, AzaJsonOut *out) {
  StreamFoundList found;
  stream_graph_found(arena, v, 63, &found);
  aza_json_open_list(out);
  for (size_t i = 0; i < found.count; i++) {
    if (found.items[i].is_song) tell_row(out, &found.items[i].song);
    else tell_item(out, &found.items[i].item);
  }
  aza_json_close_list(out);
}

static void make_json(Vector *vector, AzaBuf *buf) {
  static bool (*const ITEMS[])(AzaArena *, const AzaJson *, StreamItem *) = {stream_web_artist, stream_web_playlist, stream_web_show, stream_cloud_playlist, stream_cloud_user};
  static const char *const NAMES[] = {"web artist", "web playlist", "web show", "cloud playlist", "cloud user"};
  AzaArena *arena = vector->arena;
  const AzaJson *v = aza_json_read(arena, vector->input, NULL);
  const AzaJson *fallback = aza_json_read(arena, AZA_STR("{\"name\":\"Fallback\",\"uri\":\"spotify:album:f\"}"), NULL);
  StreamItem show = {.id = stream_id("spotify:show:s"), .title = "The Show", .art = "art"};
  AzaJsonOut out = {.buf = buf};
  AzaStr kind = vector->kind;
  StreamItem item;
  StreamStreamed row;
  StreamEpisodeRow episode;
  StreamLyrics lyrics;
  StreamOverview overview;
  for (int i = 0; i < 5; i++) {
    if (aza_same(kind, aza_str(NAMES[i])) && ITEMS[i](arena, v, &item)) tell_item(&out, &item);
  }
  if (aza_same(kind, AZA_STR("web track")) && stream_web_track(arena, v, fallback, &row)) tell_row(&out, &row);
  if (aza_same(kind, AZA_STR("cloud track")) && stream_cloud_track(arena, v, &row)) tell_row(&out, &row);
  if (aza_same(kind, AZA_STR("web album"))) make_album(arena, v, &out, buf);
  if (aza_same(kind, AZA_STR("web episode")) && stream_web_episode(arena, v, &show, &episode)) tell_episode(&out, &episode);
  if (aza_same(kind, AZA_STR("spotify lyrics")) && stream_lyrics_of_spotify(arena, v, &lyrics)) tell_lyrics(&out, &lyrics);
  if (aza_same(kind, AZA_STR("search"))) make_search(arena, v, &out);
  if (aza_same(kind, AZA_STR("overview")) && stream_graph_overview(arena, v, &overview)) tell_overview(&out, &overview);
  if (!buf->length) aza_add_text(buf, "none");
}

static void found_in_json(void) {
  each_vector("web ", false, make_json);
  each_vector("cloud ", false, make_json);
  each_vector("search", false, make_json);
  each_vector("overview", false, make_json);
}

// ---- lyrics ----------------------------------------------------------------------------------------------------------------------------

static void make_lrc(Vector *v, AzaBuf *out) {
  StreamLyrics lyrics;
  if (stream_parse_lrc(v->arena, v->input, "Embedded", &lyrics)) tell_lyrics(&(AzaJsonOut){.buf = out}, &lyrics);
  else aza_add_text(out, "none");
}

static void lyrics_of_all_kinds(void) {
  each_vector("lrc", false, make_lrc);
  each_vector("spotify lyrics", false, make_json);
  AzaArena arena = {0};
  StreamLyrics timed;
  // A letter of several bytes behind a `<`.
  CHECK(stream_parse_lrc(&arena, AZA_STR("[00:01.00]é<00:01.50>日<本 語"), "LRC file", &timed));
  CHECK_STR(aza_str(timed.lines[0].text), "é日<本 語");
  CHECK_INT(timed.lines[0].word_count, 1);
  CHECK_STR(aza_str(timed.lines[0].words[0].text), "日<本 語");
  StreamLyrics lines = {.sync = STREAM_LINES};
  StreamLyrics more = {.sync = STREAM_LINES};
  StreamLyrics plain = {.sync = STREAM_UNSYNCED};
  CHECK(stream_best_lyrics((const StreamLyrics *[]){NULL, &plain, &lines, &more, NULL}, 5) == &more);
  CHECK(stream_best_lyrics((const StreamLyrics *[]){&timed, &lines}, 2) == &timed);
  CHECK(!stream_best_lyrics((const StreamLyrics *[]){NULL}, 1));
  aza_arena_free(&arena);
}
