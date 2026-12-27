#include "spotify.h"

#include <fcntl.h>
#include <fts.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// ---- where a file can be had ------------------------------------------------------------------------------------------

// A query's parameter, decoded as a form's.
static bool parameter(AzaArena *arena, AzaStr query, AzaStr name, AzaStr *value) {
  while (query.at) {
    AzaStr pair = aza_split(&query, AZA_STR("&"));
    AzaStr rest = pair;
    if (!aza_same(aza_split(&rest, AZA_STR("=")), name)) continue;
    AzaBuf plain = {0};
    aza_from_url(&plain, rest);
    *value = aza_put_str(arena, aza_all(&plain));
    aza_free(&plain);
    return true;
  }
  return false;
}

// When it stops working, in Unix seconds as each of the CDNs writes them.
static AzaStr expiry_in(AzaArena *arena, AzaStr query) {
  AzaStr value;
  if (parameter(arena, query, AZA_STR("verify"), &value)) {
    AzaStr seconds = aza_split(&value, AZA_STR("-"));
    return value.at ? seconds : AZA_NONE;
  }
  if (parameter(arena, query, AZA_STR("__token__"), &value)) {
    ptrdiff_t at = aza_find(value, AZA_STR("exp="));
    if (at < 0) return AZA_NONE;
    value = aza_from(value, (size_t)at + 4);
    return aza_split(&value, AZA_STR("~"));
  }
  if (parameter(arena, query, AZA_STR("Expires"), &value)) {
    AzaStr seconds = aza_split(&value, AZA_STR("~"));
    return value.at ? seconds : AZA_NONE;
  }
  return aza_split(&query, AZA_STR("_"));
}

static int64_t good_until(AzaArena *arena, AzaStr url) {
  enum { MARGIN = 5 * 60 };
  const int64_t LAST = 253402300799;  // the year 9999
  AzaStr query = aza_split(&url, AZA_STR("#"));
  aza_split(&query, AZA_STR("?"));
  int64_t seconds;
  if (!query.at || !aza_int(expiry_in(arena, query), &seconds) || seconds > LAST || seconds < -LAST) return INT64_MAX;
  return (seconds - MARGIN) * 1000;
}

bool stream_cdn_read(AzaArena *arena, AzaStr message, StreamCdnUrls *urls, AzaError *error) {
  enum { STORAGE = 1, RESTRICTED = 3, MOST = 64 };
  *urls = (StreamCdnUrls){.items = AZA_PUTS(arena, StreamCdnUrl, MOST), .room = MOST};
  uint64_t result = 0;
  bool expires = false;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_NUMBER(1)) result = p.number;
    if (p.tag == STREAM_BYTES(4)) expires = p.bytes.length > 0;
    if (p.tag == STREAM_BYTES(2) && urls->count < MOST) urls->items[urls->count++].url = stream_clean_url(arena, p.bytes);
  }
  if (p.broken) return aza_fail(error, AZA_MALFORMED, "Spotify's answer makes no sense");
  if (result == STORAGE || result == RESTRICTED) return aza_fail(error, AZA_FAILED, "resolved storage is not for CDN");
  for (size_t i = 0; i < urls->count; i++) urls->items[i].until = expires ? good_until(arena, aza_str(urls->items[i].url)) : INT64_MAX;
  return urls->count || aza_fail(error, AZA_FAILED, "no URLs resolved");
}

// ---- songs that were streamed, kept to play again --------------------------------------------------------------------------

typedef struct {
  char *path;
  uint64_t size;
  int64_t used;  // Unix ms
} Kept;

#define PART ".part"

struct StreamSongCache {
  char *folder;
  uint64_t most;
  pthread_mutex_t lock;
  uint64_t size;
  AZA_LIST(Kept) files;
};

static Kept *kept_at(StreamSongCache *cache, const char *path) {
  for (size_t i = 0; i < cache->files.count; i++) {
    if (strcmp(cache->files.items[i].path, path) == 0) return &cache->files.items[i];
  }
  return NULL;
}

static void forget(StreamSongCache *cache, Kept *kept) {
  cache->size -= kept->size;
  free(kept->path);
  *kept = cache->files.items[--cache->files.count];
}

static void count_in(StreamSongCache *cache, const char *path, uint64_t size, int64_t used) {
  Kept *there = kept_at(cache, path);
  if (there) forget(cache, there);
  AZA_PUSH(&cache->files, ((Kept){.path = aza_text(aza_str(path)), .size = size, .used = used}));
  cache->size += size;
}

