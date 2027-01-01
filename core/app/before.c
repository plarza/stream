// What Stream left here before it was rebuilt, brought in once: `library.sqlite`, the covers, the queue, and
// downloads, which stay where they are; and its items in the account's journal, read whenever they're met. Nothing
// old is changed or removed. This file goes once every device has moved.
//
// The old documents (settings, pins, each playlist) had no times inside, so entries go by the version they were
// synced as, and by when the library was last written where this device changed them since. Then this device's
// files, the account's old items, and records another updated device made of either become one.
#include "core.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <sys/stat.h>

static AzaOld at_version(uint64_t version) {
  return (AzaOld){.version = true, .n = version};
}

static AzaOld at_ms(uint64_t ms) {
  return (AzaOld){.n = ms};
}

// ---- as columns -----------------------------------------------------------------------------------

static AzaStr as_text(AzaArena *arena, const AzaJson *value) {
  AzaBuf buf = {0};
  aza_json_put_sorted(&(AzaJsonOut){.buf = &buf}, value);
  AzaStr text = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return text;
}

// Numbers and texts as they are, and anything with parts as JSON.
static AzaValue as_column(AzaArena *arena, const AzaJson *value) {
  int64_t n;
  if (aza_json_is_null(value)) return v_null();
  switch (value->kind) {
    case AZA_TRUE: return v_int(1);
    case AZA_FALSE: return v_int(0);
    case AZA_NUMBER: return aza_int(value->text, &n) ? v_int(n) : aza_value_real(aza_json_number(value, 0));
    case AZA_STRING: return v_str(value->text);
    default: return v_str(as_text(arena, value));
  }
}

static AzaStr text_at(const AzaJson *value, const char *path) {
  AzaStr text = aza_json_str(aza_json_path(value, path));
  return text.at ? text : AZA_STR("");
}

static const AzaJson *each_of(const AzaJson *value, AzaJsonKind kind) {
  return aza_json_is(value, kind) ? value : NULL;
}

// ---- records from old documents -------------------------------------------------------------------

typedef struct {
  AzaImport *import;
  AzaArena *arena;
} Bringing;

// The song of a file, by its hash. At the version being read.
static void bring_song(Bringing *b, AzaStr hash, const AzaJson *json) {
  static const char *const FIELDS[] = {"path", "size", "title", "artist", "albumArtist", "album", "track", "disc", "year", "durationMs", "quality", "gain", "peak", "art"};
  aza_import_record(b->import, "songs", hash);
  aza_import_value(b->import, "file", v_str(hash));
  for (size_t i = 0; i < sizeof FIELDS / sizeof *FIELDS; i++) {
    const AzaJson *value = aza_json_get(json, FIELDS[i]);
    if (!aza_json_is_null(value)) aza_import_value(b->import, FIELDS[i], as_column(b->arena, value));
  }
}

static void bring_play(Bringing *b, AzaStr device, AzaStr name, int64_t at, AzaStr track, AzaStr hash) {
  aza_import_record(b->import, "plays", aza_put_format(b->arena, "%.*s/%lld", AZA_ARG(device), (long long)at));
  aza_import_at(b->import, at_ms(at > 0 ? (uint64_t)at * 1000 : 0));
  aza_import_value(b->import, "device", v_str(name));
  aza_import_value(b->import, "at", v_int(at));
  aza_import_value(b->import, "track", v_str(track));
  if (hash.at) aza_import_value(b->import, "hash", v_str(hash));
}

typedef struct {
  AzaStr key;
  const AzaJson *value;
} Entry;
typedef struct {
  Entry *items;
  size_t count;
} Entries;

typedef enum { OF_PLAYLIST, OF_PINS } EntryKind;

// What an ordered document was as last synced, and when it changed here since.
typedef struct {
  const AzaJson *base;  // NULL: all of it is as of `version`
  uint64_t version;
  AzaOld changed;
} Since;

static const Entry *entry_of(const Entries *entries, AzaStr key) {
  for (size_t i = 0; i < entries->count; i++) {
    if (aza_same(entries->items[i].key, key)) return &entries->items[i];
  }
  return NULL;
}

static bool same_order(const Entries *a, const Entries *b) {
  if (a->count != b->count) return false;
  for (size_t i = 0; i < a->count; i++) {
    if (!aza_same(a->items[i].key, b->items[i].key)) return false;
  }
  return true;
}

static void put_entry(Bringing *b, EntryKind kind, const AzaJson *value) {
  if (kind == OF_PLAYLIST) return aza_import_value(b->import, "song", v_str(as_text(b->arena, value)));
  const AzaJson *item = aza_json_get(value, "item");
  aza_import_value(b->import, "item", v_str(item ? as_text(b->arena, item) : AZA_STR("null")));
  aza_import_value(b->import, "hash", as_column(b->arena, aza_json_get(value, "hash")));
}

