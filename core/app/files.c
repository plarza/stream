// Songs as files: those kept on this device, those that were streamed, and those arriving from your account while
// they play.
#include "core.h"

#include <copyfile.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

enum { SILENCE_MS = 32 * 1000 };  // without an answer for this long, the way to a song is broken

typedef enum {
  ARRIVING,
  WHOLE,
  BROKEN,   // `why` there's no way to the rest. Holding it again tries again
  ABSENT,   // the device that has it hasn't given it to anyone
  DAMAGED,
} Ended;

static const char ABSENT_WHY[] = "the device that has this song hasn't sent it yet";

// A song on its way: into a file that has its full length from the start, piece by piece. The keeping's lock is
// for all of them.
typedef struct Coming {
  struct Coming *next;
  uint32_t uses;    // of this memory
  uint32_t holds;   // while there is one, it goes on arriving
  char *hash;
  char *part;
  char *whole;
  uint64_t size;
  bool *pieces;     // those that are here
  size_t count;
  size_t want;      // the piece read next
  bool running;
  bool listed;
  Ended ended;
  char why[256];
  pthread_cond_t moved;
  StreamCore *core;
} Coming;

struct StreamKeeping {
  StreamCore *core;
  pthread_mutex_t lock;
  char *downloads;   // each at the path it had where it came from; `tracks.kept` is its name in here
  char *cache;
  Coming *coming;
  Coming *next;      // held so that the next song goes on arriving
  StreamOldNode *old;  // where files are that no device has given to the account yet
};

static char *join(const char *folder, const char *name) {
  AzaBuf path = {0};
  aza_add_format(&path, "%s/%s", folder, name);
  return path.at;
}

static AzaStr extension_of(const char *path) {
  const char *slash = strrchr(path, '/');
  const char *name = slash ? slash + 1 : path;
  const char *dot = strrchr(name, '.');
  return dot && dot != name ? aza_str(dot + 1) : AZA_NONE;
}

// ---- kept here ------------------------------------------------------------------------------------

char *stream_downloads_folder(StreamCore *core) {
  pthread_mutex_lock(&core->keeping->lock);
  char *folder = aza_text(aza_str(core->keeping->downloads));
  pthread_mutex_unlock(&core->keeping->lock);
  return folder;
}

char *stream_kept_path(StreamCore *core, const char *name) {
  if (!name || !name[0]) return NULL;
  char *folder = stream_downloads_folder(core);
  char *path = join(folder, name);
  free(folder);
  if (aza_exists(path)) return path;
  free(path);
  return NULL;
}

// By copying where it's to another disk.
static bool move_file(const char *from, const char *to, AzaError *error) {
  AzaBuf folder = {0};
  aza_add(&folder, aza_upto(aza_str(to), (size_t)(strrchr(to, '/') - to)));
  bool made = aza_make_folders(folder.at, NULL);
  if (!made) aza_fail(error, AZA_FAILED, "couldn't make %s", folder.at);
  aza_free(&folder);
  if (!made) return false;
  if (rename(from, to) == 0) return true;
  AzaBuf part = {0};
  aza_add_format(&part, "%s.part", to);
  bool good = copyfile(from, part.at, NULL, COPYFILE_DATA) == 0 && rename(part.at, to) == 0;
  int why = errno;
  unlink(good ? from : part.at);
  aza_free(&part);
  return good || aza_fail(error, why == ENOSPC ? AZA_FULL : AZA_FAILED, "couldn't move the file: %s", strerror(why));
}

// Only the plain parts of a path: nothing leaves the folder it's put in.
static void add_plain(AzaBuf *buf, const char *rel) {
  AzaStr rest = aza_str(rel);
  while (rest.at) {
    AzaStr part = aza_split(&rest, AZA_STR("/"));
    if (part.length == 0 || aza_same(part, AZA_STR(".")) || aza_same(part, AZA_STR(".."))) continue;
    if (buf->length) aza_add_byte(buf, '/');
    aza_add(buf, part);
  }
}