// Those not played for longest go first.
static void trim(StreamSongCache *cache) {
  while (cache->size > cache->most && cache->files.count) {
    Kept *oldest = cache->files.items;
    for (size_t i = 1; i < cache->files.count; i++) {
      if (cache->files.items[i].used < oldest->used) oldest = &cache->files.items[i];
    }
    unlink(oldest->path);
    forget(cache, oldest);
  }
}

static void look_around(StreamSongCache *cache) {
  char *roots[] = {cache->folder, NULL};
  FTS *walk = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
  if (!walk) return;
  for (FTSENT *entry = fts_read(walk); entry; entry = fts_read(walk)) {
    if (entry->fts_info != FTS_F) continue;
    // One that never came whole, from before.
    if (aza_ends(aza_str(entry->fts_name), AZA_STR(PART))) {
      unlink(entry->fts_path);
      continue;
    }
    const struct timespec *used = &entry->fts_statp->st_atimespec;
    AZA_PUSH(&cache->files, ((Kept){
                                .path = aza_text(aza_str(entry->fts_path)),
                                .size = (uint64_t)entry->fts_statp->st_size,
                                .used = (int64_t)used->tv_sec * 1000 + used->tv_nsec / 1000000,
                            }));
    cache->size += (uint64_t)entry->fts_statp->st_size;
  }
  fts_close(walk);
}

StreamSongCache *stream_song_cache_new(const char *folder, uint64_t most, AzaError *error) {
  if (!aza_make_folders(folder, error)) return NULL;
  StreamSongCache *cache = AZA_NEW(StreamSongCache);
  cache->folder = aza_text(aza_str(folder));
  cache->most = most;
  pthread_mutex_init(&cache->lock, NULL);
  look_around(cache);
  trim(cache);
  return cache;
}

void stream_song_cache_free(StreamSongCache *cache) {
  if (!cache) return;
  for (size_t i = 0; i < cache->files.count; i++) free(cache->files.items[i].path);
  free(cache->files.items);
  pthread_mutex_destroy(&cache->lock);
  free(cache->folder);
  free(cache);
}

// "ab/cdef…" in its folder.
static AzaStr path_of(AzaArena *arena, StreamSongCache *cache, const StreamFileId *file) {
  AzaBuf name = {0};
  aza_add_hex(&name, aza_bytes(file->bytes, sizeof file->bytes));
  AzaStr path = aza_put_format(arena, "%s/%.2s/%s", cache->folder, name.at, name.at + 2);
  aza_free(&name);
  return path;
}

char *stream_song_cache_part(StreamSongCache *cache) {
  AzaBuf path = {0};
  aza_add_format(&path, "%s/%016llx" PART, cache->folder, aza_random_u64());
  return path.at;
}

int stream_song_cache_open(StreamSongCache *cache, const StreamFileId *file) {
  AzaArena arena = {0};
  AzaStr path = path_of(&arena, cache, file);
  int opened = open(path.at, O_RDONLY | O_CLOEXEC);
  if (opened >= 0) {
    // The next launch goes by the file's own time.
    struct timespec times[] = {{.tv_nsec = UTIME_NOW}, {.tv_nsec = UTIME_OMIT}};
    futimens(opened, times);
    pthread_mutex_lock(&cache->lock);
    Kept *kept = kept_at(cache, path.at);
    if (kept) kept->used = aza_now_ms();
    pthread_mutex_unlock(&cache->lock);
  }
  aza_arena_free(&arena);
  return opened;
}

void stream_song_cache_keep(StreamSongCache *cache, const StreamFileId *file, const char *path, uint64_t size) {
  AzaArena arena = {0};
  AzaStr to = path_of(&arena, cache, file);
  AzaStr folder = aza_upto(to, to.length - (2 * sizeof file->bytes - 1));
  pthread_mutex_lock(&cache->lock);
  if (aza_make_folders(aza_put_text(&arena, folder), NULL) && rename(path, to.at) == 0) {
    count_in(cache, to.at, size, aza_now_ms());
    trim(cache);
  } else {
    unlink(path);
  }
  pthread_mutex_unlock(&cache->lock);
  aza_arena_free(&arena);
}

void stream_song_cache_drop(StreamSongCache *cache, const StreamFileId *file) {
  AzaArena arena = {0};
  AzaStr path = path_of(&arena, cache, file);
  pthread_mutex_lock(&cache->lock);
  unlink(path.at);
  Kept *kept = kept_at(cache, path.at);
  if (kept) forget(cache, kept);
  pthread_mutex_unlock(&cache->lock);
  aza_arena_free(&arena);
}