// The entries of an ordered document against what they were changed from.
static void bring_entries(Bringing *b, EntryKind kind, const Entries *mine, const Entries *was, const Since *since) {
  const char *collection = kind == OF_PLAYLIST ? "entries" : "pins";
  AzaOld synced = at_version(since->version);
  // The order as a whole: moving one moves the places of those after it.
  bool reordered = since->base && !same_order(mine, was);
  size_t count = mine->count ? mine->count : 1;
  AzaStr *places = AZA_PUTS(b->arena, AzaStr, count);
  aza_order_spread(b->arena, AZA_NONE, AZA_NONE, 0, places, count);
  for (size_t i = 0; i < mine->count; i++) {
    const Entry *old = entry_of(was, mine->items[i].key);
    bool new = since->base && !old;
    aza_import_record(b->import, collection, mine->items[i].key);
    aza_import_made(b->import, new ? since->changed : synced);
    aza_import_at(b->import, reordered ? since->changed : synced);
    aza_import_value(b->import, "position", v_str(places[i]));
    aza_import_at(b->import, new || (old && !aza_json_same(old->value, mine->items[i].value)) ? since->changed : synced);
    put_entry(b, kind, mine->items[i].value);
  }
  for (size_t i = 0; i < was->count; i++) {
    if (entry_of(mine, was->items[i].key)) continue;
    aza_import_record(b->import, collection, was->items[i].key);
    aza_import_made(b->import, synced);
    aza_import_deleted(b->import, since->changed);
  }
}

static Entries songs_of(Bringing *b, AzaStr playlist, const AzaJson *document) {
  const AzaJson *songs = each_of(aza_json_get(document, "songs"), AZA_LISTED);
  Entries entries = {.items = AZA_PUTS(b->arena, Entry, songs ? songs->count + 1 : 1)};
  AZA_EACH(song, songs) {
    entries.items[entries.count++] = (Entry){.key = aza_put_format(b->arena, "%.*s/%s", AZA_ARG(playlist), text_at(song, "key").at), .value = song};
  }
  return entries;
}

static Entries pins_of(Bringing *b, const AzaJson *document) {
  const AzaJson *pins = each_of(document, AZA_LISTED);
  Entries entries = {.items = AZA_PUTS(b->arena, Entry, pins ? pins->count + 1 : 1)};
  AZA_EACH(pin, pins) {
    AzaStr id = text_at(pin, "item.id");
    if (!id.length) continue;
    entries.items[entries.count++] = (Entry){.key = stream_replace(b->arena, id, AZA_STR("/"), AZA_STR("%2F")), .value = pin};
  }
  return entries;
}

static void bring_playlist(Bringing *b, AzaStr id, const AzaJson *document, const Since *since) {
  static const char *const FIELDS[] = {"name", "spotify", "soundcloud"};
  aza_import_record(b->import, "playlists", id);
  aza_import_made(b->import, at_version(since->version));
  for (size_t i = 0; i < 3; i++) {
    const AzaJson *value = aza_json_get(document, FIELDS[i]);
    const AzaJson *before = aza_json_get(since->base, FIELDS[i]);
    if (aza_json_is_null(value)) continue;
    bool changed = since->base && !(before && aza_json_same(before, value));
    aza_import_at(b->import, changed ? since->changed : at_version(since->version));
    aza_import_value(b->import, FIELDS[i], as_column(b->arena, value));
  }
  Entries mine = songs_of(b, id, document);
  Entries was = songs_of(b, id, since->base);
  bring_entries(b, OF_PLAYLIST, &mine, &was, since);
}

static void bring_pins(Bringing *b, const AzaJson *document, const Since *since) {
  Entries mine = pins_of(b, document);
  Entries was = pins_of(b, since->base);
  bring_entries(b, OF_PINS, &mine, &was, since);
}

// ---- items of the account's journal ---------------------------------------------------------------

static void bring_plays(Bringing *b, AzaStr device, const AzaJson *document) {
  AZA_EACH(play, each_of(aza_json_get(document, "plays"), AZA_LISTED)) {
    bring_play(b, device, text_at(document, "device"), aza_json_int(aza_json_get(play, "at"), 0), text_at(play, "track"), aza_json_str(aza_json_get(play, "hash")));
  }
}

static bool bring_document(Bringing *b, AzaStr kind, AzaStr rest, uint64_t version, AzaStr data) {
  AzaOld before = at_version(version ? version - 1 : 0);
  Since since = {.version = version, .changed = at_version(version)};
  const AzaJson *json = aza_json_read(b->arena, data, NULL);
  if (!json) return aza_import_fail(b->import, "it isn't JSON");
  if (aza_same(kind, AZA_STR("songs")) && rest.at) {
    bring_song(b, rest, json);
  } else if (aza_same(kind, AZA_STR("playlists")) && rest.at) {
    // A version replaces all of the one before.
    aza_import_clear(b->import, "entries", rest, before);
    bring_playlist(b, rest, json, &since);
  } else if (aza_same(kind, AZA_STR("pins")) && !rest.at) {
    aza_import_clear(b->import, "pins", AZA_NONE, before);
    bring_pins(b, json, &since);
  } else if (aza_same(kind, AZA_STR("settings")) && !rest.at) {
    // A setting back at its default isn't there.
    aza_import_clear(b->import, "settings", AZA_NONE, before);
    AZA_EACH(setting, each_of(json, AZA_OBJECT)) {
      aza_import_record(b->import, "settings", setting->key);
      aza_import_value(b->import, "value", v_str(as_text(b->arena, setting)));
    }
  } else if (aza_same(kind, AZA_STR("playing")) && !rest.at) {
    int64_t at = aza_json_int(aza_json_get(json, "at_ms"), 1);
    aza_import_record(b->import, "playing", AZA_STR("now"));
    aza_import_at(b->import, at_ms(at > 0 ? (uint64_t)at : 1));
    aza_import_value(b->import, "state", v_str(as_text(b->arena, json)));
  } else {
    AzaStr device = aza_split(&rest, AZA_STR("/"));
    if (!aza_same(kind, AZA_STR("history")) || !device.length || !rest.at) return aza_import_fail(b->import, "no record is made of it");
    bring_plays(b, device, json);
  }
  return true;
}