bool stream_keep_file(StreamCore *core, const char *file, const char *rel, AzaBuf *name, AzaError *error) {
  char *folder = stream_downloads_folder(core);
  AzaBuf wanted = {0};
  add_plain(&wanted, rel);
  if (!wanted.length) add_plain(&wanted, strrchr(file, '/') ? strrchr(file, '/') + 1 : file);
  AzaStr extension = extension_of(aza_all(&wanted).at);
  size_t stem = extension.at ? wanted.length - extension.length - 1 : wanted.length;
  aza_clear(name);
  aza_add(name, aza_all(&wanted));
  char *to = join(folder, name->at);
  // Or the first number of it that's free.
  for (int n = 2; aza_exists(to); n++) {
    aza_clear(name);
    aza_add_format(name, "%.*s %d%s%.*s", (int)stem, wanted.at, n, extension.at ? "." : "", AZA_ARG(extension));
    free(to);
    to = join(folder, name->at);
  }
  bool good = move_file(file, to, error);
  free(to);
  free(folder);
  aza_free(&wanted);
  return good;
}

static bool only_finders(const char *folder) {
  DIR *dir = opendir(folder);
  if (!dir) return false;
  bool only = true;
  struct dirent *entry;
  while (only && (entry = readdir(dir))) only = strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0 || strcmp(entry->d_name, ".DS_Store") == 0;
  closedir(dir);
  return only;
}

// Removes the folders `name` was in under `root` that are empty now but for Finder's own file.
static void prune(const char *root, const char *name) {
  AzaStr rest = aza_str(name);
  for (;;) {
    while (rest.length && rest.at[rest.length - 1] != '/') rest.length--;
    while (rest.length && rest.at[rest.length - 1] == '/') rest.length--;
    if (!rest.length) return;
    AzaBuf folder = {0};
    aza_add_format(&folder, "%s/%.*s", root, AZA_ARG(rest));
    if (only_finders(folder.at)) {
      AzaBuf finders = {0};
      aza_add_format(&finders, "%s/.DS_Store", folder.at);
      unlink(finders.at);
      aza_free(&finders);
    }
    bool removed = rmdir(folder.at) == 0;
    aza_free(&folder);
    if (!removed) return;
  }
}

#define LEAVING "downloads.leaving"  // the folders they are still being moved out of, a line each: the app may be gone in the middle of it

static void drop_from(const char *folder, const char *name) {
  char *path = join(folder, name);
  if (unlink(path) == 0) prune(folder, name);
  free(path);
}

void stream_drop_kept(StreamCore *core, const char *name) {
  if (!name || !name[0]) return;
  char *folder = stream_downloads_folder(core);
  drop_from(folder, name);
  free(folder);
  char *leaving = stream_library_get(core->lib, LEAVING);
  AzaStr rest = aza_str(leaving ? leaving : "");
  while (rest.at && rest.length) {
    char *from = aza_text(aza_split(&rest, AZA_STR("\n")));
    if (from[0]) drop_from(from, name);
    free(from);
  }
  free(leaving);
}

static bool same_inside(const char *a, const char *b) {
  FILE *x = fopen(a, "rb"), *y = fopen(b, "rb");
  bool same = x && y;
  static _Thread_local char one[16384], other[16384];
  for (size_t n = 1; same && n;) {
    n = fread(one, 1, sizeof one, x);
    same = fread(other, 1, sizeof other, y) == n && memcmp(one, other, n) == 0;
  }
  same = same && !ferror(x) && !ferror(y);
  if (x) fclose(x);
  if (y) fclose(y);
  return same;
}

typedef struct {
  AzaArena arena;
  StreamIds ids;
  StreamTexts names;
} Kept;

static bool read_kept(AzaDb *db, void *context) {
  Kept *its = context;
  AzaQuery *query = aza_query(db, "SELECT id, kept FROM tracks WHERE kept > ''", "");
  while (aza_next(query)) {
    AZA_PUSH(&its->ids, stream_id_str(aza_col_str(query, 0)));
    AZA_PUSH(&its->names, aza_put_str(&its->arena, aza_col_str(query, 1)));
  }
  return aza_db_good(db);
}

