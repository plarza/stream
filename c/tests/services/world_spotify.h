// Spotify's servers: where the others are, tokens, songs and their audio, its Web API.
#pragma once

static const char *const WORLD_CHALLENGE = "a challenge";

// The message with another text at the end of a path of fields, everything else as it was and where it was.
static AzaBuf with_text(AzaStr message, const uint32_t *path, size_t deep, const char *text) {
  AzaBuf all = {0};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    uint32_t field = p.tag >> 3;
    if (!(p.tag & 7)) {
      stream_put_number(&all, field, p.number);
    } else if (field != path[0]) {
      stream_put_bytes(&all, field, p.bytes);
    } else if (deep == 1) {
      stream_put_bytes(&all, field, aza_str(text));
    } else {
      AzaBuf inside = with_text(p.bytes, path + 1, deep - 1, text);
      stream_put_message(&all, field, &inside);
    }
  }
  return all;
}

// A request without what is another each time.
static void say_request(Asked *a) {
  AzaBuf line = {0};
  AzaStr body = a->body;
  AzaBuf changed = {0};
  bool names_system = asks(a, "POST", "/client-token");
  if (names_system) {
    // Which macOS this is.
    changed = with_text(body, (uint32_t[]){2, 3, 1, 3, 1}, 5, "VERSION");
    body = aza_all(&changed);
  }
  aza_add_format(&line, "%.*s %.*s", AZA_ARG(a->method), AZA_ARG(a->path));
  AzaStr query = a->query;
  while (query.at) {
    AzaStr pair = aza_split(&query, AZA_STR("&"));
    if (aza_starts(pair, AZA_STR("salt="))) pair = AZA_STR("salt");
    aza_add_format(&line, " %.*s", AZA_ARG(pair));
  }
  static const char *const HEADERS[] = {"authorization", "client-token", "accept", "content-type", "app-platform", "content-length", "user-agent"};
  for (size_t i = 0; i < sizeof HEADERS / sizeof *HEADERS; i++) {
    AzaStr value = asked_header(a, HEADERS[i]);
    // Some clients say that there's no body, which is so.
    // Only Spotify's own servers are told what this isn't.
    if (i == 6 && aza_starts(a->path, AZA_STR("/api/"))) continue;
    if (i == 5 && (names_system || (aza_same(value, AZA_STR("0")) && aza_same(a->method, AZA_STR("GET"))))) continue;
    if (value.length && !aza_same(value, AZA_STR("*/*"))) aza_add_format(&line, " %s:%.*s", HEADERS[i], AZA_ARG(value));
  }
  if (body.length) {
    AzaBuf hex = world_hex(body);
    aza_add_format(&line, " %s", hex.at);
    aza_free(&hex);
  }
  aza_free(&changed);
  world_say(a->world, "%s", line.at);
  aza_free(&line);
}

static bool world_solved(AzaStr context, AzaStr prefix, AzaStr suffix, int zeros) {
  uint8_t digest[20];
  CC_SHA1(context.at, (CC_LONG)context.length, digest);
  uint64_t target = aza_be64(digest + 12);
  if (suffix.length != 16 || aza_be64(suffix.at) != target + aza_be64(suffix.at + 8)) return false;
  AzaBuf all = {0};
  aza_add(&all, prefix);
  aza_add(&all, suffix);
  CC_SHA1(all.at, (CC_LONG)all.length, digest);
  aza_free(&all);
  return (aza_be64(digest + 12) & ((1ull << zeros) - 1)) == 0;
}

static void answer_client_token(Asked *a) {
  AzaBuf message = {0};
  uint64_t kind = 0;
  world_field(a->body, STREAM_NUMBER(1), &kind);
  AzaStr answers = world_field(a->body, STREAM_BYTES(3), NULL);
  AzaStr hex = world_field(world_field(world_field(answers, STREAM_BYTES(2), NULL), STREAM_BYTES(4), NULL), STREAM_BYTES(1), NULL);
  uint8_t suffix[16] = {0};
  bool solved = kind == 2 && aza_from_hex(hex, suffix, 16) && world_solved(AZA_STR(""), AZA_STR("\xab\xcd\xef"), aza_bytes(suffix, 16), 10);
  if (kind == 2) {
    world_say(a->world, "client token challenge %s for \"%.*s\"", solved ? "solved" : "failed", AZA_ARG(world_field(answers, STREAM_BYTES(1), NULL)));
  } else {
    say_request(a);
  }
  if (solved) {
    AzaBuf granted = {0};
    stream_put_bytes(&granted, 1, AZA_STR("a-client-token"));
    stream_put_number(&granted, 2, 1209600);
    stream_put_number(&granted, 3, 1209600);
    stream_put_number(&message, 1, 1);
    stream_put_message(&message, 2, &granted);
  } else {
    AzaBuf cash = {0};
    stream_put_number(&cash, 1, 10);
    stream_put_bytes(&cash, 2, AZA_STR("abCDef"));
    AzaBuf challenge = {0};
    stream_put_number(&challenge, 1, 3);
    stream_put_message(&challenge, 4, &cash);
    AzaBuf challenges = {0};
    stream_put_bytes(&challenges, 1, AZA_STR("a state"));
    stream_put_message(&challenges, 2, &challenge);
    stream_put_number(&message, 1, 2);
    stream_put_message(&message, 3, &challenges);
  }
  reply_with(a, 200, "", aza_all(&message));
  aza_free(&message);
}