static bool bring_item(AzaImport *import, AzaStr name, uint64_t version, AzaStr data, void *context) {
  (void)context;
  AzaArena arena = {0};
  Bringing b = {.import = import, .arena = &arena};
  AzaStr rest = name;
  AzaStr kind = aza_split(&rest, AZA_STR("/"));
  bool song = aza_same(kind, AZA_STR("songs")) && rest.at;
  bool playlist = aza_same(kind, AZA_STR("playlists")) && rest.at;
  bool good = true;
  if (!data.length && (song || playlist)) {
    aza_import_record(import, song ? "songs" : "playlists", rest);
    aza_import_made(import, at_version(version ? version - 1 : 0));
    aza_import_deleted(import, at_version(version));
    if (playlist) aza_import_clear(import, "entries", rest, at_version(version));
  } else {
    good = bring_document(&b, kind, rest, version, data);
  }
  aza_arena_free(&arena);
  return good;
}

// ---- the old library ------------------------------------------------------------------------------

typedef struct {
  StreamCore *core;
  char *path;
  sqlite3 *db;
  AzaOld changed;  // when it was last written, before anybody opened it
  AzaArena arena;
  bool bad;
  // The settings as the old core gathered them, the keychain's among them.
  AZA_LIST(Entry) settings;
  // Covers of files, which the old app kept by names of its own: by their hash now.
  AZA_LIST(Entry) covers;
  StreamTexts cover_hashes;
} Old;

static bool open_old(Old *old) {
  // Not read-only: what the old app last wrote may still be in its log, which only a writer can read.
  if (!old->db && sqlite3_open_v2(old->path, &old->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, NULL) != SQLITE_OK) {
    sqlite3_close(old->db);
    old->db = NULL;
  }
  return old->db != NULL;
}

static sqlite3_stmt *ask_old(Old *old, const char *sql) {
  sqlite3_stmt *statement = NULL;
  if (!open_old(old) || sqlite3_prepare_v2(old->db, sql, -1, &statement, NULL) != SQLITE_OK) old->bad = true;
  return statement;
}

// The next row; false ends it.
static bool next_old(Old *old, sqlite3_stmt *statement) {
  if (!statement) return false;
  int answer = sqlite3_step(statement);
  if (answer == SQLITE_ROW) return true;
  if (answer != SQLITE_DONE) old->bad = true;
  sqlite3_finalize(statement);
  return false;
}

static AzaStr old_str(sqlite3_stmt *row, int column) {  // until the next row
  int type = sqlite3_column_type(row, column);
  if (type == SQLITE_NULL) return AZA_NONE;
  const void *at = type == SQLITE_BLOB ? sqlite3_column_blob(row, column) : sqlite3_column_text(row, column);
  return (AzaStr){at ? at : "", (size_t)sqlite3_column_bytes(row, column)};
}

static AzaValue old_value(sqlite3_stmt *row, int column) {
  switch (sqlite3_column_type(row, column)) {
    case SQLITE_INTEGER: return v_int(sqlite3_column_int64(row, column));
    case SQLITE_FLOAT: return aza_value_real(sqlite3_column_double(row, column));
    case SQLITE_TEXT: return v_str(old_str(row, column));
    case SQLITE_BLOB: return aza_value_blob(old_str(row, column));
    default: return v_null();
  }
}

static AzaStr old_kv(Old *old, const char *key) {
  sqlite3_stmt *row = ask_old(old, "SELECT value FROM kv WHERE key = ?1");
  AzaStr value = AZA_NONE;
  if (row) sqlite3_bind_text(row, 1, key, -1, SQLITE_STATIC);
  while (next_old(old, row)) value = aza_put_str(&old->arena, old_str(row, 0));
  return value;
}

static uint64_t written_ms(const char *path) {
  struct stat its;
  return stat(path, &its) == 0 ? (uint64_t)its.st_mtimespec.tv_sec * 1000 + (uint64_t)its.st_mtimespec.tv_nsec / 1000000 : 1;
}

static void put_setting(Old *old, const char *key, const AzaJson *value) {
  if (value) AZA_PUSH(&old->settings, ((Entry){.key = aza_put_str(&old->arena, aza_str(key)), .value = value}));
}

static const AzaJson *read_old(Old *old, AzaStr text) {
  return text.at ? aza_json_read(&old->arena, text, NULL) : NULL;
}

// As they were understood: a switch is there only when it isn't at its default, and all are where one can't be read.
static void gather_switches(Old *old) {
  static const char *const SWITCHES[] = {"normalization", "autoplay_similar", "scrobbling"};
  static const char *const NAMES[] = {"files", "spotify", "soundcloud"};
  const AzaJson *all = each_of(read_old(old, old_kv(old, "settings")), AZA_OBJECT);
  const AzaJson *off = aza_json_get(all, "servicesOff");
  bool sound = !off || aza_json_is(off, AZA_LISTED);
  for (size_t i = 0; i < 3; i++) {
    const AzaJson *value = aza_json_get(all, SWITCHES[i]);
    sound = sound && (!value || aza_json_is(value, AZA_TRUE) || aza_json_is(value, AZA_FALSE));
  }
  AZA_EACH(name, each_of(off, AZA_LISTED)) {
    size_t i = 0;
    while (i < 3 && !aza_same(aza_json_str(name), aza_str(NAMES[i]))) i++;
    sound = sound && i < 3;
  }
  for (size_t i = 0; sound && i < 3; i++) {
    const AzaJson *value = aza_json_get(all, SWITCHES[i]);
    if (aza_json_is(value, AZA_FALSE)) put_setting(old, SWITCHES[i], value);
  }
  if (sound && off && off->count) put_setting(old, "servicesOff", off);
}