// False if any is still there.
static bool move_from(StreamCore *core, const char *from) {
  bool all = true;
  char *here = stream_downloads_folder(core);
  Kept kept = {0};
  AzaBuf new = {0};
  stream_library_read(core->lib, read_kept, &kept);
  for (size_t i = 0; i < kept.ids.count; i++) {
    const char *name = kept.names.items[i].at;
    char *file = join(from, name);
    char *there = join(here, name);
    if (aza_exists(there) && same_inside(file, there)) {  // copied before, and only not removed
      if (unlink(file) == 0) prune(from, name);
    } else if (aza_exists(file)) {
      if (stream_keep_file(core, file, name, &new, NULL)) {
        if (strcmp(new.at, name) != 0) stream_library_keep(core->lib, kept.ids.items[i], new.at);
        prune(from, name);
      } else {
        aza_log("a download couldn't be moved");
        all = false;
      }
    }
    free(there);
    free(file);
  }
  aza_free(&new);
  free(kept.ids.items);
  free(kept.names.items);
  aza_arena_free(&kept.arena);
  free(here);
  return all;
}

void stream_finish_moving(StreamCore *core) {
  char *leaving = stream_library_get(core->lib, LEAVING);
  char *here = stream_downloads_folder(core);
  AzaBuf left = {0};
  AzaStr rest = aza_str(leaving ? leaving : "");
  while (rest.at && rest.length) {
    char *from = aza_text(aza_split(&rest, AZA_STR("\n")));
    if (from[0] && strcmp(from, here) != 0) {
      // On a disk that isn't there now, or to one that takes nothing: again at the next start.
      if (!aza_exists(from) || !move_from(core, from)) aza_add_format(&left, "%s%s", left.length ? "\n" : "", from);
    }
    free(from);
  }
  if (leaving && leaving[0]) stream_library_set(core->lib, LEAVING, aza_all(&left).at);
  aza_free(&left);
  free(here);
  free(leaving);
}

// Where new ones go from now on, too.
void stream_move_downloads(StreamCore *core, const char *to) {
  StreamKeeping *keeping = core->keeping;
  char *from = stream_downloads_folder(core);
  if (strcmp(from, to) != 0) {
    char *before = stream_library_get(core->lib, LEAVING);
    AzaBuf leaving = {0};
    aza_add_format(&leaving, "%s%s%s", from, before && before[0] ? "\n" : "", before ? before : "");
    stream_library_set(core->lib, LEAVING, aza_all(&leaving).at);
    aza_free(&leaving);
    free(before);
  }
  stream_library_set(core->lib, "downloads.folder", to);
  pthread_mutex_lock(&keeping->lock);
  free(keeping->downloads);
  keeping->downloads = aza_text(aza_str(to));
  pthread_mutex_unlock(&keeping->lock);
  free(from);
  stream_finish_moving(core);
}

// ---- the cache ------------------------------------------------------------------------------------

typedef struct {
  char *path;
  uint64_t size;
  struct timespec used;
} Cached;

static int longest_ago(const void *a, const void *b) {
  const Cached *x = a;
  const Cached *y = b;
  if (x->used.tv_sec != y->used.tv_sec) return x->used.tv_sec < y->used.tv_sec ? -1 : 1;
  if (x->used.tv_nsec != y->used.tv_nsec) return x->used.tv_nsec < y->used.tv_nsec ? -1 : 1;
  return strcmp(x->path, y->path);
}