static void answer_login5(Asked *a) {
  AzaBuf message = {0};
  AzaStr context = world_field(a->body, STREAM_BYTES(2), NULL);
  AzaStr solution = world_field(world_field(world_field(a->body, STREAM_BYTES(3), NULL), STREAM_BYTES(1), NULL), STREAM_BYTES(1), NULL);
  AzaStr saved = world_field(a->body, STREAM_BYTES(100), NULL);
  bool known = aza_same(world_field(saved, STREAM_BYTES(2), NULL), AZA_STR("\1saved\0blob")) && aza_same(asked_header(a, "client-token"), AZA_STR("a-client-token"));
  bool solved = world_solved(aza_str(WORLD_CHALLENGE), AZA_STR("prefix"), world_field(solution, STREAM_BYTES(1), NULL), 9) && aza_same(context, aza_str(WORLD_CHALLENGE));
  if (solution.length) world_say(a->world, "login5 challenge %s, %s", solved ? "solved" : "failed", known ? "known" : "unknown");
  else say_request(a);
  if (solved && known) {
    AzaBuf ok = {0};
    stream_put_bytes(&ok, 1, AZA_STR("aiden"));
    stream_put_bytes(&ok, 2, AZA_STR("an-access-token"));
    stream_put_bytes(&ok, 3, AZA_STR("\1saved\0blob"));
    stream_put_number(&ok, 4, 3600);
    stream_put_message(&message, 1, &ok);
  } else {
    AzaBuf cash = {0};
    stream_put_bytes(&cash, 1, AZA_STR("prefix"));
    stream_put_number(&cash, 2, 9);
    AzaBuf challenge = {0};
    stream_put_message(&challenge, 1, &cash);
    AzaBuf challenges = {0};
    stream_put_message(&challenges, 1, &challenge);
    stream_put_message(&message, 3, &challenges);
    stream_put_bytes(&message, 5, aza_str(WORLD_CHALLENGE));
  }
  reply_with(a, 200, "", aza_all(&message));
  aza_free(&message);
}

static bool number_in(AzaStr id, uint32_t *number) {
  uint8_t gid[16];
  if (!stream_from_base62(id, gid) || gid[0] != 7) return false;
  *number = aza_be32(gid + 12);
  return true;
}

static void answer_metadata(Asked *a) {
  AzaStr entity = world_field(a->body, STREAM_BYTES(2), NULL);
  AzaStr uri = world_field(entity, STREAM_BYTES(1), NULL);
  uint64_t kind = 0;
  world_field(world_field(entity, STREAM_BYTES(2), NULL), STREAM_NUMBER(1), &kind);
  AzaStr id = stream_id_rest(uri);
  uint32_t number = 0;
  if (!number_in(id, &number) || number == 9999) return reply_status(a, 404);
  AzaBuf thing = {0};
  if (kind == 10) world_track(&thing, number);
  if (kind == 11) world_show(&thing, number);
  if (kind == 12) world_episode(&thing, number);
  AzaBuf any = {0};
  stream_put_bytes(&any, 1, AZA_STR("type.googleapis.com/spotify.metadata.Track"));
  stream_put_message(&any, 2, &thing);
  AzaBuf data = {0};
  stream_put_bytes(&data, 2, uri);
  stream_put_message(&data, 3, &any);
  AzaBuf array = {0};
  stream_put_number(&array, 2, kind);
  stream_put_message(&array, 3, &data);
  AzaBuf message = {0};
  stream_put_message(&message, 2, &array);
  reply_with(a, 200, "", aza_all(&message));
  aza_free(&message);
}