static void gather_settings(Old *old) {
  static const char *const SECRETS[][2] = {{"lastfmApi", "lastfm.api"}, {"lastfm", "lastfm.session"}, {"soundcloud", "soundcloud.session"}};
  AzaStr client = old_kv(old, "spotify_client_id");
  if (client.length) {
    AzaJson *value = AZA_PUT(&old->arena, AzaJson);
    *value = (AzaJson){.kind = AZA_STRING, .text = client};
    put_setting(old, "spotifyClientId", value);
  }
  for (size_t i = 0; i < 3; i++) {
    char *secret = stream_secret(old->core, SECRETS[i][1]);
    put_setting(old, SECRETS[i][0], read_old(old, aza_str(secret)));
    free(secret);
  }
  gather_switches(old);
  AZA_EACH(one, each_of(read_old(old, old_kv(old, "app.prefs")), AZA_OBJECT)) {
    put_setting(old, aza_put_format(&old->arena, "app.%.*s", AZA_ARG(one->key)).at, one);
  }
}

// ---- what your devices share, from it -------------------------------------------------------------

// A document as it was last synced, and its version; 0 and NULL when it never was.
static Since last_synced(Old *old, const char *name) {
  Since since = {.changed = old->changed};
  sqlite3_stmt *row = ask_old(old, "SELECT version, data FROM sync_items WHERE name = ?1");
  if (row) sqlite3_bind_text(row, 1, name, -1, SQLITE_TRANSIENT);
  while (next_old(old, row)) {
    AzaStr data = old_str(row, 1);
    since.version = (uint64_t)sqlite3_column_int64(row, 0);
    since.base = data.length ? read_old(old, data) : NULL;
    if (data.length && !since.base) old->bad = true;
  }
  return since;
}

static void bring_old_songs(Old *old, Bringing *b) {
  sqlite3_stmt *row = ask_old(old, "SELECT name, version, data FROM sync_items WHERE name LIKE 'songs/%' AND data IS NOT NULL AND length(data) > 0");
  while (next_old(old, row)) {
    const AzaJson *json = read_old(old, old_str(row, 2));
    if (!json) old->bad = true;
    aza_import_from(b->import, at_version((uint64_t)sqlite3_column_int64(row, 1)));
    if (json) bring_song(b, aza_put_str(b->arena, aza_from(old_str(row, 0), strlen("songs/"))), json);
  }
  aza_import_from(b->import, at_version(0));
}

static void bring_old_playlists(Old *old, Bringing *b) {
  sqlite3_stmt *row = ask_old(old, "SELECT id, doc FROM own_playlists");
  while (next_old(old, row)) {
    AzaStr id = aza_put_str(b->arena, old_str(row, 0));
    const AzaJson *json = read_old(old, old_str(row, 1));
    Since since = last_synced(old, aza_put_format(b->arena, "playlists/%s", id.at).at);
    if (json) bring_playlist(b, id, json, &since);
    else old->bad = true;
  }
  // Deleted here and never told.
  row = ask_old(old, "SELECT substr(key, 18) FROM kv WHERE key LIKE 'playlist.deleted:%' AND value <> ''");
  while (next_old(old, row)) {
    AzaStr id = aza_put_str(b->arena, old_str(row, 0));
    Since since = last_synced(old, aza_put_format(b->arena, "playlists/%s", id.at).at);
    aza_import_record(b->import, "playlists", id);
    aza_import_made(b->import, at_version(since.version));
    aza_import_deleted(b->import, old->changed);
    aza_import_clear(b->import, "entries", id, old->changed);
  }
}

static AzaJson *put_node(Old *old, AzaJson node, const char *key) {
  AzaJson *made = AZA_PUT(&old->arena, AzaJson);
  *made = node;
  made->key = key ? aza_str(key) : AZA_NONE;
  made->next = NULL;
  return made;
}

// A pin as it was synced: by its file's hash where it has one, its cover only from the web, and not downloaded.
static const AzaJson *old_pin(Old *old, const AzaJson *item, AzaStr hash) {
  bool file = hash.at && aza_same(text_at(item, "kind"), AZA_STR("Track")) && aza_same(text_at(item, "source"), AZA_STR("Local"));
  AzaJson *copy = put_node(old, *item, "item");
  const AzaJson **last = &copy->first;
  *last = NULL;
  copy->count = 0;
  AZA_EACH(field, item) {
    AzaJson *kept = put_node(old, *field, NULL);
    kept->key = field->key;
    if (file && aza_same(field->key, AZA_STR("id"))) kept->text = stream_str(stream_remote_id(hash));
    if (aza_same(field->key, AZA_STR("art")) && !aza_starts(aza_json_str(field), AZA_STR("http"))) *kept = (AzaJson){.kind = AZA_NULL, .key = field->key};
    if (aza_same(field->key, AZA_STR("downloaded"))) *kept = (AzaJson){.kind = AZA_FALSE, .key = field->key};
    *last = kept;
    last = &kept->next;
    copy->count++;
  }
  AzaJson *pin = put_node(old, (AzaJson){.kind = AZA_OBJECT, .count = 1, .first = copy}, NULL);
  if (!file) return pin;
  copy->next = put_node(old, (AzaJson){.kind = AZA_STRING, .text = hash}, "hash");
  pin->count = 2;
  return pin;
}