// Keeps a folder's files under `most` bytes, dropping those used longest ago.
void stream_trim(const char *folder, uint64_t most) {
  AZA_LIST(Cached) files = {0};
  uint64_t total = 0;
  DIR *dir = opendir(folder);
  struct dirent *entry;
  while (dir && (entry = readdir(dir))) {
    AzaStr extension = extension_of(entry->d_name);
    struct stat its;
    if (!extension.at || aza_same(extension, AZA_STR("part"))) continue;
    char *path = join(folder, entry->d_name);
    if (stat(path, &its) == 0 && S_ISREG(its.st_mode)) {
      AZA_PUSH(&files, ((Cached){.path = path, .size = (uint64_t)its.st_size, .used = its.st_mtimespec}));
      total += (uint64_t)its.st_size;
    } else {
      free(path);
    }
  }
  if (dir) closedir(dir);
  if (files.count) qsort(files.items, files.count, sizeof *files.items, longest_ago);
  for (size_t i = 0; i < files.count; i++) {
    if (total > most && unlink(files.items[i].path) == 0) total -= files.items[i].size;
    free(files.items[i].path);
  }
  free(files.items);
}

// Opens a file that's kept while it's used.
StreamBytes *stream_open_used(const char *path, AzaError *error) {
  if (utimes(path, NULL) != 0 && errno == ENOENT) {
    aza_fail(error, AZA_MISSING, "the file isn't there");
    return NULL;
  }
  return stream_open_file(path, error);
}

static char *cached_path(StreamKeeping *keeping, const char *hash, const char *rel) {
  AzaBuf path = {0};
  AzaStr extension = extension_of(rel);
  aza_add_format(&path, "%s/%s.", keeping->cache, hash);
  if (!extension.at) extension = AZA_STR("audio");
  for (size_t i = 0; i < extension.length; i++) aza_add_byte(&path, (uint8_t)(extension.at[i] >= 'A' && extension.at[i] <= 'Z' ? extension.at[i] + 32 : extension.at[i]));
  return path.at;
}

// ---- arriving -------------------------------------------------------------------------------------

static void drop_use(Coming *c) {  // with the lock held
  if (--c->uses) return;
  pthread_cond_destroy(&c->moved);
  free(c->hash);
  free(c->part);
  free(c->whole);
  free(c->pieces);
  free(c);
}

static void unlist(StreamKeeping *keeping, Coming *c) {
  if (!c->listed) return;
  for (Coming **at = &keeping->coming; *at; at = &(*at)->next) {
    if (*at != c) continue;
    *at = c->next;
    break;
  }
  c->listed = false;
  drop_use(c);
}

static void let_go(StreamKeeping *keeping, Coming *c) {
  if (!c) return;
  pthread_mutex_lock(&keeping->lock);
  c->holds--;
  if (!c->holds && !c->running && c->listed) {
    unlink(c->part);
    unlist(keeping, c);
  }
  drop_use(c);
  pthread_mutex_unlock(&keeping->lock);
}

typedef struct {
  Ended ended;
  char why[256];
} End;

static End broken(const char *why) {
  End end = {.ended = BROKEN};
  snprintf(end.why, sizeof end.why, "%s", why);
  return end;
}

// Some of the file, from the account; or from the node of before, where no updated device has given it yet.
static End read_piece(StreamCore *core, const char *hash, uint64_t at, size_t length, AzaBuf *out) {
  AzaError error = {0};
  AzaCancel *timed = stream_timed(core, core->life, SILENCE_MS);
  bool good = aza_sync_read_file(core->lib->sync, hash, at, length, out, timed, &error);
  bool late = !good && aza_cancelled(timed);
  aza_cancel(timed);
  aza_cancel_drop(timed);
  if (good) return (End){0};
  if (late) return broken("your account doesn't answer");
  if (error.problem != AZA_MISSING) return broken(error.message);
  // Lost there, whoever has it sends it again once this is noted; never given, that says nothing.
  bool removed;
  aza_sync_unload(core->lib->sync, &hash, 1, &removed, core->life, NULL);
  StreamOldNode *old = stream_old_node_held(core);
  if (!old) return (End){.ended = ABSENT};
  AzaError why = {0};
  good = stream_old_node_read(old, hash, at, length, out, core->life, &why);
  stream_old_node_drop(old);
  if (good) return (End){0};
  // An answer that isn't one says the node is gone, not that there's no way to it.
  return why.problem == AZA_NO_NETWORK ? broken("no connection") : (End){.ended = ABSENT};
}

