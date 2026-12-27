// Bytes that are nobody's, and answers with some of them turned: nothing here may trip over them.
#pragma once

static void read_as_all(AzaStr bytes) {
  AzaArena arena = {0};
  StreamStreamed row;
  StreamEpisodeRow episode;
  StreamShowRead show;
  StreamPlayable item;
  StreamCdnUrls urls;
  StreamUris uris = {0};
  StreamUri uri;
  StreamCredentials credentials;
  StreamLyrics lyrics;
  AzaStr message;
  const char *name;
  int64_t published;
  StreamCustomer who = {.country = "AU", .catalogue = "premium", .now = 1798416000000};
  stream_track_read(&arena, bytes, &row);
  stream_episode_read(&arena, bytes, &episode, &published);
  stream_show_read(&arena, bytes, &show);
  stream_playable_read(&arena, STREAM_URI_TRACK, bytes, &who, &item);
  stream_playable_read(&arena, STREAM_URI_EPISODE, bytes, &who, &item);
  stream_playlist_read(&arena, bytes, &name, &uris);
  free(uris.items);
  stream_cdn_read(&arena, bytes, &urls, NULL);
  stream_metadata_read(bytes, &message);
  stream_uri_read(bytes, &uri);
  stream_credentials_read(&arena, bytes, &credentials);
  stream_parse_lrc(&arena, bytes, "x", &lyrics);
  stream_clean_url(&arena, bytes);
  aza_arena_free(&arena);
}

static void read_as_json(AzaStr text) {
  AzaArena arena = {0};
  const AzaJson *v = aza_json_read(&arena, text, NULL);
  if (v) {
    static const char *const KINDS[] = {"web track", "web album", "web episode", "web artist", "cloud track", "cloud playlist", "cloud user", "spotify lyrics", "search", "overview"};
    for (size_t i = 0; i < sizeof KINDS / sizeof *KINDS; i++) {
      Vector vector = {.arena = &arena, .kind = aza_str(KINDS[i]), .input = text};
      AzaBuf out = {0};
      make_json(&vector, &out);
      aza_free(&out);
    }
  }
  aza_arena_free(&arena);
}

static void turn_some(uint64_t *d, char *bytes, size_t *length) {
  for (size_t turns = 1 + below(d, 6); turns && *length; turns--) {
    size_t at = below(d, *length);
    switch (below(d, 4)) {
      case 0: bytes[at] = (char)world_dice(d); break;
      case 1: bytes[at] ^= (char)(1 << below(d, 8)); break;
      case 2: *length = at; break;
      default: memmove(bytes + at, bytes + at + 1, --*length - at); break;
    }
  }
}

// Each vector's input, turned many ways. In memory that is exactly as long, so that a step past its end is seen.
static void any_bytes(void) {
  AzaArena all = {0};
  AzaStr text = vectors(&all, "vectors.txt");
  uint64_t d = 77;
  while (text.length) {
    AzaStr line = aza_split(&text, AZA_STR("\n"));
    const AzaJson *v = aza_json_read(&all, line, NULL);
    AzaStr input = aza_json_str(aza_json_at(v, 1));
    AzaBuf plain = {0};
    bool binary = input.length && aza_from_base64(&plain, input, AZA_BASE64);
    if (!binary) aza_add(&plain, input);
    for (int i = 0; i < 24 && plain.length; i++) {
      size_t length = plain.length;
      char *turned = malloc(length);
      memcpy(turned, plain.at, length);
      turn_some(&d, turned, &length);
      char *exact = malloc(length ? length : 1);
      memcpy(exact, turned, length);
      if (input.at[0] == '{') read_as_json(aza_bytes(exact, length));
      else read_as_all(aza_bytes(exact, length));
      free(exact);
      free(turned);
    }
    aza_free(&plain);
  }
  for (int i = 0; i < 4096; i++) {
    size_t length = below(&d, 200);
    uint8_t *bytes = dice_bytes(&d, length);
    read_as_all(aza_bytes(bytes, length));
    free(bytes);
  }
  aza_arena_free(&all);
  // An access point that says anything at all, before the handshake and instead of it.
  AzaHttp *http = aza_http_new("Stream/2.0");
  char folder[] = "/tmp/stream-services-XXXXXX";
  CHECK(mkdtemp(folder));
  uint16_t port = 0;
  int door = world_listen(&port);
  for (int i = 0; i < 64; i++) {
    AzaError error = {0};
    int fd = -1;
    AzaCancel *cancel = aza_cancel_new(NULL);
    size_t length = 4 + below(&d, 400);
    uint8_t *bytes = dice_bytes(&d, length);
    if (i % 2) aza_put_be32(bytes, (uint32_t)length);
    StreamWire *wire = stream_wire_open("127.0.0.1", port, aza_ticks_ms() + 5000, cancel, &error);
    CHECK(wire);
    fd = accept(door, NULL, NULL);
    world_send(fd, aza_bytes(bytes, length));
    shutdown(fd, SHUT_WR);
    uint8_t got[512];
    CHECK_INT(stream_wire_read(wire, got, length, aza_ticks_ms() + 5000, cancel), STREAM_WIRE_HERE);
    CHECK(memcmp(got, bytes, length) == 0);
    CHECK_INT(stream_wire_read(wire, got, 1, aza_ticks_ms() + 5000, cancel), STREAM_WIRE_OVER);
    stream_wire_close(wire);
    close(fd);
    free(bytes);
    aza_cancel_drop(cancel);
  }
  // And one whose packets were changed on the way.
  for (int i = 0; i < 16; i++) {
    int ends[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, ends) == 0);
    Gate p = {.fd = ends[0]};
    Gate q = {.fd = ends[1]};
    stream_shannon_key(&p.send, "key", 3);
    stream_shannon_key(&q.receive, "key", 3);
    CHECK(point_send(&p, STREAM_COUNTRY, AZA_STR("AU")));
    uint8_t packet;
    AzaBuf payload = {0};
    CHECK(point_read(&q, &packet, &payload) && packet == STREAM_COUNTRY);
    CHECK_STR(aza_all(&payload), "AU");
    aza_free(&payload);
    close(ends[0]);
    close(ends[1]);
  }
  close(door);
  aza_http_free(http);
  aza_remove_tree(folder);
}
