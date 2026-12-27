// soundcloud.com and its API, Last.fm, LRCLIB, and the Stream node of before.
#pragma once

static const char *cloud_track(Asked *a, uint64_t n) {
  const char *protocol = n == 14 ? "ctr-encrypted-hls" : "hls";
  return aza_put_format(&a->arena,
                        "{\"kind\":\"track\",\"id\":%llu,\"title\":\"Upload %llu\",\"full_duration\":6000,\"user\":{\"id\":%llu,\"username\":\"neon\",\"avatar_url\":\"http://x/a-large.jpg\"},"
                        "\"artwork_url\":null,\"publisher_metadata\":{\"isrc\":\"usnc1\"},\"media\":{\"transcodings\":["
                        "{\"url\":\"%s/sc-api/media/%llu/drm\",\"format\":{\"protocol\":\"cbc-encrypted-hls\",\"mime_type\":\"audio/mp4; codecs=\\\"mp4a.40.2\\\"\"},\"quality\":\"hq\"},"
                        "{\"url\":\"%s/sc-api/media/%llu/hls\",\"format\":{\"protocol\":\"%s\",\"mime_type\":\"audio/%s\"},\"quality\":\"sq\"}]}}",
                        n, n, 900 + n, a->world->base, n, a->world->base, n, protocol, n == 13 ? "mpeg" : "mp4")
      .at;
}

static void answer_cloud(Asked *a, AzaStr path) {
  World *w = a->world;
  world_say(w, "sc %.*s %.*s auth:%.*s agent:%.12s %.*s", AZA_ARG(a->method), AZA_ARG(a->target), AZA_ARG(asked_header(a, "authorization")), asked_header(a, "user-agent").at,
            AZA_ARG(a->body));
  if (!aza_same(asked_value(a, a->query, "client_id"), aza_str(w->client_id))) return reply_status(a, 401);
  uint64_t n;
  if (aza_same(path, AZA_STR("/me"))) return aza_same(asked_header(a, "authorization"), AZA_STR("OAuth 2-1")) ? reply(a, "{\"id\":7}") : reply_status(a, 401);
  if (aza_same(path, AZA_STR("/busy"))) return reply_status(a, 429);
  if (aza_same(path, AZA_STR("/tracks"))) {
    // Backwards, and without the last.
    AzaBuf all = {0};
    AzaStr ids = asked_value(a, a->query, "ids");
    uint64_t numbers[64];
    size_t count = 0;
    while (ids.at && count < 64) {
      if (aza_uint(aza_split(&ids, AZA_STR(",")), &n)) numbers[count++] = n;
    }
    aza_add_byte(&all, '[');
    for (size_t i = count; i-- > 0;) {
      if (numbers[i] != 99) aza_add_format(&all, "%s%s", all.length > 1 ? "," : "", cloud_track(a, numbers[i]));
    }
    aza_add_byte(&all, ']');
    reply(a, all.at);
    aza_free(&all);
    return;
  }
  if (aza_same(path, AZA_STR("/users/7/likes"))) {
    AzaStr at = asked_value(a, a->query, "at");
    return reply(a, at.at ? "{\"collection\":[3,4],\"next_href\":null}" : aza_put_format(&a->arena, "{\"collection\":[1,2],\"next_href\":\"%s/sc-api/users/7/likes?at=2\"}", w->base).at);
  }
  AzaStr rest = path;
  if (aza_starts(path, AZA_STR("/tracks/")) && aza_uint(aza_from(path, 8), &n)) return n == 99 ? reply_status(a, 404) : reply(a, cloud_track(a, n));
  if (aza_starts(path, AZA_STR("/media/"))) {
    aza_split(&rest, AZA_STR("/media/"));
    aza_uint(aza_split(&rest, AZA_STR("/")), &n);
    return reply(a, aza_put_format(&a->arena, "{\"url\":\"%s/hls/%llu/playlist.m3u8?expires=1\"}", w->base, n).at);
  }
  if (aza_same(a->method, AZA_STR("PUT"))) return reply_with(a, 200, "", AZA_STR(""));
  reply_status(a, 404);
}

static void answer_hls(Asked *a, AzaStr path) {
  AzaStr song = aza_split(&path, AZA_STR("/"));
  world_say(a->world, "hls %.*s %.*s", AZA_ARG(song), AZA_ARG(path));
  if (aza_same(path, AZA_STR("playlist.m3u8"))) {
    AzaBuf list = {0};
    aza_add_text(&list, "#EXTM3U\r\n#EXT-X-VERSION:7\r\n#EXT-X-MAP:URI=\"init.mp4\"\r\n");
    for (int i = 0; i < 24; i++) aza_add_format(&list, "#EXTINF:1.0,\r\n%s%d.m4s%s\r\n", i % 2 ? aza_put_format(&a->arena, "%s/hls/%.*s/", a->world->base, AZA_ARG(song)).at : "", i, i == 3 ? "?a=b" : "");
    aza_add_text(&list, "#EXT-X-ENDLIST\r\n");
    reply_with(a, 200, "", aza_all(&list));
    aza_free(&list);
    return;
  }
  if (aza_same(song, AZA_STR("15")) && aza_same(path, AZA_STR("9.m4s"))) return reply_status(a, 403);
  uint64_t n = 0;
  aza_uint(aza_split(&path, AZA_STR(".")), &n);
  // The first ones take longest.
  aza_sleep(NULL, n < 8 ? 24 - 3 * (uint32_t)n : 0);
  AzaBuf piece = {0};
  for (int i = 0; i < 1000; i++) aza_add_format(&piece, "%llu,", n);
  reply_with(a, 200, "", aza_all(&piece));
  aza_free(&piece);
}

