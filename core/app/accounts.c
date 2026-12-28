// Whose library this is. Each aza account has one of its own on this device: signing in with another starts afresh,
// and the first one's is still there for whoever signs in with it again.
#include "core.h"

#include <stdlib.h>

// `accounts.json`, beside the libraries: {"now": the library in use, empty for the first, which was there before any
// account; "names": each account's, by its identity; "device": for a library that's about to be made}.
typedef struct {
  const char *key;
  const char *value;
} Pair;
typedef AZA_LIST(Pair) Pairs;

typedef struct {
  AzaArena arena;
  const char *now;
  Pairs names;
  Pairs device;
} Accounts;

// What belongs to the device, not to an account, and goes along into a new library.
static const char *const DEVICE[] = {"device.id", "folders", "downloads.folder", "downloads.leaving"};

static void read_pairs(AzaArena *arena, const AzaJson *json, Pairs *pairs) {
  AZA_EACH(one, aza_json_is(json, AZA_OBJECT) ? json : NULL) {
    if (aza_json_str(one).at) AZA_PUSH(pairs, ((Pair){.key = aza_put_text(arena, one->key), .value = aza_json_str(one).at}));
  }
}

static void accounts_path(const char *data, AzaBuf *path) {
  aza_add_format(path, "%s/accounts.json", data);
}

static Accounts read_accounts(const char *data) {
  Accounts accounts = {.now = ""};
  AzaBuf path = {0};
  AzaBuf text = {0};
  accounts_path(data, &path);
  if (aza_read_file(&text, path.at, NULL)) {
    const AzaJson *all = aza_json_read(&accounts.arena, aza_all(&text), NULL);
    AzaStr now = aza_json_str(aza_json_get(all, "now"));
    if (now.at) accounts.now = now.at;
    read_pairs(&accounts.arena, aza_json_get(all, "names"), &accounts.names);
    read_pairs(&accounts.arena, aza_json_get(all, "device"), &accounts.device);
  }
  aza_free(&path);
  aza_free(&text);
  return accounts;
}

static void free_accounts(Accounts *accounts) {
  free(accounts->names.items);
  free(accounts->device.items);
  aza_arena_free(&accounts->arena);
}

static void put_pair(Pairs *pairs, const char *key, const char *value) {
  size_t at = 0;
  while (at < pairs->count && strcmp(pairs->items[at].key, key) < 0) at++;
  if (at < pairs->count && strcmp(pairs->items[at].key, key) == 0) {
    pairs->items[at].value = value;
    return;
  }
  AZA_PUSH(pairs, ((Pair){0}));
  memmove(pairs->items + at + 1, pairs->items + at, (pairs->count - at - 1) * sizeof *pairs->items);
  pairs->items[at] = (Pair){.key = key, .value = value};
}

static void write_pairs(AzaJsonOut *out, const char *key, const Pairs *pairs) {
  aza_json_key(out, key);
  aza_json_open(out);
  for (size_t i = 0; i < pairs->count; i++) {
    aza_json_key(out, pairs->items[i].key);
    aza_json_put_text(out, pairs->items[i].value);
  }
  aza_json_close(out);
}

// Whole or not at all: this says which library is whose.
static bool write_accounts(const char *data, const Accounts *accounts, AzaError *error) {
  AzaBuf path = {0};
  AzaBuf text = {0};
  AzaJsonOut out = {.buf = &text};
  aza_json_open(&out);
  aza_json_key(&out, "now");
  aza_json_put_text(&out, accounts->now);
  write_pairs(&out, "names", &accounts->names);
  write_pairs(&out, "device", &accounts->device);
  aza_json_close(&out);
  accounts_path(data, &path);
  bool good = aza_write_file(path.at, aza_all(&text), error);
  aza_free(&path);
  aza_free(&text);
  return good;
}

void stream_library_place(const char *data, AzaBuf *database, AzaBuf *files) {
  Accounts accounts = read_accounts(data);
  const char *dash = accounts.now[0] ? "-" : "";
  aza_add_format(database, "%s/stream%s%s.db", data, dash, accounts.now);
  aza_add_format(files, "%s/files%s%s", data, dash, accounts.now);
  free_accounts(&accounts);
}