static void bring_old_pins(Old *old, Bringing *b) {
  Since since = last_synced(old, "pins");
  const AzaJson *hashes = read_old(old, old_kv(old, "pins.hashes"));
  AzaJson mine = {.kind = AZA_LISTED};
  const AzaJson **last = &mine.first;
  sqlite3_stmt *row = ask_old(old, "SELECT p.item, t.hash FROM pins p LEFT JOIN tracks t ON t.id = p.id ORDER BY p.position");
  while (next_old(old, row)) {
    const AzaJson *item = each_of(read_old(old, old_str(row, 0)), AZA_OBJECT);
    AzaStr hash = aza_put_str(&old->arena, old_str(row, 1));
    if (!item) {
      old->bad = true;
      continue;
    }
    if (!hash.at && hashes) hash = aza_json_str(aza_json_get(hashes, text_at(item, "id").at));
    AzaJson *pin = (AzaJson *)old_pin(old, item, hash);
    *last = pin;
    last = &pin->next;
    mine.count++;
  }
  bring_pins(b, &mine, &since);
}

static void bring_old_settings(Old *old, Bringing *b) {
  Since since = last_synced(old, "settings");
  for (size_t i = 0; i < old->settings.count; i++) {
    const Entry *one = &old->settings.items[i];
    const AzaJson *before = aza_json_get(since.base, one->key.at);
    bool changed = since.base && !(before && aza_json_same(before, one->value));
    aza_import_record(b->import, "settings", one->key);
    aza_import_at(b->import, changed ? old->changed : at_version(since.version));
    aza_import_value(b->import, "value", v_str(as_text(b->arena, one->value)));
  }
  AZA_EACH(was, each_of(since.base, AZA_OBJECT)) {
    size_t i = 0;
    while (i < old->settings.count && !aza_same(old->settings.items[i].key, was->key)) i++;
    if (i < old->settings.count) continue;
    aza_import_record(b->import, "settings", was->key);
    aza_import_made(b->import, at_version(since.version));
    aza_import_deleted(b->import, old->changed);
  }
}

static bool bring_shared(AzaImport *import, void *context) {
  Old *old = context;
  AzaArena arena = {0};
  Bringing b = {.import = import, .arena = &arena};
  bring_old_songs(old, &b);
  bring_old_playlists(old, &b);
  bring_old_pins(old, &b);
  bring_old_settings(old, &b);
  // Every play, not only the two weeks the old app sent again.
  sqlite3_stmt *row = ask_old(old, "SELECT device, device_name, at, track, hash FROM plays");
  while (next_old(old, row)) {
    bring_play(&b, old_str(row, 0), old_str(row, 1), sqlite3_column_int64(row, 2), old_str(row, 3), old_str(row, 4));
  }
  aza_arena_free(&arena);
  return !old->bad || aza_import_fail(import, "the library from before couldn't be read");
}

// ---- this device's own tables, from it -------------------------------------------------------------

static void gather_covers(Old *old) {
  sqlite3_stmt *row = ask_old(old,
                              "SELECT art FROM tracks WHERE source = 0 AND art NOT LIKE 'node:%' AND art NOT LIKE 'http%'\n"
                              "                UNION SELECT art FROM albums WHERE source = 0 AND art NOT LIKE 'node:%' AND art NOT LIKE 'http%'");
  while (next_old(old, row)) {
    AzaStr name = aza_put_str(&old->arena, old_str(row, 0));
    char hash[65];
    AzaStr path = aza_put_format(&old->arena, "%s/art/%s.jpg", old->core->config.cache, name.at);
    if (!name.at || !aza_sync_add_file(old->core->lib->sync, path.at, hash, NULL)) continue;
    AZA_PUSH(&old->covers, ((Entry){.key = name}));
    AZA_PUSH(&old->cover_hashes, aza_put_str(&old->arena, aza_str(hash)));
  }
}

static AzaValue new_art(const Old *old, AzaStr art) {
  AzaStr node = AZA_STR("node:");
  if (!art.at || aza_starts(art, AZA_STR("http"))) return v_str(art);
  if (aza_starts(art, node)) return v_str(aza_from(art, node.length));
  for (size_t i = 0; i < old->covers.count; i++) {
    if (aza_same(old->covers.items[i].key, art)) return v_str(old->cover_hashes.items[i]);
  }
  return v_null();
}

// What the old app kept by name and id, in its `kv`.
static AzaStr kept_name(Old *old, const char *prefix, AzaStr id) {
  return old_kv(old, aza_put_format(&old->arena, "%s%.*s", prefix, AZA_ARG(id)).at);
}