static void answer_node(Asked *a, AzaStr path) {
  AzaStr token = asked_header(a, "authorization");
  if (aza_same(path, AZA_STR("/v1/challenge"))) return reply(a, "{\"challenge\":\"Y2hhbGxlbmdl\"}");
  if (aza_same(path, AZA_STR("/v1/session"))) {
    pthread_mutex_lock(&a->world->lock);
    aza_clear(&a->world->proof);
    aza_add(&a->world->proof, a->body);
    pthread_mutex_unlock(&a->world->lock);
    return reply(a, "{\"token\":\"let in\"}");
  }
  if (world_uses(&a->world->old_token) || !aza_same(token, AZA_STR("Bearer let in"))) return reply_status(a, 401);
  AzaStr file = AZA_STR("0123456789");
  if (aza_same(path, AZA_STR("/v1/files/parts"))) {
    world_say(a->world, "node %.*s", AZA_ARG(asked_header(a, "range")));
    return reply_with(a, 206, "", aza_upto(aza_from(file, 2), 3));
  }
  if (aza_same(path, AZA_STR("/v1/files/whole"))) return reply_with(a, 200, "", file);
  if (aza_same(path, AZA_STR("/v1/files/odd"))) return reply_status(a, 500);
  reply_status(a, 404);
}

static void answer_lyrics(Asked *a, AzaStr path) {
  world_say(a->world, "lyrics %.*s", AZA_ARG(a->target));
  AzaStr title = asked_value(a, a->query, "track_name");
  bool exact = aza_same(path, AZA_STR("/get"));
  if (exact && aza_same(title, AZA_STR("Known"))) return reply(a, "{\"syncedLyrics\":\"[00:01.00]One\",\"plainLyrics\":\"One\"}");
  if (exact && aza_same(title, AZA_STR("Silent"))) return reply(a, "{\"syncedLyrics\":null,\"plainLyrics\":null}");
  if (exact) return reply_status(a, 404);
  if (aza_same(title, AZA_STR("Odd"))) return reply_status(a, 500);
  if (aza_same(title, AZA_STR("Unknown"))) return reply(a, "[]");
  reply(a, "[{\"duration\":100,\"syncedLyrics\":\"[00:01.00]Long\"},{\"duration\":61.5,\"plainLyrics\":\"Plain\"},"
           "{\"duration\":70,\"syncedLyrics\":\"[00:01.00]Far\"},{\"duration\":63,\"syncedLyrics\":\"[00:01.00]Near\"}]");
}

static bool world_others(Asked *a) {
  AzaStr rest;
  World *w = a->world;
  if (asks(a, "GET", "/sc-web")) {
    world_say(w, "sc page");
    reply_with(a, 200, "", aza_put_format(&a->arena, "<html><script src=\"%s/assets/0.js\"></script><script src=\"%s/assets/1.js\"></script><script src=\"%s/assets/2.js\"></script></html>",
                                          w->base, w->base, w->base));
    return true;
  }
  if (asks(a, "GET", "/assets/1.js")) {
    world_say(w, "sc script");
    reply_with(a, 200, "", aza_put_format(&a->arena, "x({client_id:\"short\",a:1});y.client_id:\"notthisone00000000\";n({client_id:\"%s\",env:1})", w->client_id));
    return true;
  }
  if (asks_under(a, "/assets/", &rest)) return reply_with(a, 200, "", AZA_STR("var nothing=1;")), true;
  if (asks_under(a, "/sc-api", &rest)) return answer_cloud(a, rest), true;
  if (asks_under(a, "/hls/", &rest)) return answer_hls(a, rest), true;
  if (asks_under(a, "/node", &rest)) return answer_node(a, rest), true;
  if (asks_under(a, "/lyrics", &rest)) return answer_lyrics(a, rest), true;
  if (asks(a, "GET", "/lastfm") || asks(a, "POST", "/lastfm")) {
    AzaStr form = a->body.length ? a->body : a->query;
    world_say(w, "lastfm %.*s %.*s", AZA_ARG(a->method), AZA_ARG(form));
    AzaStr method = asked_value(a, form, "method");
    if (aza_same(asked_value(a, form, "token"), AZA_STR("early"))) return reply_with(a, 403, "", AZA_STR("{\"error\":14,\"message\":\"Unauthorized Token\"}")), true;
    if (aza_same(method, AZA_STR("auth.getToken"))) return reply(a, "{\"token\":\"t\"}"), true;
    if (aza_same(method, AZA_STR("auth.getSession"))) return reply(a, "{\"session\":{\"key\":\"sk\",\"name\":\"ada\"}}"), true;
    return reply(a, "{}"), true;
  }
  return false;
}
