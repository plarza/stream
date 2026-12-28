// Your music folders: which files are new, changed or gone, and what their tags say. Nothing in them is ever
// changed.
#include "core.h"

#include <ctype.h>
#include <dirent.h>
#include <math.h>
#include <pthread/qos.h>
#include <stdlib.h>
#include <sys/stat.h>

#define SCAN_VERSION "6"  // raised when what's read from a file changes, so that every file is read again
enum { AT_ONCE = 256 };   // files read before they're written to the library

struct StreamScan {
  StreamAgain again;
  _Atomic uint64_t asked;
  _Atomic uint64_t answered;  // how many of those are done with
  _Atomic uint32_t done;
  _Atomic uint32_t total;
};

// ---- texts by a hash ------------------------------------------------------------------------------

typedef struct {
  AzaStr key;
  const char *value;
} Named;

typedef struct {
  Named *places;
  size_t room;  // a power of two
  size_t count;
} Names;

static Named *name_of(Names *names, AzaStr key);

static void widen(Names *names) {
  Names wider = {.room = names->room ? names->room * 2 : 256};
  wider.places = AZA_ARRAY(Named, wider.room);
  for (size_t i = 0; i < names->room; i++) {
    if (names->places[i].key.at) *name_of(&wider, names->places[i].key) = names->places[i];
  }
  wider.count = names->count;
  free(names->places);
  *names = wider;
}

static Named *name_of(Names *names, AzaStr key) {
  size_t at = aza_hash(key) & (names->room - 1);
  while (names->places[at].key.at && !aza_same(names->places[at].key, key)) at = (at + 1) & (names->room - 1);
  return &names->places[at];
}

// Its place; `key` there is none until it's put in.
static Named *place_for(Names *names, AzaStr key) {
  if ((names->count + 1) * 2 > names->room) widen(names);
  return name_of(names, key);
}

static void put_name(Names *names, Named *place, AzaStr key, const char *value) {
  *place = (Named){.key = key, .value = value};
  names->count++;
}

// ---- walking --------------------------------------------------------------------------------------

static AzaStr extension_of(AzaStr name) {
  for (size_t i = name.length; i-- > 1;) {
    if (name.at[i] == '.') return aza_from(name, i + 1);
    if (name.at[i] == '/') break;
  }
  return AZA_NONE;
}

static bool is_among(AzaStr word, const char *const *words, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (word.at && stream_same_ascii(word, aza_str(words[i]))) return true;
  }
  return false;
}

static bool is_audio(AzaStr name) {
  static const char *const AUDIO[] = {"flac", "mp3", "m4a", "mp4", "aac", "alac", "ogg", "oga", "opus", "wav", "aif", "aiff"};
  return is_among(extension_of(name), AUDIO, sizeof AUDIO / sizeof *AUDIO);
}

// Hidden folders and app projects (GarageBand, Logic, …): their audio is recordings and stems, not songs.
static bool is_project(AzaStr name) {
  static const char *const PACKAGES[] = {"band", "logicx", "logic", "app", "bundle", "musiclibrary", "photoslibrary", "tvlibrary", "ptx", "als"};
  if (name.at[0] == '.' || aza_same(name, AZA_STR("GarageBand")) || aza_same(name, AZA_STR("Ableton"))) return true;
  return is_among(extension_of(name), PACKAGES, sizeof PACKAGES / sizeof *PACKAGES);
}

typedef struct Above {  // the folders this one is in: a link back to one of them isn't followed
  dev_t device;
  ino_t file;
  const struct Above *above;
} Above;

typedef struct {
  AzaArena *arena;
  AzaStr root;
  const char *skip;
  Names seen;
  StreamNewFiles found;
  AzaCancel *cancel;
} Walk;

static bool is_above(const Above *above, const struct stat *its) {
  for (; above; above = above->above) {
    if (above->device == its->st_dev && above->file == its->st_ino) return true;
  }
  return false;
}

static void walk(Walk *w, AzaStr folder, const Above *above);