static void copy_small(Old *old, AzaDb *db) {
  static const char *const SAME[] = {"device.id", "folders", "soundcloud.client_id", "playing.last"};
  sqlite3_stmt *row = ask_old(old, "SELECT key, value FROM kv");
  while (next_old(old, row)) {
    AzaStr key = old_str(row, 0);
    AzaStr value = old_str(row, 1);
    AzaStr resume = AZA_STR("resume:");
    if (!value.at) continue;
    if (aza_starts(key, resume)) {
      bool played = aza_same(value, AZA_STR("done"));
      uint64_t ms = 0;
      if (!played && (!aza_uint(value, &ms) || ms > UINT32_MAX)) ms = 0;
      SQL_RUN(db, "INSERT OR IGNORE INTO episodes VALUES (?1, ?2, ?3)", v_str(aza_from(key, resume.length)), v_int((int64_t)ms), v_int(played));
    }
    if (aza_same(key, AZA_STR("downloads_folder"))) stream_db_set(db, "downloads.folder", value);
    for (size_t i = 0; i < sizeof SAME / sizeof *SAME; i++) {
      if (aza_same(key, aza_str(SAME[i]))) stream_db_set(db, SAME[i], value);
    }
  }
}

static AzaValue sorted(AzaArena *arena, AzaStr text) {
  return v_text(stream_sorting(arena, text));
}

static void copy_tracks(Old *old, AzaDb *db) {
  sqlite3_stmt *row = ask_old(old,
                              "SELECT id, source, path, rel_path, title, artist, artist_id, album, album_id, track_no, disc_no, year, duration_ms, quality, rg_gain, rg_peak,\n"
                              "        art, mtime, size, added_at, downloaded, artists, hash, uploaded, isrc FROM tracks");
  while (next_old(old, row)) {
    AzaArena arena = {0};
    AzaStr id = old_str(row, 0);
    AzaStr path = old_str(row, 2);
    AzaStr hash = old_str(row, 22);
    AzaValue kept = v_null();
    if (!path.at) {
      AzaStr name = kept_name(old, "download:", hash.at && sqlite3_column_int64(row, 1) == 0 ? hash : id);
      // Downloaded and without a file of its own: Spotify's, in its cache. It's made a file when Spotify connects.
      if (name.at) kept = v_str(name);
      else if (sqlite3_column_int64(row, 20)) kept = v_str(AZA_STR(""));
    }
    SQL_RUN(db,
            "INSERT INTO tracks (id, source, path, rel, title, artist, artist_id, album, album_id, track_no, disc_no, year, ms, quality, good, gain, peak,\n"
            "                art, mtime, size, added, kept, artists, hash, isrc, k_title, k_artist, k_album)\n"
            "             VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22, ?23, ?24, ?25, ?26, ?27, ?28)\n"
            "             ON CONFLICT (id) DO UPDATE SET kept = excluded.kept, added = excluded.added, album = excluded.album, album_id = excluded.album_id,\n"
            "                artist_id = excluded.artist_id, artists = excluded.artists, art = excluded.art, isrc = excluded.isrc, ms = excluded.ms",
            v_str(id), old_value(row, 1), old_value(row, 2), old_value(row, 3), old_value(row, 4), old_value(row, 5), old_value(row, 6), old_value(row, 7), old_value(row, 8),
            old_value(row, 9), old_value(row, 10), old_value(row, 11), old_value(row, 12), old_value(row, 13), v_int(stream_quality(old_str(row, 13))), old_value(row, 14),
            old_value(row, 15), new_art(old, old_str(row, 16)), old_value(row, 17), old_value(row, 18), old_value(row, 19), kept, old_value(row, 21), v_str(hash), old_value(row, 24),
            sorted(&arena, old_str(row, 4)), sorted(&arena, old_str(row, 5)), sorted(&arena, old_str(row, 7)));
    if (hash.at && path.at && sqlite3_column_int64(row, 23) == 1) SQL_RUN(db, "INSERT OR IGNORE INTO given (hash) VALUES (?1)", v_str(hash));
    aza_arena_free(&arena);
  }
}

static void copy_albums(Old *old, AzaDb *db) {
  sqlite3_stmt *row = ask_old(old, "SELECT id, source, title, artist, artist_id, year, art, added_at, saved FROM albums");
  while (next_old(old, row)) {
    AzaArena arena = {0};
    SQL_RUN(db, "INSERT OR IGNORE INTO albums (id, source, title, artist, artist_id, year, art, added, saved, whole, k_title) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)",
            old_value(row, 0), old_value(row, 1), old_value(row, 2), old_value(row, 3), old_value(row, 4), old_value(row, 5), new_art(old, old_str(row, 6)), old_value(row, 7),
            old_value(row, 8), v_str(kept_name(old, "album_full:", old_str(row, 0))), sorted(&arena, old_str(row, 2)));
    aza_arena_free(&arena);
  }
}

static void copy_artists(Old *old, AzaDb *db) {
  sqlite3_stmt *row = ask_old(old, "SELECT id, source, name, art, saved FROM artists");
  while (next_old(old, row)) {
    AzaArena arena = {0};
    SQL_RUN(db, "INSERT OR IGNORE INTO artists (id, source, name, art, saved, photo, k_name) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)", old_value(row, 0), old_value(row, 1),
            old_value(row, 2), new_art(old, old_str(row, 3)), old_value(row, 4), v_int(kept_name(old, "artist_photo:", old_str(row, 0)).at != NULL), sorted(&arena, old_str(row, 2)));
    aza_arena_free(&arena);
  }
}

// Rows as they are, from one table to another.
static void copy_rows(Old *old, AzaDb *db, const char *from, const char *to) {
  sqlite3_stmt *row = ask_old(old, from);
  while (next_old(old, row)) {
    AzaValue values[16];
    int count = sqlite3_column_count(row);
    for (int i = 0; i < count; i++) values[i] = old_value(row, i);
    aza_sql_values(db, to, values, (size_t)count);
  }
}

