// What only the Stream node of before has, brought into the account, so that it can go. This file goes with it.
#include "core.h"

#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>

enum {
  PHONE_WAITS_S = 1 << 16,  // how long a phone leaves it to the Macs, which have the files and the wires: 18 hours
  MOST_COVER = 1 << 24,
};

typedef struct {
  const char *hash;
  const char *rel;
  uint64_t size;
  const char *kept;
} OldSong;

typedef struct {
  AzaArena arena;
  StreamTexts covers;
  AZA_LIST(OldSong) songs;
} OldFiles;

static bool read_old_files(AzaDb *db, void *context) {
  OldFiles *its = context;
  AzaQuery *query = aza_query(db, "SELECT DISTINCT art FROM songs WHERE art IS NOT NULL", "");
  while (aza_next(query)) AZA_PUSH(&its->covers, aza_put_str(&its->arena, aza_col_str(query, 0)));
  query = aza_query(db, "SELECT t.hash, ifnull(t.rel, ''), ifnull(t.size, 0), ifnull(t.kept, '') FROM tracks t JOIN songs s ON s.id = t.hash WHERE t.path IS NULL", "");
  while (aza_next(query)) {
    OldSong song = {
        .hash = aza_put_text(&its->arena, aza_col_str(query, 0)),
        .rel = aza_put_text(&its->arena, aza_col_str(query, 1)),
        .size = (uint64_t)aza_col_int(query, 2),
        .kept = aza_put_text(&its->arena, aza_col_str(query, 3)),
    };
    AZA_PUSH(&its->songs, song);
  }
  return aza_db_good(db);
}

// Neither here nor in the account.
static bool is_nowhere(StreamCore *core, const char *hash) {
  AzaFileState state;
  return aza_sync_file(core->lib->sync, hash, &state, NULL) && state.kind == AZA_FILE_WAITING;
}

static bool has_waited(StreamCore *core) {
  if (!core->config.phone) return true;
  char *text = stream_library_get(core->lib, "old_node.since");
  int64_t now = stream_now();
  int64_t since = now;
  bool known = text && aza_int(aza_str(text), &since);
  free(text);
  if (!known) {
    char noted[24];
    snprintf(noted, sizeof noted, "%lld", (long long)now);
    stream_library_set(core->lib, "old_node.since", noted);
  }
  return now - since >= PHONE_WAITS_S && !atomic_load(&core->metered);
}

// False when there's no way to the node.
static bool bring_cover(StreamCore *core, StreamOldNode *old, const char *hash, AzaCancel *cancel) {
  AzaBuf bytes = {0};
  AzaError error = {0};
  char kept[65];
  if (stream_old_node_read(old, hash, 0, MOST_COVER, &bytes, cancel, &error)) {
    uint8_t sum[32];
    char hex[65];
    CC_SHA256(bytes.at, (CC_LONG)bytes.length, sum);
    for (int i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", sum[i]);
    if (strcmp(hex, hash) == 0) aza_sync_add_bytes(core->lib->sync, aza_all(&bytes), kept, NULL);
    else aza_log("a cover on the old node is damaged");
  }
  aza_free(&bytes);
  return error.problem != AZA_NO_NETWORK && error.problem != AZA_CANCELLED;
}

// Until the account has it. One at a time: this device's disk holds no more of them than it plays. False when the
// account has no room.
static bool wait_sent(StreamCore *core, AzaCancel *cancel) {
  AzaOutgoing out;
  while (aza_sync_outgoing(core->lib->sync, &out, NULL) && out.files > 0) {
    if (aza_sync_status(core->lib->sync).state == AZA_SYNC_FULL || !aza_sleep(cancel, 256)) return false;
  }
  return true;
}

// False when the rest has to wait.
static bool bring_song(StreamCore *core, const OldSong *song, AzaCancel *cancel) {
  // Another device may have brought it meanwhile.
  if (!is_nowhere(core, song->hash)) return true;
  AzaBuf path = {0};
  AzaError error = {0};
  char *kept = stream_kept_path(core, song->kept);
  char hash[65];
  if (kept) aza_add_text(&path, kept);
  free(kept);
  bool here = path.length || stream_take_file(core, song->hash, song->rel, song->size, NULL, NULL, &path, cancel, &error);
  bool on = true;
  if (here) {
    aza_sync_add_file_at(core->lib->sync, path.at, hash, NULL);
    on = wait_sent(core, cancel);
  } else {
    // Where it isn't there either, only a device that has the file can give it.
    on = error.problem != AZA_NO_NETWORK && error.problem != AZA_CANCELLED;
  }
  aza_free(&path);
  return on;
}

void stream_bring_over(StreamCore *core, AzaCancel *cancel) {
  StreamOldNode *old = stream_old_node_held(core);
  if (!old) return;
  OldFiles files = {0};
  bool on = has_waited(core) && stream_library_read(core->lib, read_old_files, &files);
  for (size_t i = 0; on && i < files.covers.count; i++) on = !is_nowhere(core, files.covers.items[i].at) || bring_cover(core, old, files.covers.items[i].at, cancel);
  // What this device has of its own is given from where it is.
  uint32_t count = 0;
  uint64_t bytes = 0;
  for (size_t i = 0; on && i < files.songs.count; i++) {
    OldSong song = files.songs.items[i];
    if (!song.size || !is_nowhere(core, song.hash)) continue;
    files.songs.items[count++] = song;
    bytes += song.size;
  }
  bool any = count > 0;
  for (size_t i = 0; on && count && !aza_cancelled(cancel); i++) {
    stream_set_to_give(core, count, bytes);
    stream_files_moved(core);
    on = bring_song(core, &files.songs.items[i], cancel);
    bytes -= files.songs.items[i].size;
    count--;
  }
  if (any) stream_set_to_give(core, 0, 0);
  if (any) stream_files_moved(core);
  free(files.covers.items);
  free(files.songs.items);
  aza_arena_free(&files.arena);
  stream_old_node_drop(old);
}