static void meet(Walk *w, AzaStr folder, const char *name, const Above *above) {
  AzaBuf path = {0};
  struct stat its;
  aza_add(&path, folder);
  if (!aza_ends(folder, AZA_STR("/"))) aza_add_byte(&path, '/');
  aza_add_text(&path, name);
  AzaStr text = aza_all(&path);
  if (stat(path.at, &its) != 0) return aza_free(&path);
  if (S_ISDIR(its.st_mode) && !is_project(aza_str(name)) && !is_above(above, &its) && !aza_same(text, aza_str(w->skip))) {
    walk(w, text, &(Above){.device = its.st_dev, .file = its.st_ino, .above = above});
  }
  if (S_ISREG(its.st_mode) && is_audio(aza_str(name))) {
    Named *place = place_for(&w->seen, text);
    if (!place->key.at) {
      AzaStr kept = aza_put_str(w->arena, text);
      AzaStr rel = aza_from(kept, w->root.length);
      while (aza_starts(rel, AZA_STR("/"))) rel = aza_from(rel, 1);
      put_name(&w->seen, place, kept, NULL);
      AZA_PUSH(&w->found, ((StreamNewFile){.path = kept.at, .rel = rel.at, .mtime = its.st_mtimespec.tv_sec > 0 ? its.st_mtimespec.tv_sec : 0, .size = its.st_size}));
    }
  }
  aza_free(&path);
}

static void walk(Walk *w, AzaStr folder, const Above *above) {
  DIR *dir = opendir(folder.at);
  if (!dir) return;
  struct dirent *entry;
  while (!aza_cancelled(w->cancel) && (entry = readdir(dir))) {
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
    meet(w, folder, entry->d_name, above);
  }
  closedir(dir);
}

static int by_path(const void *a, const void *b) {
  return strcmp(((const StreamKnownFile *)a)->path, ((const StreamKnownFile *)b)->path);
}

static bool is_known(const StreamKnownFile *known, size_t count, const StreamNewFile *file) {
  StreamKnownFile wanted = {.path = file->path};
  const StreamKnownFile *same = count ? bsearch(&wanted, known, count, sizeof *known, by_path) : NULL;
  return same && same->mtime == file->mtime && same->size == file->size;
}

static bool is_under(AzaStr path, AzaStr folder) {
  while (folder.length > 1 && aza_ends(folder, AZA_STR("/"))) folder.length--;
  if (!aza_starts(path, folder)) return false;
  return path.length == folder.length || path.at[folder.length] == '/' || aza_same(folder, AZA_STR("/"));
}

void stream_look(AzaArena *arena, const StreamTexts *roots, const char *skip, const StreamKnownFile *known, size_t count, StreamNewFiles *new, StreamTexts *gone, AzaCancel *cancel) {
  Walk w = {.arena = arena, .skip = skip, .cancel = cancel};
  StreamTexts away = {0};
  for (size_t i = 0; i < roots->count; i++) {
    struct stat its;
    DIR *dir = opendir(roots->items[i].at);
    if (!dir || stat(roots->items[i].at, &its) != 0) {
      AZA_PUSH(&away, roots->items[i]);
    } else {
      w.root = roots->items[i];
      walk(&w, w.root, &(Above){.device = its.st_dev, .file = its.st_ino});
    }
    if (dir) closedir(dir);
  }
  for (size_t i = 0; i < w.found.count; i++) {
    if (!is_known(known, count, &w.found.items[i])) AZA_PUSH(new, w.found.items[i]);
  }
  for (size_t i = 0; i < count && !aza_cancelled(cancel); i++) {
    AzaStr path = aza_str(known[i].path);
    bool here = place_for(&w.seen, path)->key.at;
    for (size_t k = 0; !here && k < away.count; k++) here = is_under(path, away.items[k]);
    if (!here) AZA_PUSH(gone, path);
  }
  free(w.seen.places);
  free(w.found.items);
  free(away.items);
}