static void put_numbers(AzaJsonOut *out, const char *key, const uint32_t *numbers, size_t count) {
  aza_json_key(out, key);
  aza_json_open_list(out);
  for (size_t i = 0; i < count; i++) aza_json_put_uint(out, numbers[i]);
  aza_json_close_list(out);
}

// The old queue held its songs whole. Any the library doesn't know, it does now.
static void copy_queue(Old *old, AzaDb *db) {
  const AzaJson *v = read_old(old, old_kv(old, "queue"));
  const AzaJson *entries = each_of(aza_json_get(v, "entries"), AZA_LISTED);
  if (!entries) return;
  StreamIds ids = {0};
  AZA_LIST(uint32_t) order = {0};
  AZA_LIST(uint32_t) added = {0};
  AZA_LIST(uint32_t) autoplay = {0};
  AZA_EACH(entry, entries) {
    StreamTrack track;
    uint64_t place;
    if (!stream_read_track(&old->arena, aza_json_at(entry, 0), &track)) continue;
    if (track.source != STREAM_LOCAL) {
      StreamStreamed row = stream_as_streamed(&track);
      stream_db_streamed(db, &row);
    }
    if (aza_json_true(aza_json_at(entry, 1))) AZA_PUSH(&added, (uint32_t)ids.count);
    const AzaJson *number = aza_json_at(entry, 2);
    bool known = aza_json_is(number, AZA_NUMBER) && aza_uint(number->text, &place) && place <= UINT32_MAX;
    AZA_PUSH(&order, known ? (uint32_t)place : UINT32_MAX);
    AZA_PUSH(&ids, track.id);
  }
  AZA_EACH(place, each_of(aza_json_get(v, "autoplay"), AZA_LISTED)) AZA_PUSH(&autoplay, (uint32_t)aza_json_int(place, 0));
  AzaBuf json = {0};
  AzaJsonOut out = {.buf = &json};
  aza_json_open(&out);
  aza_json_key(&out, "ids");
  aza_json_open_list(&out);
  for (size_t i = 0; i < ids.count; i++) aza_json_put_str(&out, stream_str(ids.items[i]));
  aza_json_close_list(&out);
  put_numbers(&out, "order", order.items, order.count);
  put_numbers(&out, "user", added.items, added.count);
  put_numbers(&out, "autoplay", autoplay.items, autoplay.count);
  aza_json_key(&out, "shuffle");
  aza_json_put_bool(&out, aza_json_true(aza_json_get(v, "shuffle")));
  aza_json_key(&out, "repeat");
  aza_json_put_bool(&out, aza_same(text_at(v, "repeat"), AZA_STR("One")));
  aza_json_key(&out, "context_title");
  aza_json_put_str(&out, aza_json_str(aza_json_get(v, "context_title")));
  aza_json_key(&out, "context_id");
  aza_json_put_str(&out, aza_json_str(aza_json_get(v, "context_id")));
  aza_json_close(&out);
  stream_db_set(db, "queue", aza_all(&json));
  uint64_t ms = 0;
  uint8_t place[8];
  if (!aza_uint(old_kv(old, "queue.position"), &ms) || ms > UINT32_MAX) ms = 0;
  aza_put_le32(place, (uint32_t)aza_json_int(aza_json_get(v, "current"), 0));
  aza_put_le32(place + 4, (uint32_t)ms);
  aza_write_file(aza_put_format(&old->arena, "%s/place", old->core->config.data).at, aza_bytes(place, 8), NULL);
  aza_free(&json);
  free(ids.items);
  free(order.items);
  free(added.items);
  free(autoplay.items);
}

// In one write.
static bool bring_own(AzaDb *db, void *context) {
  Old *old = context;
  if (aza_one_int(db, 0, "SELECT 1 FROM kv WHERE key = 'imported'", "")) return aza_db_good(db);
  copy_small(old, db);
  copy_tracks(old, db);
  copy_albums(old, db);
  copy_artists(old, db);
  copy_rows(old, db, "SELECT id, name, owner, art, description, snapshot, tracks_snapshot, made_for_you, position FROM playlists",
            "INSERT OR IGNORE INTO lists (id, name, owner, art, description, snapshot, songs_snapshot, made_for_you, position) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)");
  copy_rows(old, db, "SELECT playlist_id, position, track_id FROM playlist_tracks", "INSERT OR IGNORE INTO list_songs VALUES (?1, ?2, ?3)");
  copy_rows(old, db, "SELECT id, title, publisher, art, description, saved, position FROM shows",
            "INSERT OR IGNORE INTO shows (id, title, publisher, art, description, saved, position) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7)");
  copy_rows(old, db, "SELECT id, item, played_at * 1000 FROM recents", "INSERT OR IGNORE INTO recents VALUES (?1, ?2, ?3)");
  copy_rows(old, db, "SELECT id, item, at FROM searched", "INSERT OR IGNORE INTO picked VALUES (?1, ?2, ?3)");
  copy_rows(old, db, "SELECT artist, track, album, timestamp, duration FROM scrobbles", "INSERT INTO scrobbles (artist, track, album, at, seconds) VALUES (?1, ?2, ?3, ?4, ?5)");
  copy_queue(old, db);
  stream_db_set(db, "scan.version", AZA_STR("6"));
  stream_db_set(db, "imported", AZA_STR("1"));
  if (old->bad) aza_fail(aza_db_error(db), AZA_MALFORMED, "the library from before couldn't be read");
  return aza_db_good(db);
}