// The next that's missing: what's read next, then on to the end, then what was jumped over. With the lock held.
static size_t next_missing(const Coming *c) {
  for (size_t i = c->want; i < c->count; i++) {
    if (!c->pieces[i]) return i;
  }
  for (size_t i = 0; i < c->want && i < c->count; i++) {
    if (!c->pieces[i]) return i;
  }
  return c->count;
}

static End finish_file(const Coming *c) {
  char hash[65];
  // Readers keep the file they have open.
  bool good = stream_hash_file(c->part, hash) && strcmp(hash, c->hash) == 0 && rename(c->part, c->whole) == 0;
  if (!good) unlink(c->part);
  return (End){.ended = good ? WHOLE : DAMAGED};
}

// Until it's all here, there's no way on, or nobody holds it: ARRIVING then.
static End fill(StreamKeeping *keeping, Coming *c) {
  int file = open(c->part, O_WRONLY | O_CLOEXEC);
  if (file < 0) return broken(strerror(errno));
  AzaBuf bytes = {0};
  End end = {0};
  for (bool first = true;; first = false) {
    pthread_mutex_lock(&keeping->lock);
    bool held = c->holds > 0;
    size_t at = next_missing(c);
    size_t some = !first && at + 1 < c->count && !c->pieces[at + 1] ? 2 : 1;
    pthread_mutex_unlock(&keeping->lock);
    if (!held) break;
    if (at == c->count) {
      end = finish_file(c);
      break;
    }
    uint64_t from = (uint64_t)at * STREAM_PIECE;
    uint64_t expected = c->size - from < some * STREAM_PIECE ? c->size - from : some * STREAM_PIECE;
    aza_clear(&bytes);
    end = read_piece(keeping->core, c->hash, from, some * STREAM_PIECE, &bytes);
    if (end.ended) break;
    if (bytes.length != expected) {
      end.ended = DAMAGED;
      break;
    }
    if (pwrite(file, bytes.at, bytes.length, (off_t)from) != (ssize_t)bytes.length) {
      end = broken("the disk is full");
      break;
    }
    pthread_mutex_lock(&keeping->lock);
    for (size_t i = at; i < at + some; i++) c->pieces[i] = true;
    pthread_cond_broadcast(&c->moved);
    pthread_mutex_unlock(&keeping->lock);
  }
  aza_free(&bytes);
  close(file);
  return end;
}

static void bring(void *context) {
  Coming *c = context;
  StreamKeeping *keeping = c->core->keeping;
  for (bool on = true; on;) {
    End end = fill(keeping, c);
    pthread_mutex_lock(&keeping->lock);
    // Somebody took hold of it just as it was being let go.
    on = end.ended == ARRIVING && c->holds > 0;
    if (!on) {
      if (end.ended == ARRIVING) end = broken("it was let go");
      bool over = end.ended == WHOLE || end.ended == DAMAGED;
      c->running = false;
      c->ended = end.ended;
      memcpy(c->why, end.why, sizeof c->why);
      pthread_cond_broadcast(&c->moved);
      if (over || c->holds == 0) {
        // Nobody wants the rest: a song passed by. What came is dropped with it.
        if (!over && c->listed) unlink(c->part);
        unlist(keeping, c);
      }
      drop_use(c);
    }
    pthread_mutex_unlock(&keeping->lock);
  }
}

static Coming *find_coming(StreamKeeping *keeping, const char *hash) {
  for (Coming *c = keeping->coming; c; c = c->next) {
    if (strcmp(c->hash, hash) == 0) return c;
  }
  return NULL;
}

static bool make_part(const char *path, uint64_t size, AzaError *error) {
  int file = open(path, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, 0644);
  bool good = file >= 0 && ftruncate(file, (off_t)size) == 0;
  if (!good) aza_fail(error, errno == ENOSPC ? AZA_FULL : AZA_FAILED, "%s", strerror(errno));
  if (file >= 0) close(file);
  return good;
}