// ---- what a file says -----------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  AzaArena arena;
  Names covers;  // of each folder that was looked in: the same for every file in it, so each is read once
} Reader;

static const char *keep_cover(Reader *r, AzaStr bytes) {
  char hash[65];
  if (bytes.length < 64 || !aza_sync_add_bytes(r->core->lib->sync, bytes, hash, NULL)) return NULL;
  return aza_put_text(&r->arena, aza_str(hash));
}

static AzaStr stem_of(AzaStr name) {
  AzaStr extension = extension_of(name);
  return extension.at ? aza_upto(name, name.length - extension.length - 1) : name;
}

static int by_text(const void *a, const void *b) {
  return aza_compare(*(const AzaStr *)a, *(const AzaStr *)b);
}

// The picture beside the songs: the same one every time, whatever order the disk gives them in.
static AzaStr picture_in(AzaArena *arena, const char *folder) {
  static const char *const NAMES[] = {"cover", "folder", "front", "album", "artwork"};
  static const char *const ENDINGS[] = {"jpg", "jpeg", "png"};
  StreamTexts all = {0};
  AzaStr best = AZA_NONE;
  DIR *dir = opendir(folder);
  struct dirent *entry;
  while (dir && (entry = readdir(dir))) {
    if (is_among(extension_of(aza_str(entry->d_name)), ENDINGS, 3)) AZA_PUSH(&all, aza_put_str(arena, aza_str(entry->d_name)));
  }
  if (dir) closedir(dir);
  if (all.count) qsort(all.items, all.count, sizeof *all.items, by_text);
  for (size_t n = 0; n < sizeof NAMES / sizeof *NAMES && !best.at; n++) {
    for (size_t i = 0; i < all.count && !best.at; i++) {
      if (stream_same_ascii(stem_of(all.items[i]), aza_str(NAMES[n]))) best = all.items[i];
    }
  }
  if (!best.at && all.count) best = all.items[0];
  free(all.items);
  return best;
}

static const char *cover_beside(Reader *r, AzaStr folder) {
  Named *place = place_for(&r->covers, folder);
  if (place->key.at) return place->value;
  AzaStr key = aza_put_str(&r->arena, folder);
  AzaStr picture = picture_in(&r->arena, key.at);
  AzaBuf bytes = {0};
  const char *cover = NULL;
  if (picture.at && aza_read_file(&bytes, aza_put_format(&r->arena, "%s/%s", key.at, picture.at).at, NULL)) cover = keep_cover(r, aza_all(&bytes));
  aza_free(&bytes);
  put_name(&r->covers, place, key, cover);
  return cover;
}

static const char *trimmed_or(AzaArena *arena, const char *text, AzaStr otherwise) {
  AzaStr trimmed = aza_trim(aza_str(text));
  return aza_put_text(arena, trimmed.length ? trimmed : otherwise);
}

// A file that says nothing of itself is often named "Artist - Title", and downloaders put Spotify's id behind it in brackets.
static void named_by_file(AzaStr stem, AzaStr *title, AzaStr *artist) {
  *title = stem;
  *artist = AZA_STR("Unknown Artist");
  enum { ID = 22 };
  if (title->length > ID + 3 && title->at[title->length - 1] == ']' && title->at[title->length - ID - 2] == '[') {
    bool id = true;
    for (size_t i = 0; id && i < ID; i++) id = isalnum((uint8_t)title->at[title->length - 2 - i]);
    if (id) *title = aza_trim(aza_upto(*title, title->length - ID - 2));
  }
  ptrdiff_t dash = aza_find(*title, AZA_STR(" - "));
  if (dash <= 0 || (size_t)dash + 3 >= title->length) return;
  // "01 - Title" says which it is on its album, not whose.
  bool number = dash <= 2 && isdigit((uint8_t)title->at[0]) && isdigit((uint8_t)title->at[dash - 1]);
  if (!number) *artist = aza_trim(aza_upto(*title, (size_t)dash));
  *title = aza_trim(aza_from(*title, (size_t)dash + 3));
}