// Gives a library that was just made for an account what the device keeps, and leaves the old app's data to the
// first.
void stream_begin_library(const char *data, StreamLibrary *lib) {
  Accounts accounts = read_accounts(data);
  char *imported = stream_library_get(lib, "imported");
  if (accounts.now[0] && !imported) {
    for (size_t i = 0; i < accounts.device.count; i++) stream_library_set(lib, accounts.device.items[i].key, accounts.device.items[i].value);
    stream_library_set(lib, "imported", "1");
  }
  free(imported);
  free_accounts(&accounts);
}

static const char *name_for(Accounts *accounts, const char *identity) {
  for (size_t i = 0; i < accounts->names.count; i++) {
    if (strcmp(accounts->names.items[i].key, identity) == 0) return accounts->names.items[i].value;
  }
  AzaBuf name = {0};
  for (const char *c = identity; *c && name.length < 16; c++) {
    if ((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z')) aza_add_byte(&name, (uint8_t)*c);
  }
  const char *kept = aza_put_text(&accounts->arena, aza_all(&name));
  aza_free(&name);
  return kept;
}

// Whether this library is `identity`'s, or becomes it. `its` is false when it's another account's: then the next one
// opened is `identity`'s own.
bool stream_is_for(StreamCore *core, const char *identity, bool *its, AzaError *error) {
  const char *data = core->config.data;
  char *whose = stream_library_get(core->lib, "account");
  *its = !whose || strcmp(whose, identity) == 0;
  bool known = whose != NULL;
  free(whose);
  if (known && *its) return true;
  Accounts accounts = read_accounts(data);
  if (known) {
    accounts.now = name_for(&accounts, identity);
    accounts.device.count = 0;
    for (size_t i = 0; i < sizeof DEVICE / sizeof *DEVICE; i++) {
      char *value = stream_library_get(core->lib, DEVICE[i]);
      if (value) put_pair(&accounts.device, DEVICE[i], aza_put_text(&accounts.arena, aza_str(value)));
      free(value);
    }
  } else {
    stream_library_set(core->lib, "account", identity);
  }
  put_pair(&accounts.names, identity, accounts.now);
  bool good = write_accounts(data, &accounts, error);
  free_accounts(&accounts);
  return good;
}

typedef struct {
  AzaArena arena;
  StreamTexts kept;
} Away;

static bool put_songs_away(AzaDb *db, void *context) {
  Away *its = context;
  AzaQuery *query = aza_query(db, "SELECT kept FROM tracks WHERE source = 0 AND path IS NULL AND kept > ''", "");
  while (aza_next(query)) AZA_PUSH(&its->kept, aza_put_str(&its->arena, aza_col_str(query, 0)));
  aza_sql(db, "DELETE FROM tracks WHERE source = 0 AND path IS NULL", "");
  aza_sql(db, "DELETE FROM albums WHERE source = 0 AND id NOT IN (SELECT album_id FROM tracks WHERE album_id IS NOT NULL)", "");
  aza_sql(db,
          "DELETE FROM artists WHERE source = 0 AND id NOT IN (SELECT artist_id FROM tracks WHERE artist_id IS NOT NULL)\n"
          "                AND id NOT IN (SELECT artist_id FROM albums WHERE artist_id IS NOT NULL)",
          "");
  return aza_db_good(db);
}

static bool is_put_away(StreamCore *core) {
  char *away = stream_library_get(core->lib, "put_away");
  bool is = away && strcmp(away, "1") == 0;
  free(away);
  return is;
}

// Signed out: songs that are only in the account aren't shown any more, and their downloads go. They're back with
// the next sign-in. What this device has of its own stays, and so do pins, playlists and settings.
void stream_put_away(StreamCore *core) {
  // Never signed in, or put away already.
  char *account = stream_library_get(core->lib, "account");
  bool signed_in = account != NULL;
  free(account);
  if (!signed_in || is_put_away(core)) return;
  Away away = {0};
  stream_library_write(core->lib, put_songs_away, &away);
  for (size_t i = 0; i < away.kept.count; i++) stream_drop_kept(core, away.kept.items[i].at);
  free(away.kept.items);
  aza_arena_free(&away.arena);
  stream_library_set(core->lib, "put_away", "1");
  stream_files_moved(core);
}

// Signed in again: they're shown again.
void stream_bring_back(StreamCore *core) {
  if (!is_put_away(core)) return;
  LIBRARY_RUN(core->lib, "INSERT OR IGNORE INTO arrived SELECT id FROM songs WHERE ?1", v_int(1));
  stream_library_set(core->lib, "put_away", "");
}