// Goes on fetching a file for as long as the answer is held.
static Coming *fetch(StreamCore *core, const char *hash, const char *rel, uint64_t size, AzaError *error) {
  StreamKeeping *keeping = core->keeping;
  pthread_mutex_lock(&keeping->lock);
  Coming *c = find_coming(keeping, hash);
  if (!c) {
    pthread_mutex_unlock(&keeping->lock);
    stream_trim(keeping->cache, STREAM_CACHE > size ? STREAM_CACHE - size : 0);
    AzaBuf name = {0};
    // Its own name: two may begin the same song at once, and one of them goes unused.
    aza_add_format(&name, "%s/%s.%08x.part", keeping->cache, hash, (uint32_t)aza_random_u64());
    if (!make_part(name.at, size, error)) {
      aza_free(&name);
      return NULL;
    }
    Coming *new = AZA_NEW(Coming);
    pthread_cond_init(&new->moved, NULL);
    new->core = core;
    new->hash = aza_text(aza_str(hash));
    new->part = name.at;
    new->whole = cached_path(keeping, hash, rel);
    new->size = size;
    new->count = (size_t)((size + STREAM_PIECE - 1) / STREAM_PIECE);
    new->pieces = AZA_ARRAY(bool, new->count + 1);
    new->uses = 1;
    pthread_mutex_lock(&keeping->lock);
    c = find_coming(keeping, hash);
    if (c) {
      unlink(new->part);
      drop_use(new);
    } else {
      c = new;
      c->listed = true;
      c->next = keeping->coming;
      keeping->coming = c;
    }
  }
  c->holds++;
  c->uses++;
  if (c->ended == BROKEN || c->ended == ABSENT) c->ended = ARRIVING;
  bool start = !c->running;
  c->running = true;
  if (start) c->uses++;
  pthread_mutex_unlock(&keeping->lock);
  if (start && !aza_run(core->pool, bring, c)) {
    pthread_mutex_lock(&keeping->lock);
    c->running = false;
    c->ended = BROKEN;
    drop_use(c);
    pthread_mutex_unlock(&keeping->lock);
  }
  return c;
}

static bool fail_as(Ended ended, const char *why, AzaError *error) {
  if (ended == BROKEN) return aza_fail(error, AZA_NO_NETWORK, "%s", why);
  if (ended == ABSENT) return aza_fail(error, AZA_MISSING, "%s", ABSENT_WHY);
  return aza_fail(error, AZA_MALFORMED, "the song arrived damaged");
}

// ---- a reader of what's arriving ------------------------------------------------------------------

typedef struct {
  StreamBytes bytes;
  StreamKeeping *keeping;
  Coming *coming;
  AzaCancel *cancel;
  int file;
  uint64_t at;
} Reader;

typedef struct {
  StreamKeeping *keeping;
  Coming *coming;
} Waking;

static void wake_readers(void *context) {
  Waking *its = context;
  pthread_mutex_lock(&its->keeping->lock);
  pthread_cond_broadcast(&its->coming->moved);
  pthread_mutex_unlock(&its->keeping->lock);
}

// Waits until a piece is here; or something moved, where `piece` is past the end. The lock is held.
static bool wait_for(StreamKeeping *keeping, Coming *c, uint64_t until) {
  uint64_t now = aza_ticks_ms();
  if (now >= until) return false;
  struct timespec time = {.tv_sec = (time_t)((until - now) / 1000), .tv_nsec = (long)((until - now) % 1000) * 1000000};
  pthread_cond_timedwait_relative_np(&c->moved, &keeping->lock, &time);
  return true;
}

