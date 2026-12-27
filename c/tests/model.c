#include "tests/test.h"

#include "model.h"

static void ids(void) {
  StreamId a = stream_id("spotify:album:x");
  CHECK_INT(stream_id_str(aza_str("spotify:album:x")), a);
  CHECK_STR(stream_str(a), "spotify:album:x");
  CHECK_INT(stream_kind_of(a), STREAM_ALBUM);
  CHECK_INT(stream_source_of(a), STREAM_SPOTIFY);
  CHECK_INT(stream_id(""), 0);
  CHECK_STR(aza_str(stream_text(0)), "");
  CHECK_STR(stream_id_rest(AZA_STR("spotify:local:a:b")), "a:b");
  StreamId many[1 << 14];
  for (int i = 0; i < 1 << 14; i++) many[i] = stream_id_format("local:track:%d", i);
  for (int i = 0; i < 1 << 14; i++) CHECK_INT(stream_id_format("local:track:%d", i), many[i]);
}

static void json(void) {
  static const char text[] =
      "{\"id\":\"spotify:track:1\",\"source\":\"Spotify\",\"title\":\"A \\\"B\\\"\",\"artist\":\"X, Y\",\"artist_id\":\"spotify:artist:x\","
      "\"artists\":[{\"id\":\"spotify:artist:x\",\"name\":\"X\"},{\"id\":\"spotify:artist:y\",\"name\":\"Y\"}],\"album\":\"\",\"album_id\":null,"
      "\"art\":null,\"duration_ms\":1000,\"track_number\":3,\"disc_number\":1,\"downloaded\":true,\"quality\":\"OGG 320\",\"remote\":false}";
  AzaArena arena = {0};
  StreamTrack track;
  CHECK(stream_read_track(&arena, aza_json_read(&arena, aza_str(text), NULL), &track));
  const StreamTrack *copy = stream_track_copy(&track);
  AzaBuf buf = {0};
  stream_write_track(&(AzaJsonOut){.buf = &buf}, copy);
  CHECK_STR(aza_all(&buf), text);
  aza_snap_drop(copy);
  aza_free(&buf);
  aza_arena_free(&arena);
}

int main(void) {
  RUN(ids);
  RUN(json);
  return DONE();
}