static bool read_song(Reader *r, const StreamNewFile *file, StreamFileSong *song) {
  AzaArena scratch = {0};
  StreamTags tags;
  AzaError error = {0};
  if (!stream_read_tags(file->path, &scratch, &tags, &error)) {
    aza_log("a file's tags couldn't be read (%d)", error.problem);
    aza_arena_free(&scratch);
    return false;
  }
  AzaStr path = aza_str(file->path);
  AzaStr name = aza_str(strrchr(file->path, '/') + 1);
  AzaStr folder = aza_upto(path, path.length - name.length - 1);
  const char *slash = strrchr(aza_put_text(&scratch, folder), '/');
  AzaStr folder_name = slash && slash[1] ? aza_str(slash + 1) : AZA_STR("Unknown Album");
  const char *art = keep_cover(r, tags.cover);
  AzaStr title = stem_of(name);
  AzaStr artist = AZA_STR("Unknown Artist");
  if (!aza_trim(aza_str(tags.title)).length && !aza_trim(aza_str(tags.artist)).length) named_by_file(title, &title, &artist);
  *song = (StreamFileSong){
      .path = file->path,
      .rel = file->rel,
      .title = trimmed_or(&r->arena, tags.title, title),
      .artist = trimmed_or(&r->arena, tags.artist, artist),
      .album = trimmed_or(&r->arena, tags.album, folder_name),
      .album_artist = trimmed_or(&r->arena, tags.album_artist, AZA_STR("")),
      .track_number = tags.track_number,
      .disc_number = tags.disc_number,
      .year = tags.year,
      .duration_ms = tags.duration_ms,
      .quality = aza_put_text(&r->arena, aza_str(tags.quality)),
      .gain = (float)tags.gain,
      .peak = (float)tags.peak,
      .art = art ? art : cover_beside(r, folder),
      .size = file->size,
      .mtime = file->mtime,
  };
  aza_arena_free(&scratch);
  return true;
}

// ---- once through them ----------------------------------------------------------------------------

void stream_music_folders(StreamCore *core, AzaArena *arena, StreamTexts *folders) {
  char *json = stream_library_get(core->lib, "folders");
  const AzaJson *all = json ? aza_json_read(arena, aza_str(json), NULL) : NULL;
  AZA_EACH(folder, aza_json_is(all, AZA_LISTED) ? all : NULL) {
    if (aza_json_str(folder).length) AZA_PUSH(folders, aza_json_str(folder));
  }
  free(json);
}

typedef struct {
  AzaArena arena;
  AZA_LIST(StreamKnownFile) known;
  AZA_LIST(StreamId) ids;
} Known;

static bool read_known(AzaDb *db, void *context) {
  Known *its = context;
  AzaQuery *query = aza_query(db, "SELECT path, ifnull(mtime, -1), ifnull(size, -1) FROM tracks WHERE path IS NOT NULL ORDER BY path", "");
  while (aza_next(query)) {
    AZA_PUSH(&its->known, ((StreamKnownFile){.path = aza_put_text(&its->arena, aza_col_str(query, 0)), .mtime = aza_col_int(query, 1), .size = aza_col_int(query, 2)}));
  }
  return aza_db_good(db);
}

// Files here without a hash yet.
static bool read_unhashed(AzaDb *db, void *context) {
  Known *its = context;
  AzaQuery *query = aza_query(db, "SELECT id, path FROM tracks WHERE path IS NOT NULL AND hash IS NULL", "");
  while (aza_next(query)) {
    AZA_PUSH(&its->ids, stream_id_str(aza_col_str(query, 0)));
    AZA_PUSH(&its->known, ((StreamKnownFile){.path = aza_put_text(&its->arena, aza_col_str(query, 1))}));
  }
  return aza_db_good(db);
}

static void free_known(Known *known) {
  free(known->known.items);
  free(known->ids.items);
  aza_arena_free(&known->arena);
}