static ptrdiff_t reader_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  Reader *r = (Reader *)bytes;
  Coming *c = r->coming;
  if (r->at >= c->size) return 0;
  size_t piece = (size_t)(r->at / STREAM_PIECE);
  Waking waking = {.keeping = r->keeping, .coming = c};
  AzaStop stop = {.stop = wake_readers, .context = &waking};
  aza_on_cancel(r->cancel, &stop);
  uint64_t until = aza_ticks_ms() + SILENCE_MS * 2;
  bool good = true;
  pthread_mutex_lock(&r->keeping->lock);
  c->want = piece;
  while (good && !c->pieces[piece]) {
    if (aza_cancelled(r->cancel)) good = aza_fail(error, AZA_CANCELLED, "nobody listens any more");
    else if (c->ended) good = fail_as(c->ended, c->why, error);
    else if (!wait_for(r->keeping, c, until)) good = aza_fail(error, AZA_NO_NETWORK, "your account doesn't answer");
  }
  pthread_mutex_unlock(&r->keeping->lock);
  aza_uncancel(r->cancel, &stop);
  if (!good) return -1;
  uint64_t here = (uint64_t)(piece + 1) * STREAM_PIECE - r->at;
  if (length > here) length = (size_t)here;
  ssize_t got = pread(r->file, out, length, (off_t)r->at);
  if (got < 0) {
    aza_fail(error, AZA_FAILED, "%s", strerror(errno));
    return -1;
  }
  r->at += (uint64_t)got;
  return got;
}

static bool reader_seek(StreamBytes *bytes, uint64_t to) {
  ((Reader *)bytes)->at = to;
  return true;
}

static uint64_t reader_length(StreamBytes *bytes) {
  return ((Reader *)bytes)->coming->size;
}

static bool reader_whole(StreamBytes *bytes) {
  Reader *r = (Reader *)bytes;
  pthread_mutex_lock(&r->keeping->lock);
  bool whole = true;
  for (size_t i = 0; whole && i < r->coming->count; i++) whole = r->coming->pieces[i];
  pthread_mutex_unlock(&r->keeping->lock);
  return whole;
}

static void reader_close(StreamBytes *bytes) {
  Reader *r = (Reader *)bytes;
  close(r->file);
  let_go(r->keeping, r->coming);
  aza_cancel_drop(r->cancel);
  free(r);
}

StreamBytes *stream_open_arriving(StreamCore *core, const char *hash, const char *rel, uint64_t size, AzaCancel *cancel, AzaError *error) {
  char *cached = cached_path(core->keeping, hash, rel);
  StreamBytes *before = stream_open_used(cached, NULL);
  free(cached);
  if (before) return before;
  Coming *c = fetch(core, hash, rel, size, error);
  if (!c) return NULL;
  int file = open(c->part, O_RDONLY | O_CLOEXEC);
  // It may have come whole just now, and gone to its place.
  if (file < 0) file = open(c->whole, O_RDONLY | O_CLOEXEC);
  if (file < 0) {
    aza_fail(error, AZA_FAILED, "%s", strerror(errno));
    let_go(core->keeping, c);
    return NULL;
  }
  Reader *r = AZA_NEW(Reader);
  *r = (Reader){
      .bytes = {.read = reader_read, .seek = reader_seek, .length = reader_length, .close = reader_close, .whole = reader_whole},
      .keeping = core->keeping,
      .coming = c,
      .cancel = aza_cancel_hold(cancel),
      .file = file,
  };
  return &r->bytes;
}

// The song that's next, so that it's here in time.
void stream_prepare_arriving(StreamCore *core, const char *hash, const char *rel, uint64_t size) {
  StreamKeeping *keeping = core->keeping;
  char *cached = cached_path(keeping, hash, rel);
  Coming *next = aza_exists(cached) ? NULL : fetch(core, hash, rel, size, NULL);
  free(cached);
  pthread_mutex_lock(&keeping->lock);
  Coming *before = keeping->next;
  keeping->next = next;
  pthread_mutex_unlock(&keeping->lock);
  let_go(keeping, before);
}

static float part_here(const Coming *c) {
  size_t here = 0;
  for (size_t i = 0; i < c->count; i++) here += c->pieces[i];
  return (float)here / (float)(c->count ? c->count : 1);
}

