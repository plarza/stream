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

static _Atomic int wrong;
static void name_many(void *context) {
  (void)context;
  for (int i = 0; i < 1 << 14; i++) {
    StreamId id = stream_id_format("shared:%d", i);
    if (stream_id_format("shared:%d", i) != id || !aza_ends(stream_str(id), AZA_STR("")) || stream_str(id).length < 8) wrong++;
  }
}

static void ids_from_many_threads(void) {
  AzaThread *threads[4];
  for (int i = 0; i < 4; i++) threads[i] = aza_thread_new("ids", AZA_QUICK, name_many, NULL);
  for (int i = 0; i < 4; i++) aza_thread_join(threads[i]);
  CHECK_INT(wrong, 0);
}

#include "tests/aside.h"

int main(int count, char **words) {
  static const Aside ALL[] = {
      ASIDE(ids),
      ASIDE(ids_from_many_threads),
      ASIDE(json),
  };
  return run_aside(ALL, sizeof ALL / sizeof ALL[0], count, words);
}