static void read_all(StreamCore *core, const StreamNewFiles *new) {
  StreamScan *scan = core->scan;
  Reader r = {.core = core};
  for (size_t from = 0; from < new->count && !aza_cancelled(core->life); from += AT_ONCE) {
    size_t to = from + AT_ONCE < new->count ? from + AT_ONCE : new->count;
    StreamFileSongs songs = {0};
    StreamMoves moves = {0};
    for (size_t i = from; i < to && !aza_cancelled(core->life); i++) {
      StreamFileSong song;
      if (read_song(&r, &new->items[i], &song)) AZA_PUSH(&songs, song);
    }
    stream_library_found(core->lib, &songs, &moves);
    stream_repin(core, &moves);
    atomic_fetch_add(&scan->done, (uint32_t)(to - from));
    stream_files_moved(core);
    free(songs.items);
    free(moves.items);
  }
  free(r.covers.places);
  aza_arena_free(&r.arena);
}

static void hash_all(StreamCore *core) {
  Known left = {0};
  stream_library_read(core->lib, read_unhashed, &left);
  for (size_t i = 0; i < left.known.count && !aza_cancelled(core->life); i++) {
    char hash[65];
    if (stream_hash_file(left.known.items[i].path, hash)) stream_library_hashed(core->lib, left.ids.items[i], hash);
  }
  free_known(&left);
}

static void look_through(StreamCore *core, const StreamTexts *folders, Known *known) {
  StreamNewFiles new = {0};
  StreamTexts gone = {0};
  char *downloads = stream_downloads_folder(core);
  char *version = stream_library_get(core->lib, "scan.version");
  if (!version || strcmp(version, SCAN_VERSION) != 0) {
    for (size_t i = 0; i < known->known.count; i++) known->known.items[i].mtime = known->known.items[i].size = -1;
  }
  stream_look(&known->arena, folders, downloads, known->known.items, known->known.count, &new, &gone, core->life);
  atomic_store(&core->scan->total, (uint32_t)new.count);
  atomic_store(&core->scan->done, 0);
  if (new.count) stream_files_moved(core);
  read_all(core, &new);
  if (!aza_cancelled(core->life)) {
    stream_library_set(core->lib, "scan.version", SCAN_VERSION);
    if (gone.count) {
      StreamTexts hashes = {0};
      stream_library_lost(core->lib, &known->arena, &gone, &hashes);
      stream_withdraw(core, &hashes);
      free(hashes.items);
    }
    hash_all(core);
    stream_publish_songs(core);
    stream_send_soon(core);
  }
  free(new.items);
  free(gone.items);
  free(downloads);
  free(version);
}

static void scan_once(StreamCore *core) {
  // Behind whatever is on screen.
  pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
  uint64_t asked = atomic_load(&core->scan->asked);
  Known known = {0};
  StreamTexts folders = {0};
  stream_music_folders(core, &known.arena, &folders);
  stream_library_read(core->lib, read_known, &known);
  if (folders.count || known.known.count) look_through(core, &folders, &known);
  free(folders.items);
  free_known(&known);
  atomic_store(&core->scan->answered, asked);
  stream_files_moved(core);
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
}

void stream_rescan(StreamCore *core) {
  atomic_fetch_add(&core->scan->asked, 1);
  stream_again_raise(&core->scan->again);
  stream_files_moved(core);
}

StreamScanned stream_scanned(const StreamCore *core) {
  StreamScan *scan = core->scan;
  return (StreamScanned){.running = atomic_load(&scan->asked) != atomic_load(&scan->answered), .done = atomic_load(&scan->done), .total = atomic_load(&scan->total)};
}

StreamScan *stream_scan_new(StreamCore *core) {
  StreamScan *scan = AZA_NEW(StreamScan);
  stream_again_init(&scan->again, core, 0, scan_once);
  return scan;
}

void stream_scan_free(StreamScan *scan) {
  free(scan);
}