// Until it's whole.
static bool wait_whole(StreamCore *core, Coming *c, void (*progress)(void *context, float part), void *context, AzaCancel *cancel, AzaError *error) {
  StreamKeeping *keeping = core->keeping;
  Waking waking = {.keeping = keeping, .coming = c};
  AzaStop stop = {.stop = wake_readers, .context = &waking};
  aza_on_cancel(cancel, &stop);
  Ended ended = ARRIVING;
  char why[sizeof c->why] = "";
  float told = -1;
  while (!ended && !aza_cancelled(cancel)) {
    pthread_mutex_lock(&keeping->lock);
    float part = part_here(c);
    ended = c->ended;
    memcpy(why, c->why, sizeof why);
    if (!ended && part == told) wait_for(keeping, c, aza_ticks_ms() + SILENCE_MS);
    pthread_mutex_unlock(&keeping->lock);
    if (part != told && progress) progress(context, part);
    told = part;
  }
  aza_uncancel(cancel, &stop);
  if (ended == WHOLE) return true;
  if (ended == DAMAGED) return aza_fail(error, AZA_MALFORMED, "the song arrived damaged; try again");
  return ended ? fail_as(ended, why, error) : aza_fail(error, AZA_CANCELLED, "called off");
}

bool stream_take_file(StreamCore *core, const char *hash, const char *rel, uint64_t size, void (*progress)(void *context, float part), void *context, AzaBuf *path,
                      AzaCancel *cancel, AzaError *error) {
  char *done = cached_path(core->keeping, hash, rel);
  bool good = true;
  while (good && !aza_exists(done)) {
    Coming *c = fetch(core, hash, rel, size, error);
    good = c && wait_whole(core, c, progress, context, cancel, error);
    let_go(core->keeping, c);
  }
  if (good && progress) progress(context, 1);
  if (good) aza_add_text(path, done);
  free(done);
  return good;
}

// ---- the node of before ---------------------------------------------------------------------------

void stream_set_old_node(StreamCore *core, StreamOldNode *node) {
  pthread_mutex_lock(&core->keeping->lock);
  StreamOldNode *before = core->keeping->old;
  core->keeping->old = node;
  pthread_mutex_unlock(&core->keeping->lock);
  if (before) stream_old_node_drop(before);
}

StreamOldNode *stream_old_node_held(StreamCore *core) {
  pthread_mutex_lock(&core->keeping->lock);
  StreamOldNode *old = core->keeping->old ? stream_old_node_hold(core->keeping->old) : NULL;
  pthread_mutex_unlock(&core->keeping->lock);
  return old;
}

// ---- all of it ------------------------------------------------------------------------------------

// What was arriving when the app went is only known in memory: it starts again.
static void remove_parts(const char *folder) {
  DIR *dir = opendir(folder);
  struct dirent *entry;
  while (dir && (entry = readdir(dir))) {
    if (!aza_same(extension_of(entry->d_name), AZA_STR("part"))) continue;
    char *path = join(folder, entry->d_name);
    unlink(path);
    free(path);
  }
  if (dir) closedir(dir);
}

StreamKeeping *stream_keeping_new(StreamCore *core, const char *downloads, const char *cache) {
  StreamKeeping *keeping = AZA_NEW(StreamKeeping);
  keeping->core = core;
  keeping->downloads = aza_text(aza_str(downloads));
  keeping->cache = aza_text(aza_str(cache));
  pthread_mutex_init(&keeping->lock, NULL);
  aza_make_folders(cache, NULL);
  remove_parts(cache);
  return keeping;
}

void stream_keeping_free(StreamKeeping *keeping) {
  if (!keeping) return;
  if (keeping->old) stream_old_node_drop(keeping->old);
  if (keeping->next) {
    keeping->next->holds--;
    drop_use(keeping->next);
  }
  while (keeping->coming) unlist(keeping, keeping->coming);
  pthread_mutex_destroy(&keeping->lock);
  free(keeping->downloads);
  free(keeping->cache);
  free(keeping);
}
