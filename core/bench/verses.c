// How small songs' words are, and how fast a line is found: `verses LYRICS.jsonl [TIMES]`, each line ["id", "synced .lrc", "plain"]. TIMES: as if there were
// so many times as many songs, each with a few of its words changed.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "base/json.h"
#include "services/services.h"
#include "verses/verses.h"

static double ms(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e6; }
int main(int count, char **args) {
  int times = count > 2 ? atoi(args[2]) : 1;
  AzaBuf file = {0};
  if (count < 2 || !aza_read_file(&file, args[1], NULL)) return 2;
  const char *path = "/tmp/verses-bench";
  unlink(path), unlink("/tmp/verses-bench.new");
  Verses *v = verses_open(path);
  double began = ms();
  uint64_t zipped = 0;
  for (int t = 0; t < times; t++) {
    AzaStr rest = aza_all(&file);
    for (uint32_t n = 0; rest.length; n++) {
      AzaArena arena = {0};
      const AzaJson *one = aza_json_read(&arena, aza_split(&rest, AZA_STR("\n")), NULL);
      StreamLyrics l;
      AzaStr id = aza_json_str(aza_json_at(one, 0)), synced = aza_json_str(aza_json_at(one, 1)), plain = aza_json_str(aza_json_at(one, 2));
      if (!id.length || !(stream_parse_lrc(&arena, synced, "LRCLIB", &l) || stream_parse_lrc(&arena, plain, "LRCLIB", &l))) {
        aza_arena_free(&arena);
        continue;
      }
      if (t) {                                  // another song: every eighth line says something else
        id = aza_put_format(&arena, "local:track:%d-%u", t, n);
        for (uint32_t i = 0; i < l.line_count; i++)
          if ((i * 7 + (uint32_t)t * 13 + n) % 8 == 0) ((StreamLyricLine *)&l.lines[i])->text = aza_put_format(&arena, "%s %x", l.lines[i].text, (t * 7919 + (int)(n * 31 + i)) % 50000).at;
      } else {
        uLongf size = compressBound((uLong)(synced.length ? synced.length : plain.length));
        Bytef *out = malloc(size);
        compress2(out, &size, (const Bytef *)(synced.length ? synced.at : plain.at), (uLong)(synced.length ? synced.length : plain.length), 9);
        free(out);
        zipped += size;
      }
      verses_put(v, id, &l, 0);
      aza_arena_free(&arena);
    }
  }
  verses_pack(v);
  VersesSize s = verses_size(v);
  printf("%u songs, %u texts, %u words, in %.0f ms\n", s.songs, s.texts, s.words, ms() - began);
  printf("as plain text %.2f MB; kept %.2f MB: %.0f bytes a song (its words %.0f, its times and name %.0f, the rest %.0f)\n", (double)s.raw / 1e6, (double)s.all / 1e6, (double)s.all / s.songs, (double)s.text / s.songs,
         (double)s.times / s.songs, (double)(s.all - s.text - s.times) / s.songs);
  if (times == 1) printf("with its times each song by itself through zlib: %.0f bytes\n", (double)zipped / s.songs);
  verses_close(v);
  began = ms();
  v = verses_open(path);
  printf("opened in %.2f ms\n", ms() - began);
  static const char *const asks[] = {"i love you", "the", "never gonna give", "runnin through my mind", "in the middle of the night", "all i wanna do is", "money on my mind", "tell me what you want", "lookin at the stars", "xylophone umbrella"};
  for (size_t i = 0; i < sizeof asks / sizeof *asks; i++) {
    AzaArena arena = {0};
    Verse found[8];
    size_t n = 0;
    double least = 1e9;
    for (int k = 0; k < 5; k++) {
      began = ms();
      n = verses_find(v, &arena, asks[i], found, 8);
      if (ms() - began < least) least = ms() - began;
    }
    printf("%7.2f ms  %-28s %zu, %.2f\n", least, asks[i], n, n ? found[0].score : 0);
    aza_arena_free(&arena);
  }
  verses_close(v);
  unlink(path);
  unlink("/tmp/verses-bench.new");
  return 0;
}