static void answer_storage(Asked *a, AzaStr file) {
  AzaBuf message = {0};
  AzaBuf url = {0};
  stream_put_number(&message, 1, 0);
  // The first is a server that isn't there, the last out of date.
  aza_add_format(&url, "http://127.0.0.1:9/cdn/%.*s?verify=%lld-abc%%2F", AZA_ARG(file), a->world->expiry);
  stream_put_bytes(&message, 2, aza_all(&url));
  aza_clear(&url);
  aza_add_format(&url, "%s/cdn/%.*s?__token__=exp=%lld~hmac=00ff", a->world->base, AZA_ARG(file), a->world->expiry);
  stream_put_bytes(&message, 2, aza_all(&url));
  aza_clear(&url);
  aza_add_format(&url, "%s/cdn/%.*s?1000000000_abc", a->world->base, AZA_ARG(file));
  stream_put_bytes(&message, 2, aza_all(&url));
  aza_free(&url);
  stream_put_bytes(&message, 4, AZA_STR("\1"));
  reply_with(a, 200, "", aza_all(&message));
  aza_free(&message);
}

static void send_slowly(Asked *a, AzaStr bytes) {
  while (bytes.length) {
    if (a->world->slow_ms) aza_sleep(NULL, a->world->slow_ms);
    if (a->world->closing || !world_send(a->fd, aza_upto(bytes, 1 << 14))) return;
    bytes = aza_from(bytes, 1 << 14);
  }
}

static void answer_cdn(Asked *a, AzaStr name) {
  World *w = a->world;
  uint8_t file[20];
  AzaStr range = asked_header(a, "range");
  world_say(w, "cdn %.*s", AZA_ARG(range));
  if (world_uses(&w->busy_429)) return reply_with(a, 429, "Retry-After: 0\r\n", AZA_STR(""));
  if (world_uses(&w->expired)) return reply_status(a, 403);
  if (!aza_from_hex(name, file, 20) || !aza_starts(range, AZA_STR("bytes="))) return reply_status(a, 400);
  range = aza_from(range, 6);
  uint64_t from = 0;
  uint64_t to = 0;
  aza_uint(aza_split(&range, AZA_STR("-")), &from);
  aza_uint(range, &to);
  if (from >= WORLD_AUDIO) return reply_status(a, 416);
  if (to >= WORLD_AUDIO) to = WORLD_AUDIO - 1;
  uint8_t *bytes = aza_alloc(WORLD_AUDIO);
  uint32_t format = file[1];
  world_audio(aza_be32(file + 16), format, bytes);
  if (format != 6) world_encrypt(file, bytes);
  AzaBuf head = {0};
  aza_add_format(&head, "HTTP/1.1 206 X\r\nContent-Range: bytes %llu-%llu/%d\r\nContent-Length: %llu\r\nConnection: close\r\n\r\n", from, to, WORLD_AUDIO, to - from + 1);
  world_send(a->fd, aza_all(&head));
  aza_free(&head);
  AzaStr part = aza_bytes(bytes + from, (size_t)(to - from + 1));
  if (world_uses(&w->broken)) part = aza_upto(part, part.length / 2);
  send_slowly(a, part);
  free(bytes);
}

static void answer_follow_on(Asked *a) {
  AzaBuf json = {0};
  char uri[64];
  aza_add_text(&json, "{\"uri\":\"x\",\"pages\":[{\"tracks\":[");
  world_uri("track", 100, uri);  // heard lately
  aza_add_format(&json, "{\"uri\":\"%s\",\"uid\":\"u\"}", uri);
  world_uri("track", 101, uri);
  aza_add_format(&json, ",{\"uri\":\"%s\"},{\"uri\":\"%s\"},{\"uri\":\"spotify:delimiter\"}]},", uri, uri);
  aza_add_text(&json, "{\"pageUrl\":\"hm://context-resolve/v1/spotify:station:x\"},{\"tracks\":[");
  for (uint32_t i = 0; i < 40; i++) {
    world_uri("track", 200 + i, uri);
    aza_add_format(&json, "%s{\"uri\":\"%s\"}", i ? "," : "", uri);
  }
  aza_add_text(&json, "]}]}");
  reply(a, json.at);
  aza_free(&json);
}

static void answer_link(Asked *a) {
  char uri[64];
  world_uri("track", 102, uri);
  reply(a, aza_put_format(&a->arena, "{\"pages\":[{\"tracks\":[{\"uri\":\"%s\",\"metadata\":{\"a\":\"b\"}}]}]}", uri).at);
}

// ---- its Web API -----------------------------------------------------------------------------------------------------------

static void answer_tokens(Asked *a) {
  World *w = a->world;
  world_say(w, "tokens %.*s", AZA_ARG(a->body));
  AzaStr kind = asked_value(a, a->body, "grant_type");
  AzaStr refresh = asked_value(a, a->body, "refresh_token");
  if (aza_same(refresh, AZA_STR("revoked"))) return reply_with(a, 400, "", AZA_STR("{\"error\":\"invalid_grant\"}"));
  pthread_mutex_lock(&w->lock);
  uint32_t number = ++w->token_number;
  pthread_mutex_unlock(&w->lock);
  bool first = aza_same(kind, AZA_STR("authorization_code"));
  reply(a, aza_put_format(&a->arena, "{\"access_token\":\"token%u\",\"expires_in\":3600%s}", number, first ? ",\"refresh_token\":\"again\"" : "").at);
}