static char *old_path(const StreamCore *core) {
  AzaBuf path = {0};
  aza_add_format(&path, "%s/library.sqlite", core->config.data);
  return path.at;
}

static void free_old(Old *old) {
  sqlite3_close(old->db);
  free(old->path);
  free(old->settings.items);
  free(old->covers.items);
  free(old->cover_hashes.items);
  aza_arena_free(&old->arena);
}

bool stream_bring_in(StreamCore *core, AzaError *error) {
  aza_sync_importer(core->lib->sync, bring_item, NULL);
  char *imported = stream_library_get(core->lib, "imported");
  bool done = imported != NULL;
  free(imported);
  Old old = {.core = core, .path = old_path(core)};
  if (!done && aza_exists(old.path)) {
    uint64_t file = written_ms(old.path);
    uint64_t log = written_ms(aza_put_format(&old.arena, "%s-wal", old.path).at);
    old.changed = at_ms(file > log ? file : log);
    gather_settings(&old);
    bool ran;
    AzaError why = {0};
    bool shared = !old.bad && aza_sync_import_local(core->lib->sync, "before-sync", bring_shared, &old, &ran, &why);
    old.bad = false;
    gather_covers(&old);
    bool own = !old.bad && aza_write(core->lib->store, bring_own, &old, &why);
    if (!shared || !own) {
      // It's tried again at the next start: the old file stays as it is.
      aza_log("the library from before couldn't be read (%d, %d)", shared, own);
      stream_say(core, "Part of your library from before the update couldn’t be read. It’s kept, and tried again next time.");
    }
  }
  free_old(&old);
  (void)error;
  return true;
}

// ---- downloads from before they had names, and playlists from before they had dates -----------------

typedef struct {
  StreamId id;
  const char *hash;
  const char *rel;
  int64_t size;
} Lying;

typedef struct {
  AzaArena arena;
  AZA_LIST(Lying) songs;
} AllLying;

static bool read_lying(AzaDb *db, void *context) {
  AllLying *its = context;
  AzaQuery *query = aza_query(
      db, "SELECT id, hash, ifnull(rel, ''), ifnull(size, 0) FROM tracks WHERE source = 0 AND path IS NULL AND hash IS NOT NULL AND ifnull(kept, '') = ''", "");
  while (aza_next(query)) {
    Lying one = {
        .id = stream_id_str(aza_col_str(query, 0)),
        .hash = aza_put_text(&its->arena, aza_col_str(query, 1)),
        .rel = aza_put_text(&its->arena, aza_col_str(query, 2)),
        .size = aza_col_int(query, 3),
    };
    AZA_PUSH(&its->songs, one);
  }
  return aza_db_good(db);
}

static bool adopt(StreamCore *core, const Lying *one, const char *path) {
  if (aza_file_size(path) != one->size) return false;
  AzaBuf name = {0};
  bool good = stream_keep_file(core, path, one->rel, &name, NULL);
  if (good) stream_library_keep(core->lib, one->id, name.at);
  aza_free(&name);
  return good;
}

// Songs that lie here from before downloads had names: those the Mac once sent over Wi-Fi, and `<hash>.<ext>` in the
// app's own folder. They become downloads instead of being fetched.
void stream_adopt_old_files(StreamCore *core) {
  AllLying all = {0};
  const char *music = core->config.old_music && aza_exists(core->config.old_music) ? core->config.old_music : NULL;
  AzaStr plain = aza_put_format(&all.arena, "%s/Downloads", core->config.data);
  if (music || aza_exists(plain.at)) stream_library_read(core->lib, read_lying, &all);
  for (size_t i = 0; i < all.songs.count; i++) {
    const Lying *one = &all.songs.items[i];
    const char *slash = strrchr(one->rel, '/');
    const char *dot = strrchr(slash ? slash : one->rel, '.');
    if (music && one->rel[0] && adopt(core, one, aza_put_format(&all.arena, "%s/%s", music, one->rel).at)) continue;
    adopt(core, one, aza_put_format(&all.arena, "%s/%s%s", plain.at, one->hash, dot ? dot : "").at);
  }
  free(all.songs.items);
  aza_arena_free(&all.arena);
}

static bool write_dates(AzaTx *tx, void *context) {
  const StreamTexts *ids = context;
  // Before anything made since the update.
  for (size_t i = 0; i < ids->count; i++) aza_set_field(tx, "playlists", ids->items[i], "made", v_int(1700000000000 - (int64_t)i));
  stream_db_set(aza_tx_db(tx), "dated", AZA_STR("1"));
  return aza_db_good(aza_tx_db(tx));
}

// Your playlists had an order here and no dates: they get dates that keep it.
void stream_date_old_playlists(StreamCore *core) {
  char *dated = stream_library_get(core->lib, "dated");
  Old old = {.core = core, .path = old_path(core)};
  if (!dated && aza_exists(old.path)) {
    StreamTexts ids = {0};
    sqlite3_stmt *row = ask_old(&old, "SELECT id FROM own_playlists ORDER BY position, id");
    while (next_old(&old, row)) AZA_PUSH(&ids, aza_put_str(&old.arena, old_str(row, 0)));
    // One that can't be read now is tried again the next time.
    if (!old.bad) stream_library_share(core->lib, write_dates, &ids);
    free(ids.items);
  }
  free(dated);
  free_old(&old);
}