static void answer_web(Asked *a, AzaStr path) {
  World *w = a->world;
  say_request(a);
  if (world_uses(&w->busy_429)) return reply_with(a, 429, "Retry-After: 0\r\n", AZA_STR("{}"));
  if (world_uses(&w->old_token)) return reply_status(a, 401);
  if (aza_same(path, AZA_STR("/me"))) return reply(a, "{\"id\":\"aiden\"}");
  if (aza_same(path, AZA_STR("/nothing"))) return reply_with(a, 200, "", AZA_STR(""));
  if (aza_same(path, AZA_STR("/secret"))) return reply_status(a, 403);
  if (aza_same(path, AZA_STR("/broken"))) return reply_with(a, 200, "", AZA_STR("{\"half"));
  if (aza_same(path, AZA_STR("/me/following"))) return reply(a, "{\"artists\":{\"items\":[1,2],\"next\":null}}");
  if (aza_same(path, AZA_STR("/me/tracks"))) {
    AzaStr offset = asked_value(a, a->query, "offset");
    uint64_t at = 0;
    aza_uint(offset, &at);
    AzaStr next = at < 40 ? aza_put_format(&a->arena, "\"%s/api/me/tracks?limit=20&offset=%llu\"", w->base, at + 20) : AZA_STR("null");
    AzaBuf items = {0};
    for (uint64_t i = at; i < at + 20; i++) aza_add_format(&items, "%s%llu", i > at ? "," : "", i);
    reply(a, aza_put_format(&a->arena, "{\"items\":[%s],\"next\":%s}", items.at, next.at).at);
    aza_free(&items);
    return;
  }
  reply_status(a, 404);
}

static bool world_spotify(Asked *a) {
  AzaStr rest;
  World *w = a->world;
  if (asks(a, "GET", "/resolve/")) {
    say_request(a);
    reply(a, aza_put_format(&a->arena, "{\"accesspoint\":[\"127.0.0.1:%u\",\"127.0.0.1:%u\"],\"dealer\":[\"127.0.0.1:1\"],\"spclient\":[\"127.0.0.1:%u\",\"127.0.0.1:%u\"]}",
                            w->point_port, w->point_port, w->http_port, w->http_port).at);
    return true;
  }
  if (asks(a, "POST", "/client-token")) return answer_client_token(a), true;
  if (asks(a, "POST", "/login5")) return answer_login5(a), true;
  if (asks(a, "POST", "/partner")) {
    say_request(a);
    bool empty = aza_find(a->body, AZA_STR("nothing")) >= 0;
    reply(a, empty ? "{\"data\":null}" : "{\"data\":{\"searchV2\":{}},\"extensions\":{}}");
    return true;
  }
  if (asks_under(a, "/cdn/f1", &rest)) return answer_cdn(a, aza_from(a->path, 5)), true;
  if (asks(a, "POST", "/accounts/api/token")) return answer_tokens(a), true;
  if (asks_under(a, "/api/", &rest)) return answer_web(a, aza_from(a->path, 4)), true;

  // From here on they are the API servers.
  bool ours = asks_under(a, "/extended-metadata/", &rest) || asks_under(a, "/playlist/", &rest) || asks_under(a, "/color-lyrics/", &rest) ||
              asks_under(a, "/context-resolve/", &rest) || asks_under(a, "/storage-resolve/", &rest);
  if (!ours) return false;
  say_request(a);
  if (world_uses(&w->unwell_503)) return reply_status(a, 503), true;
  if (!aza_same(asked_header(a, "authorization"), AZA_STR("Bearer an-access-token"))) return reply_status(a, 401), true;
  if (asks(a, "POST", "/extended-metadata/v0/extended-metadata")) return answer_metadata(a), true;
  if (asks_under(a, "/playlist/v2/playlist/", &rest)) {
    AzaBuf list = {0};
    world_playlist(&list);
    reply_with(a, 200, "", aza_all(&list));
    aza_free(&list);
    return true;
  }
  if (asks_under(a, "/color-lyrics/v2/track/", &rest)) return reply(a, "{\"lyrics\":{\"syncType\":\"LINE_SYNCED\",\"lines\":[{\"startTimeMs\":\"960\",\"words\":\"One\"}]}}"), true;
  if (asks(a, "POST", "/context-resolve/v1/autoplay")) return answer_follow_on(a), true;
  if (asks(a, "GET", "/context-resolve/v1/spotify:station:x")) return answer_link(a), true;
  if (asks_under(a, "/storage-resolve/files/audio/interactive/", &rest)) return answer_storage(a, rest), true;
  reply_status(a, 404);
  return true;
}
