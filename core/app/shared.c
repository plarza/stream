// What stays the same on every device signed in to one aza account: settings, pins, plays, what's playing, and
// your files.
#include "core.h"

#include <CommonCrypto/CommonDigest.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct {
  char *key;
  char *json;       // NULL: back to its default
  // Of one that was changed here and may not be in the library as read:
  uint64_t number;
  bool written;
  uint64_t version;  // the store's by then
} Setting;
typedef AZA_LIST(Setting) SettingList;

enum { NORMALIZATION = 1 << 8, AUTOPLAY = 1 << 9, SCROBBLING = 1 << 10, MIXING = 1 << 11 };  // beside the services that are off
enum { SWITCHED_ON = NORMALIZATION | AUTOPLAY | SCROBBLING | MIXING };  // unless told otherwise

struct StreamShared {
  StreamCore *core;
  pthread_mutex_t lock;
  SettingList kept;     // as last read from the library, when it was at `version`
  uint64_t version;
  SettingList changed;  // here, and shown before it's written
  uint64_t numbers;
  uint32_t to_give;     // files the engine hasn't been pointed at yet, and their bytes
  uint64_t bytes_to_give;
  int64_t full_at;      // how many files were still to be sent when the account said it's full; below 0: it isn't
  bool told_signed_out;

  _Atomic uint32_t switches;
  _Atomic bool following;
  _Atomic bool arrived_once;
  AzaPlace preferences;
  AzaPlace files;
  AzaPlace folders;
  StreamAgain settings_again;
  StreamAgain playing_again;
  StreamAgain theirs_again;
  StreamAgain arrived_again;
  StreamAgain files_again;
  AzaWatch *watches[3];

  AzaThread *sending;  // points the engine at your files, while an account is followed
  AzaCancel *stop;
  AzaSignal *send;
};

// ---- settings -------------------------------------------------------------------------------------

static Setting *find_setting(const SettingList *list, const char *key) {
  for (size_t i = 0; i < list->count; i++) {
    if (strcmp(list->items[i].key, key) == 0) return &list->items[i];
  }
  return NULL;
}

static void free_settings(SettingList *list) {
  for (size_t i = 0; i < list->count; i++) {
    free(list->items[i].key);
    free(list->items[i].json);
  }
  free(list->items);
  *list = (SettingList){0};
}

// With the lock held: as it is now, what was changed here on top. NULL: at its default.
static const char *value_of(const StreamShared *shared, const char *key) {
  const Setting *changed = find_setting(&shared->changed, key);
  if (changed) return changed->json;
  const Setting *kept = find_setting(&shared->kept, key);
  return kept ? kept->json : NULL;
}

AzaStr stream_setting(StreamCore *core, AzaArena *arena, const char *key) {
  pthread_mutex_lock(&core->shared->lock);
  AzaStr json = aza_put_str(arena, aza_str(value_of(core->shared, key)));
  pthread_mutex_unlock(&core->shared->lock);
  return json;
}

static const AzaJson *read_value(const StreamShared *shared, AzaArena *arena, const char *key) {
  const char *json = value_of(shared, key);
  return json ? aza_json_read(arena, aza_str(json), NULL) : NULL;
}

static const char *const SERVICES[] = {[STREAM_LOCAL] = "files", [STREAM_SPOTIFY] = "spotify", [STREAM_SOUNDCLOUD] = "soundcloud"};

// A switch is there only when it isn't at its default. One that isn't what it should be: all are at theirs, as
// every device has it.
static uint32_t read_switches(const StreamShared *shared, AzaArena *arena) {
  static const struct { const char *key; uint32_t bit; } switches[] = {{"normalization", NORMALIZATION}, {"autoplay_similar", AUTOPLAY}, {"scrobbling", SCROBBLING}, {"mixing", MIXING}};
  const uint32_t all = SWITCHED_ON;
  uint32_t now = all;
  for (size_t i = 0; i < sizeof switches / sizeof *switches; i++) {
    const AzaJson *value = read_value(shared, arena, switches[i].key);
    if (!value) continue;
    if (!aza_json_is(value, AZA_TRUE) && !aza_json_is(value, AZA_FALSE)) return all;
    if (!aza_json_true(value)) now &= ~switches[i].bit;
  }
  const AzaJson *off = read_value(shared, arena, "servicesOff");
  if (off && !aza_json_is(off, AZA_LISTED)) return all;
  AZA_EACH(name, off) {
    int source = 0;
    while (source < STREAM_SOURCES && !aza_same(aza_json_str(name), aza_str(SERVICES[source]))) source++;
    if (source == STREAM_SOURCES) return all;
    now |= 1u << source;
  }
  return now;
}

static int by_key(const void *a, const void *b) {
  return strcmp(((const StreamAppPreference *)a)->key, ((const StreamAppPreference *)b)->key);
}

static uint32_t put_app(const StreamShared *shared, AzaArena *arena, const SettingList *list, bool here, StreamAppPreference *all, uint32_t count) {
  for (size_t i = 0; i < list->count; i++) {
    const Setting *one = &list->items[i];
    if (strncmp(one->key, "app.", 4) != 0 || !one->json || (!here && find_setting(&shared->changed, one->key))) continue;
    all[count].key = aza_put_text(arena, aza_str(one->key + 4));
    all[count++].json = aza_put_text(arena, aza_str(one->json));
  }
  return count;
}

static bool same_preferences(const StreamPreferences *a, const StreamPreferences *b) {
  if (a->normalization != b->normalization || a->autoplay != b->autoplay || a->scrobbling != b->scrobbling || a->mixing != b->mixing || a->services_off != b->services_off) return false;
  if (a->app_count != b->app_count) return false;
  for (uint32_t i = 0; i < a->app_count; i++) {
    if (strcmp(a->app[i].key, b->app[i].key) != 0 || strcmp(a->app[i].json, b->app[i].json) != 0) return false;
  }
  return true;
}

// Shows the settings as they are now. Memory only: this is for the main thread too.
static void show_settings(StreamCore *core) {
  StreamShared *shared = core->shared;
  AzaArena scratch = {0};
  AzaArena *arena;
  StreamPreferences *preferences = aza_snap_with_arena(sizeof *preferences, &arena);
  pthread_mutex_lock(&shared->lock);
  uint32_t switches = read_switches(shared, &scratch);
  StreamAppPreference *app = AZA_PUTS(arena, StreamAppPreference, shared->kept.count + shared->changed.count + 1);
  uint32_t count = put_app(shared, arena, &shared->kept, false, app, 0);
  count = put_app(shared, arena, &shared->changed, true, app, count);
  uint32_t before = atomic_exchange(&shared->switches, switches);
  pthread_mutex_unlock(&shared->lock);
  if (count) qsort(app, count, sizeof *app, by_key);
  *preferences = (StreamPreferences){
      .normalization = switches & NORMALIZATION,
      .autoplay = switches & AUTOPLAY,
      .scrobbling = switches & SCROBBLING,
      .mixing = switches & MIXING,
      .services_off = switches & 0xff,
      .app = count ? app : NULL,
      .app_count = count,
  };
  aza_arena_free(&scratch);
  const StreamPreferences *last = aza_look(&shared->preferences);
  bool same = last && same_preferences(last, preferences);
  aza_snap_drop(last);
  if (same) {
    aza_snap_drop(preferences);
  } else {
    aza_publish(&shared->preferences, preferences);
    stream_tell(core, STREAM_PREFERENCES);
  }
  StreamPlaying *playing = atomic_load(&core->playing);
  if (playing) stream_playing_set_mixing(playing, switches & MIXING);
  if ((before & 0xff) != (switches & 0xff)) stream_feeds_moved(core, STREAM_FEEDS_ALL);
}

uint32_t stream_off(StreamCore *core) {
  return atomic_load(&core->shared->switches) & 0xff;
}

bool stream_switch_normalization(StreamCore *core) {
  return atomic_load(&core->shared->switches) & NORMALIZATION;
}

bool stream_switch_mixing(StreamCore *core) {
  return atomic_load(&core->shared->switches) & MIXING;
}

bool stream_switch_autoplay(StreamCore *core) {
  return atomic_load(&core->shared->switches) & AUTOPLAY;
}

bool stream_switch_scrobbling(StreamCore *core) {
  return atomic_load(&core->shared->switches) & SCROBBLING;
}

// As serde writes it, so that nobody writes a record again for nothing. NULL for what isn't JSON.
static char *plain_json(AzaStr json) {
  AzaArena arena = {0};
  AzaBuf buf = {0};
  const AzaJson *value = json.at ? aza_json_read(&arena, json, NULL) : NULL;
  if (value) aza_json_put_sorted(&(AzaJsonOut){.buf = &buf}, value);
  aza_arena_free(&arena);
  return buf.at;
}

typedef struct {
  SettingList list;
} ReadSettings;

static bool read_settings(AzaDb *db, void *context) {
  ReadSettings *its = context;
  AzaQuery *query = aza_query(db, "SELECT id, value FROM settings", "");
  while (aza_next(query)) {
    char *json = plain_json(aza_col_str(query, 1));
    if (json) AZA_PUSH(&its->list, ((Setting){.key = aza_text(aza_col_str(query, 0)), .json = json}));
  }
  return aza_db_good(db);
}

// Takes up the settings as they are in the library.
static void take_settings(StreamCore *core) {
  StreamShared *shared = core->shared;
  ReadSettings now = {0};
  uint64_t version = aza_store_version(core->lib->store);
  if (!stream_library_read(core->lib, read_settings, &now)) return free_settings(&now.list);
  pthread_mutex_lock(&shared->lock);
  bool late = version < shared->version;  // somebody read them after this did
  SettingList before = late ? now.list : shared->kept;
  if (!late) {
    shared->kept = now.list;
    shared->version = version;
  }
  // What was read after it was written is what it is now.
  size_t kept = 0;
  for (size_t i = 0; i < shared->changed.count; i++) {
    Setting *one = &shared->changed.items[i];
    if (one->written && version >= one->version) {
      free(one->key);
      free(one->json);
    } else {
      shared->changed.items[kept++] = *one;
    }
  }
  shared->changed.count = kept;
  pthread_mutex_unlock(&shared->lock);
  free_settings(&before);
  show_settings(core);
  stream_accounts_take(core);
}

typedef struct {
  StreamSettingChange *changes;
  size_t count;
  uint64_t number;
} Changing;

static bool write_settings(AzaTx *tx, void *context) {
  const Changing *its = context;
  for (size_t i = 0; i < its->count; i++) {
    AzaStr key = aza_str(its->changes[i].key);
    if (its->changes[i].json.at) aza_insert(tx, "settings", key, &(AzaSet){"value", v_str(its->changes[i].json)}, 1);
    else aza_erase(tx, "settings", key);
  }
  return aza_db_good(aza_tx_db(tx));
}

static bool change_settings(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  Changing *its = STREAM_WITH(Changing, ask);
  stream_library_share(core->lib, write_settings, its);
  uint64_t version = aza_store_version(core->lib->store);
  pthread_mutex_lock(&core->shared->lock);
  for (size_t i = 0; i < core->shared->changed.count; i++) {
    Setting *one = &core->shared->changed.items[i];
    if (one->number != its->number) continue;
    one->written = true;
    one->version = version;
  }
  pthread_mutex_unlock(&core->shared->lock);
  take_settings(core);
  return true;
}

void stream_change_settings(StreamCore *core, const StreamSettingChange *changes, size_t count) {
  StreamShared *shared = core->shared;
  if (!count) return;
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Changing));
  Changing *its = STREAM_WITH(Changing, ask);
  ask->quiet = true;
  its->count = count;
  its->changes = AZA_PUTS(&ask->arena, StreamSettingChange, count);
  for (size_t i = 0; i < count; i++) {
    char *json = plain_json(changes[i].json);
    its->changes[i].key = aza_put_text(&ask->arena, aza_str(changes[i].key));
    its->changes[i].json = aza_put_str(&ask->arena, aza_str(json));
    free(json);
  }
  pthread_mutex_lock(&shared->lock);
  its->number = ++shared->numbers;
  for (size_t i = 0; i < count; i++) {
    Setting *one = find_setting(&shared->changed, its->changes[i].key);
    if (!one) {
      AZA_PUSH(&shared->changed, ((Setting){.key = aza_text(aza_str(its->changes[i].key))}));
      one = &shared->changed.items[shared->changed.count - 1];
    }
    free(one->json);
    one->json = aza_text(its->changes[i].json);
    one->number = its->number;
    one->written = false;
  }
  pthread_mutex_unlock(&shared->lock);
  show_settings(core);
  stream_ask_in_order(ask, change_settings);
}

const StreamPreferences *stream_preferences(const StreamCore *core) {
  return aza_look(&core->shared->preferences);
}

static AzaStr off_json(AzaArena *arena, uint32_t off) {
  AzaBuf buf = {0};
  AzaJsonOut out = {.buf = &buf};
  aza_json_open_list(&out);
  for (int source = 0; source < STREAM_SOURCES; source++) {
    if (off >> source & 1) aza_json_put_text(&out, SERVICES[source]);
  }
  aza_json_close_list(&out);
  AzaStr json = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return json;
}

void stream_set_preferences(StreamCore *core, const StreamPreferences *p) {
  uint32_t now = atomic_load(&core->shared->switches);
  uint32_t off = p->services_off & ((1u << STREAM_SOURCES) - 1);
  AzaArena arena = {0};
  StreamSettingChange changes[5];
  size_t count = 0;
  AzaStr no = AZA_STR("false");  // on is every switch's default
  if (p->normalization != !!(now & NORMALIZATION)) changes[count++] = (StreamSettingChange){"normalization", p->normalization ? AZA_NONE : no};
  if (p->autoplay != !!(now & AUTOPLAY)) changes[count++] = (StreamSettingChange){"autoplay_similar", p->autoplay ? AZA_NONE : no};
  if (p->scrobbling != !!(now & SCROBBLING)) changes[count++] = (StreamSettingChange){"scrobbling", p->scrobbling ? AZA_NONE : no};
  if (p->mixing != !!(now & MIXING)) changes[count++] = (StreamSettingChange){"mixing", p->mixing ? AZA_NONE : no};
  if (off != (now & 0xff)) changes[count++] = (StreamSettingChange){"servicesOff", off ? off_json(&arena, off) : AZA_NONE};
  stream_change_settings(core, changes, count);
  aza_arena_free(&arena);
}

void stream_set_app_preference(StreamCore *core, const char *key, const char *json) {
  AzaBuf name = {0};
  aza_add_format(&name, "app.%s", key);
  stream_change_settings(core, &(StreamSettingChange){name.at, aza_str(json)}, 1);
  aza_free(&name);
}

// ---- pins -----------------------------------------------------------------------------------------

typedef struct {
  StreamId id;
  const char *hash;    // or NULL
  AzaStr row;
  AzaStr json;
} Pin;

static bool write_pin(AzaTx *tx, void *context) {
  const Pin *pin = context;
  AzaArena arena = {0};
  AzaStr last = aza_one_str(aza_tx_db(tx), &arena, "SELECT max(position) FROM pins", "");
  AzaSet fields[] = {{"position", v_str(aza_order_between(&arena, last, AZA_NONE))}, {"item", v_str(pin->json)}, {"hash", v_text(pin->hash)}};
  aza_insert(tx, "pins", pin->row, fields, 3);
  aza_arena_free(&arena);
  return aza_db_good(aza_tx_db(tx));
}

// A pin goes by a file's hash, since its id is another on each device.
void stream_pin(StreamCore *core, const StreamItem *of) {
  AzaArena arena = {0};
  AzaBuf json = {0};
  StreamItem item = *of;
  Pin pin = {0};
  if (item.kind == STREAM_TRACK && item.source == STREAM_LOCAL) pin.hash = stream_hash_now(core, &arena, item.id);
  if (pin.hash) item.id = stream_remote_id(aza_str(pin.hash));
  if (item.art && strncmp(item.art, "http", 4) != 0) item.art = NULL;
  item.downloaded = false;
  stream_write_item(&(AzaJsonOut){.buf = &json}, &item);
  pin.json = aza_all(&json);
  pin.row = stream_replace(&arena, stream_str(item.id), AZA_STR("/"), AZA_STR("%2F"));
  stream_library_share(core->lib, write_pin, &pin);
  aza_free(&json);
  aza_arena_free(&arena);
}

static bool erase_pin(AzaTx *tx, void *context) {
  const Pin *pin = context;
  AzaArena arena = {0};
  StreamTexts rows = {0};
  AzaQuery *query = aza_query(aza_tx_db(tx), "SELECT id, item ->> 'id', hash FROM pins", "");
  while (aza_next(query)) {
    bool same = aza_same(aza_col_str(query, 1), stream_str(pin->id)) || (pin->hash && aza_same(aza_col_str(query, 2), aza_str(pin->hash)));
    if (same) AZA_PUSH(&rows, aza_put_str(&arena, aza_col_str(query, 0)));
  }
  for (size_t i = 0; i < rows.count; i++) aza_erase(tx, "pins", rows.items[i]);
  free(rows.items);
  aza_arena_free(&arena);
  return aza_db_good(aza_tx_db(tx));
}

void stream_unpin(StreamCore *core, StreamId id) {
  AzaArena arena = {0};
  Pin pin = {.id = id, .hash = stream_library_hash(core->lib, &arena, id)};
  stream_library_share(core->lib, erase_pin, &pin);
  aza_arena_free(&arena);
}

// The same object with another `id`.
static AzaStr with_id(AzaArena *arena, AzaStr json, AzaStr id) {
  const AzaJson *item = aza_json_read(arena, json, NULL);
  AzaBuf buf = {0};
  AzaJson changed = {.kind = AZA_OBJECT, .count = 1};
  AzaJson *new_id = AZA_PUT(arena, AzaJson);
  *new_id = (AzaJson){.kind = AZA_STRING, .key = AZA_STR("id"), .text = id};
  changed.first = new_id;
  AZA_EACH(field, aza_json_is(item, AZA_OBJECT) ? item : NULL) {
    if (aza_same(field->key, AZA_STR("id"))) continue;
    AzaJson *copy = AZA_PUT(arena, AzaJson);
    *copy = *field;
    copy->next = changed.first;
    changed.first = copy;
    changed.count++;
  }
  aza_json_put_sorted(&(AzaJsonOut){.buf = &buf}, &changed);
  AzaStr out = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return out;
}

static bool write_repinned(AzaTx *tx, void *context) {
  const StreamMoves *moves = context;
  AzaDb *db = aza_tx_db(tx);
  for (size_t i = 0; i < moves->count; i++) {
    AzaArena arena = {0};
    AzaStr from = stream_str(moves->items[i].from);
    AzaStr to = stream_str(moves->items[i].to);
    AzaStr position = AZA_NONE;
    AzaStr item = AZA_NONE;
    AzaQuery *query = SQL_ASK(db, "SELECT position, item FROM pins WHERE id = ?1", v_str(from));
    bool there = aza_next(query);
    if (there) {
      position = aza_put_str(&arena, aza_col_str(query, 0));
      item = aza_put_str(&arena, aza_col_str(query, 1));
      aza_done(query);
      AzaSet fields[] = {{"position", v_str(position)}, {"item", v_str(with_id(&arena, item, to))}};
      aza_erase(tx, "pins", from);
      aza_insert(tx, "pins", to, fields, 2);
    }
    aza_arena_free(&arena);
  }
  return aza_db_good(db);
}

// Pins of albums and artists that go by another id now follow them.
void stream_repin(StreamCore *core, const StreamMoves *moves) {
  if (moves->count) stream_library_share(core->lib, write_repinned, (void *)moves);
}

typedef struct {
  StreamItem item;
  bool pinned;
  uint64_t showing;
} Pinning;

static bool set_pinned(StreamAsk *ask, AzaError *error) {
  (void)error;
  Pinning *its = STREAM_WITH(Pinning, ask);
  stream_unpin(ask->core, its->item.id);
  if (its->pinned) stream_pin(ask->core, &its->item);
  stream_shown(ask->core, its->showing);
  return true;
}

void stream_set_pinned(StreamCore *core, const StreamItem *item, bool pinned) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Pinning));
  Pinning *its = STREAM_WITH(Pinning, ask);
  ask->quiet = true;
  its->item = stream_put_item(&ask->arena, item);
  its->pinned = pinned;
  its->showing = stream_show(core, STREAM_SHOW_PIN, item->id, pinned, item, NULL);
  stream_ask_in_order(ask, set_pinned);
}

// ---- plays, and what's playing --------------------------------------------------------------------

typedef struct {
  const StreamTrack *track;  // held
  int64_t began;
} Play;

typedef struct {
  AzaStr id;
  const char *device;
  int64_t at;
  AzaStr track;
  const char *hash;
} PlayRow;

static bool write_play(AzaTx *tx, void *context) {
  const PlayRow *row = context;
  AzaSet fields[] = {{"device", v_text(row->device)}, {"at", v_int(row->at)}, {"track", v_str(row->track)}, {"hash", v_text(row->hash)}};
  aza_insert(tx, "plays", row->id, fields, 4);
  return aza_db_good(aza_tx_db(tx));
}

static bool add_play(StreamAsk *ask, AzaError *error) {
  (void)error;
  StreamCore *core = ask->core;
  Play *play = STREAM_WITH(Play, ask);
  AzaBuf json = {0};
  stream_write_track(&(AzaJsonOut){.buf = &json}, play->track);
  PlayRow row = {
      .id = aza_put_format(&ask->arena, "%s/%lld", core->device, (long long)play->began),
      .device = stream_device_name(core),
      .at = play->began,
      .track = aza_all(&json),
      .hash = play->track->source == STREAM_LOCAL ? stream_library_hash(core->lib, &ask->arena, play->track->id) : NULL,
  };
  stream_library_share(core->lib, write_play, &row);
  aza_free(&json);
  aza_snap_drop(play->track);
  return true;
}

void stream_add_play(StreamCore *core, const StreamTrack *track, int64_t began) {
  StreamAsk *ask = stream_ask_new(core, NULL, NULL, sizeof(Play));
  *STREAM_WITH(Play, ask) = (Play){.track = aza_snap_hold(track), .began = began};
  ask->quiet = true;
  stream_ask_in_order(ask, add_play);
}

// What's playing, as other devices read it.
typedef struct {
  StreamTrack track;
  const char *hash;  // or NULL
  uint32_t position_ms;
  int64_t at_ms;     // Unix milliseconds the position was taken
  bool playing;
  const char *device;
} NowPlaying;

static bool read_now_playing(AzaArena *arena, AzaStr json, NowPlaying *now) {
  const AzaJson *all = json.at ? aza_json_read(arena, json, NULL) : NULL;
  *now = (NowPlaying){0};
  if (!stream_read_track(arena, aza_json_get(all, "track"), &now->track)) return false;
  now->hash = aza_put_text(arena, aza_json_str(aza_json_get(all, "hash")));
  now->position_ms = (uint32_t)aza_json_int(aza_json_get(all, "position_ms"), 0);
  now->at_ms = aza_json_int(aza_json_get(all, "at_ms"), 0);
  // Another device wrote it: a time that can't be is none.
  if (now->at_ms < 0 || now->at_ms > (int64_t)1 << 53) now->at_ms = 0;
  now->playing = aza_json_true(aza_json_get(all, "playing"));
  now->device = aza_put_text(arena, aza_json_str(aza_json_get(all, "device")));
  return now->device != NULL;
}

static void write_now_playing(AzaBuf *buf, const NowPlaying *now) {
  AzaJsonOut out = {.buf = buf};
  aza_json_open(&out);
  aza_json_key(&out, "track");
  stream_write_track(&out, &now->track);
  if (now->hash) {
    aza_json_key(&out, "hash");
    aza_json_put_text(&out, now->hash);
  }
  aza_json_key(&out, "position_ms");
  aza_json_put_uint(&out, now->position_ms);
  aza_json_key(&out, "at_ms");
  aza_json_put_int(&out, now->at_ms);
  aza_json_key(&out, "playing");
  aza_json_put_bool(&out, now->playing);
  aza_json_key(&out, "device");
  aza_json_put_text(&out, now->device);
  aza_json_close(&out);
}

static bool last_playing(StreamCore *core, AzaArena *arena, NowPlaying *last) {
  char *json = stream_library_get(core->lib, "playing.last");
  bool there = json && read_now_playing(arena, aza_str(json), last);
  free(json);
  return there;
}

static bool write_playing(AzaTx *tx, void *context) {
  const AzaBuf *json = context;
  stream_db_set(aza_tx_db(tx), "playing.last", aza_all(json));
  aza_insert(tx, "playing", AZA_STR("now"), &(AzaSet){"state", v_str(aza_all(json))}, 1);
  return aza_db_good(aza_tx_db(tx));
}

// Tells other devices of another song, a pause, or a jump.
static void tell_playing(StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  const StreamPlayer *player = playing ? aza_look(stream_playing_state(playing)) : NULL;
  if (!player || !player->track) return aza_snap_drop(player);
  AzaArena arena = {0};
  NowPlaying last;
  bool on = player->status == STREAM_PLAYING;
  bool known = false;
  if (last_playing(core, &arena, &last)) {
    int64_t expected = (int64_t)last.position_ms + (last.playing ? player->at_ms - last.at_ms : 0);
    int64_t apart = expected - (int64_t)player->position_ms;
    known = last.track.id == player->track->id && last.playing == on && apart <= 4000 && apart >= -4000;
  }
  if (!known) {
    NowPlaying now = {.track = *player->track, .position_ms = player->position_ms, .at_ms = player->at_ms, .playing = on, .device = core->device};
    if (now.track.source == STREAM_LOCAL) now.hash = stream_library_hash(core->lib, &arena, now.track.id);
    AzaBuf json = {0};
    write_now_playing(&json, &now);
    stream_library_share(core->lib, write_playing, &json);
    aza_free(&json);
  }
  aza_arena_free(&arena);
  aza_snap_drop(player);
}

void stream_share_playing(StreamCore *core) {
  stream_again_raise(&core->shared->playing_again);
}

typedef struct {
  AzaArena *arena;
  AzaStr state;
} State;

static bool read_playing(AzaDb *db, void *context) {
  State *its = context;
  its->state = aza_one_str(db, its->arena, "SELECT state FROM playing WHERE id = 'now'", "");
  return aza_db_good(db);
}

static bool is_playing(StreamCore *core) {
  StreamPlaying *playing = atomic_load(&core->playing);
  const StreamPlayer *player = playing ? aza_look(stream_playing_state(playing)) : NULL;
  bool on = player && player->status == STREAM_PLAYING;
  aza_snap_drop(player);
  return on;
}

// The song as it is here. False for a file that isn't.
static bool song_here(StreamCore *core, AzaArena *arena, const NowPlaying *theirs, StreamTrack *track) {
  if (theirs->track.source == STREAM_LOCAL) return theirs->hash && stream_library_with_hash(core->lib, arena, theirs->hash, track);
  if (stream_library_track(core->lib, arena, theirs->track.id, track)) return true;
  StreamStreamed row = stream_as_streamed(&theirs->track);
  stream_library_streamed(core->lib, &row, 1);
  *track = theirs->track;
  return true;
}

// Another device's song is put up here, paused where that device is, unless this one plays.
static void put_up(StreamCore *core, AzaArena *arena, const NowPlaying *theirs) {
  StreamTrack track;
  if (!song_here(core, arena, theirs, &track)) return;
  int64_t gone = theirs->playing ? aza_now_ms() - theirs->at_ms : 0;
  gone = gone < 0 ? 0 : gone > INT32_MAX ? INT32_MAX : gone;
  int64_t ms = (int64_t)theirs->position_ms + gone;
  int64_t most = track.duration_ms > 1000 ? (int64_t)track.duration_ms - 1000 : 0;
  if (ms > most) ms = most;
  // Taken up, it's what this device last had: there's nothing to tell. With the time it was said, not now: what
  // they said next may be older than this moment and is newer all the same.
  NowPlaying taken = *theirs;
  taken.track = track;
  taken.position_ms = (uint32_t)ms;
  taken.playing = false;
  taken.device = core->device;
  AzaBuf json = {0};
  write_now_playing(&json, &taken);
  stream_library_set(core->lib, "playing.last", json.at);
  aza_free(&json);
  const StreamTrack *held = stream_track_copy(&track);
  stream_playing_cue(atomic_load(&core->playing), held, (uint32_t)ms);
  aza_snap_drop(held);
}

static void take_playing(StreamCore *core) {
  AzaArena arena = {0};
  State its = {.arena = &arena};
  NowPlaying theirs;
  NowPlaying last;
  stream_library_read(core->lib, read_playing, &its);
  if (read_now_playing(&arena, its.state, &theirs) && strcmp(theirs.device, core->device) != 0) {
    int64_t since = last_playing(core, &arena, &last) ? last.at_ms : 0;
    if (theirs.at_ms > since && !is_playing(core)) put_up(core, &arena, &theirs);
  }
  aza_arena_free(&arena);
}

// ---- your files -----------------------------------------------------------------------------------

bool stream_hash_file(const char *path, char hash[65]) {
  FILE *file = fopen(path, "rb");
  if (!file) return false;
  enum { PIECE = 1 << 20 };
  char *bytes = aza_alloc(PIECE);
  CC_SHA256_CTX sum;
  CC_SHA256_Init(&sum);
  size_t length;
  while ((length = fread(bytes, 1, PIECE, file)) > 0) CC_SHA256_Update(&sum, bytes, (CC_LONG)length);
  bool good = !ferror(file);
  uint8_t out[32];
  CC_SHA256_Final(out, &sum);
  for (int i = 0; i < 32; i++) snprintf(hash + i * 2, 3, "%02x", out[i]);
  fclose(file);
  free(bytes);
  return good;
}

const char *stream_hash_now(StreamCore *core, AzaArena *arena, StreamId id) {
  StreamWhere where = stream_library_where(core->lib, arena, id);
  char hash[65];
  if (where.hash || !where.path || !stream_hash_file(where.path, hash)) return where.hash;
  stream_library_hashed(core->lib, id, hash);
  return aza_put_text(arena, aza_str(hash));
}

static const char *const SONG_FIELDS[] = {"path", "size", "title", "artist", "albumArtist", "album", "track", "disc", "year", "durationMs", "quality", "gain", "peak", "art"};
enum { SONG_FIELD_COUNT = 14 };

typedef struct {
  AzaStr hash;
  AzaSet fields[SONG_FIELD_COUNT + 1];
} SongRow;

static bool write_songs(AzaTx *tx, void *context) {
  (void)context;
  AzaDb *db = aza_tx_db(tx);
  AzaArena arena = {0};
  AZA_LIST(SongRow *) rows = {0};
  AzaQuery *query = aza_query(db,
                              "SELECT t.hash, t.rel, t.size, t.title, t.artist, ifnull((SELECT artist FROM albums WHERE id = t.album_id), ''), t.album, t.track_no,\n"
                              "                    t.disc_no, t.year, t.ms, t.quality, t.gain, t.peak, t.art\n"
                              "                 FROM tracks t LEFT JOIN songs s ON s.id = t.hash\n"
                              "                 WHERE t.path IS NOT NULL AND t.hash IS NOT NULL AND (s.id IS NULL OR (s.title, s.artist, s.album, s.track, s.disc, s.durationMs, s.quality, s.art)\n"
                              "                    IS NOT (t.title, t.artist, t.album, t.track_no, t.disc_no, t.ms, t.quality, t.art))",
                              "");
  while (aza_next(query)) {
    SongRow *row = AZA_PUT(&arena, SongRow);
    row->hash = aza_put_str(&arena, aza_col_str(query, 0));
    for (int i = 0; i < SONG_FIELD_COUNT; i++) row->fields[i] = (AzaSet){SONG_FIELDS[i], aza_put_value(&arena, aza_col(query, i + 1))};
    row->fields[SONG_FIELD_COUNT] = (AzaSet){"file", v_str(row->hash)};
    AZA_PUSH(&rows, row);
  }
  for (size_t i = 0; i < rows.count; i++) {
    aza_insert(tx, "songs", rows.items[i]->hash, rows.items[i]->fields, SONG_FIELD_COUNT + 1);
    SQL_RUN(db, "INSERT OR IGNORE INTO given (hash) VALUES (?1)", v_str(rows.items[i]->hash));
  }
  free(rows.items);
  aza_arena_free(&arena);
  return aza_db_good(db);
}

void stream_publish_songs(StreamCore *core) {
  stream_library_share(core->lib, write_songs, NULL);
}

static bool write_withdrawn(AzaTx *tx, void *context) {
  const StreamTexts *hashes = context;
  AzaDb *db = aza_tx_db(tx);
  for (size_t i = 0; i < hashes->count; i++) {
    AzaValue hash = v_str(hashes->items[i]);
    bool mine = SQL_RUN(db, "DELETE FROM given WHERE hash = ?1", hash) > 0;
    bool still = aza_one_int(db, 0, "SELECT 1 FROM tracks WHERE hash = ?1 AND path IS NOT NULL", "s", hashes->items[i]) != 0;
    if (mine && !still) aza_delete(tx, "songs", hashes->items[i]);
    // Another of your devices has the song still.
    else SQL_RUN(db, "INSERT OR IGNORE INTO arrived SELECT id FROM songs WHERE id = ?1", hash);
  }
  return aza_db_good(db);
}

// Files that are gone from here: their songs go from the account if this device put them there. They can be brought
// back for 64 days.
void stream_withdraw(StreamCore *core, const StreamTexts *hashes) {
  if (hashes->count) stream_library_share(core->lib, write_withdrawn, (void *)hashes);
}

// Takes up songs other devices added, changed or removed.
static void take_songs(StreamCore *core) {
  bool any = !atomic_exchange(&core->shared->arrived_once, true);
  for (bool more = true; more && !aza_cancelled(core->life);) {
    AzaArena arena = {0};
    StreamTexts gone = {0};
    StreamMoves moves = {0};
    uint64_t before = aza_store_version(core->lib->store);
    more = stream_library_take_arrived(core->lib, &arena, &gone, &moves);
    any = any || aza_store_version(core->lib->store) != before;
    for (size_t i = 0; i < gone.count; i++) stream_drop_kept(core, gone.items[i].at);
    stream_repin(core, &moves);
    free(gone.items);
    free(moves.items);
    aza_arena_free(&arena);
  }
  if (!any) return;
  stream_adopt_old_files(core);
  stream_files_moved(core);
}

// ---- how your files stand -------------------------------------------------------------------------

void stream_files_moved(StreamCore *core) {
  stream_again_raise(&core->shared->files_again);
}

void stream_set_to_give(StreamCore *core, uint32_t files, uint64_t bytes) {
  pthread_mutex_lock(&core->shared->lock);
  core->shared->to_give = files;
  core->shared->bytes_to_give = bytes;
  pthread_mutex_unlock(&core->shared->lock);
}

static bool read_sums(AzaDb *db, void *context) {
  StreamFiles *files = context;
  files->used = (uint64_t)aza_one_int(db, 0, "SELECT ifnull(sum(size), 0) FROM songs", "");
  AzaQuery *query = aza_query(db, "SELECT count(*), ifnull(sum(kept > ''), 0) FROM tracks WHERE source = 0 AND path IS NULL", "");
  if (aza_next(query)) {
    files->songs = (uint32_t)aza_col_int(query, 0);
    files->downloaded = (uint32_t)aza_col_int(query, 1);
    aza_done(query);
  }
  return aza_db_good(db);
}

// Of those that went or changed on their way: not the ones that are here again, in another place or as another
// song.
static void add_lost(StreamCore *core, AzaArena *arena, StreamFiles *files) {
  AzaArena scratch = {0};
  AzaLostFile *lost = NULL;
  size_t count = 0;
  if (aza_sync_lost_files(core->lib->sync, &scratch, &lost, &count, NULL) && count) {
    const char **names = AZA_PUTS(arena, const char *, count);
    for (size_t i = 0; i < count; i++) {
      const char *name = strrchr(lost[i].path, '/');
      if (!aza_exists(lost[i].path)) names[files->lost_count++] = aza_put_text(arena, aza_str(name ? name + 1 : lost[i].path));
    }
    files->lost = files->lost_count ? names : NULL;
  }
  aza_arena_free(&scratch);
}

static bool same_text(const char *a, const char *b) {
  return a == b || (a && b && strcmp(a, b) == 0);
}

static bool same_files(const StreamFiles *a, const StreamFiles *b) {
  if (a->scanning != b->scanning || a->full != b->full || a->scanned != b->scanned || a->to_scan != b->to_scan || a->to_send != b->to_send) return false;
  if (a->bytes_to_send != b->bytes_to_send || a->used != b->used || a->songs != b->songs || a->downloaded != b->downloaded) return false;
  if (a->lost_count != b->lost_count || !same_text(a->problem, b->problem)) return false;
  for (uint32_t i = 0; i < a->lost_count; i++) {
    if (strcmp(a->lost[i], b->lost[i]) != 0) return false;
  }
  return true;
}

static const char FULL[] = "the account's storage is full";  // as the sync engine says it

static void read_files(StreamCore *core) {
  StreamShared *shared = core->shared;
  AzaArena *arena;
  StreamFiles *files = aza_snap_with_arena(sizeof *files, &arena);
  AzaOutgoing out = {0};
  stream_library_read(core->lib, read_sums, files);
  aza_sync_outgoing(core->lib->sync, &out, NULL);
  AzaSyncStatus status = aza_sync_status(core->lib->sync);
  StreamScanned scanned = stream_scanned(core);
  bool full = strcmp(status.problem, FULL) == 0;
  pthread_mutex_lock(&shared->lock);
  files->to_send = (uint32_t)out.files + shared->to_give;
  files->bytes_to_send = out.bytes + shared->bytes_to_give;
  // The next status of anything else takes the words away, and the account is as full as it was.
  if (full) shared->full_at = (int64_t)out.files;
  else if (shared->full_at >= 0 && (int64_t)out.files < shared->full_at) shared->full_at = -1;
  files->full = shared->full_at >= 0 && files->to_send > 0;
  bool turned_away = status.state == AZA_SYNC_SIGNED_OUT && !shared->told_signed_out;
  if (status.state != AZA_SYNC_OFFLINE) shared->told_signed_out = status.state == AZA_SYNC_SIGNED_OUT;
  pthread_mutex_unlock(&shared->lock);
  files->used = files->used > files->bytes_to_send ? files->used - files->bytes_to_send : 0;
  files->scanning = scanned.running;
  files->scanned = scanned.done;
  files->to_scan = scanned.total;
  if (status.problem[0] && !full) files->problem = aza_put_text(arena, aza_str(status.problem));
  add_lost(core, arena, files);
  if (turned_away) stream_tell_signed_out(core);

  const StreamFiles *before = aza_look(&shared->files);
  bool same = before && same_files(before, files);
  aza_snap_drop(before);
  if (same) return aza_snap_drop(files);
  aza_publish(&shared->files, files);
  stream_tell(core, STREAM_FILES);
}

const StreamFiles *stream_files(const StreamCore *core) {
  return aza_look(&core->shared->files);
}

// ---- folders --------------------------------------------------------------------------------------

void stream_folders_moved(StreamCore *core) {
  AzaArena *arena;
  StreamFolders *folders = aza_snap_with_arena(sizeof *folders, &arena);
  StreamTexts music = {0};
  char *downloads = stream_downloads_folder(core);
  folders->covers = aza_put_text(arena, aza_str(core->lib->files));
  folders->downloads = aza_put_text(arena, aza_str(downloads));
  stream_music_folders(core, arena, &music);
  const char **paths = AZA_PUTS(arena, const char *, music.count + 1);
  for (size_t i = 0; i < music.count; i++) paths[i] = music.items[i].at;
  folders->music = music.count ? paths : NULL;
  folders->music_count = (uint32_t)music.count;
  free(music.items);
  free(downloads);
  aza_publish(&core->shared->folders, folders);
  stream_tell(core, STREAM_FOLDERS);
}

const StreamFolders *stream_folders(const StreamCore *core) {
  return aza_look(&core->shared->folders);
}

// ---- the account ----------------------------------------------------------------------------------

typedef struct {
  const char *hash;
  const char *path;
  uint64_t size;
} YourFile;
typedef AZA_LIST(YourFile) YourFiles;

typedef struct {
  AzaArena arena;
  YourFiles files;
} Yours;

// Files of yours here that belong in the account.
static bool read_yours(AzaDb *db, void *context) {
  Yours *its = context;
  AzaQuery *query = aza_query(
      db, "SELECT t.hash, t.path, ifnull(t.size, 0) FROM tracks t JOIN songs s ON s.id = t.hash WHERE t.path IS NOT NULL ORDER BY t.album_id, t.disc_no, t.track_no", "");
  while (aza_next(query)) {
    YourFile file = {.hash = aza_put_text(&its->arena, aza_col_str(query, 0)), .path = aza_put_text(&its->arena, aza_col_str(query, 1)), .size = (uint64_t)aza_col_int(query, 2)};
    AZA_PUSH(&its->files, file);
  }
  return aza_db_good(db);
}

static uint64_t bytes_of(const YourFiles *files) {
  uint64_t bytes = 0;
  for (size_t i = 0; i < files->count; i++) bytes += files->items[i].size;
  return bytes;
}

static void free_yours(Yours *yours) {
  free(yours->files.items);
  aza_arena_free(&yours->arena);
}

// Points the engine at the files the account hasn't got, where they are: it sends them from there and never touches
// them. One that moved is given again from its new place, one that changed has another hash and is another song.
static void send_files(StreamCore *core, AzaCancel *cancel) {
  Yours yours = {0};
  YourFiles some = {0};
  stream_library_read(core->lib, read_yours, &yours);
  bool good = true;
  for (size_t i = 0; good && i < yours.files.count; i++) {
    AzaFileState state;
    good = !aza_cancelled(cancel) && aza_sync_file(core->lib->sync, yours.files.items[i].hash, &state, NULL);
    if (good && state.kind == AZA_FILE_WAITING) AZA_PUSH(&some, yours.files.items[i]);
  }
  uint32_t left = (uint32_t)some.count;
  uint64_t bytes = bytes_of(&some);
  if (good) stream_set_to_give(core, left, bytes);
  for (size_t i = 0; good && i < some.count && !aza_cancelled(cancel); i++) {
    char hash[65];
    if (!aza_sync_add_file_at(core->lib->sync, some.items[i].path, hash, NULL)) aza_log("a file couldn't be given to the account");
    bytes -= some.items[i].size;
    stream_set_to_give(core, --left, bytes);
    if (left % 64 == 0) stream_files_moved(core);
  }
  free(some.items);
  free_yours(&yours);
}

static void keep_sending(void *context) {
  StreamCore *core = context;
  AzaCancel *stop = core->shared->stop;
  // What the account has is known once its changes are in: until then everything would look unsent.
  for (int i = 0; i < 256; i++) {
    AzaSyncState state = aza_sync_status(core->lib->sync).state;
    if (state == AZA_SYNC_IDLE || state == AZA_SYNC_FULL || !aza_sleep(stop, 256)) break;
  }
  while (!aza_cancelled(stop)) {
    send_files(core, stop);
    stream_bring_over(core, stop);
    stream_files_moved(core);
    // Again after a scan, and now and then for what the account turned out to have lost.
    aza_wait(core->shared->send, stop, 4096 * 1000);
  }
}

void stream_send_soon(StreamCore *core) {
  aza_raise(core->shared->send);
}

static void sync_changed(void *context) {
  stream_files_moved(context);
}

bool stream_is_following(StreamCore *core) {
  return atomic_load(&core->shared->following);
}

// Keeps this device and an account the same from now on. From a worker, as `stream_unfollow`; not two at once.
void stream_follow(StreamCore *core, const char *identity, AzaLog log) {
  StreamShared *shared = core->shared;
  stream_unfollow(core);
  // Until it's known which of them the account has.
  Yours yours = {0};
  stream_library_read(core->lib, read_yours, &yours);
  stream_set_to_give(core, (uint32_t)yours.files.count, bytes_of(&yours.files));
  free_yours(&yours);
  aza_sync_follow(core->lib->sync, identity, log, sync_changed, core);
  shared->stop = aza_cancel_new(core->life);
  shared->sending = aza_thread_new("stream-send", AZA_BACKGROUND, keep_sending, core);
  atomic_store(&shared->following, true);
}

void stream_unfollow(StreamCore *core) {
  StreamShared *shared = core->shared;
  if (!atomic_exchange(&shared->following, false)) return;
  aza_cancel(shared->stop);
  aza_thread_join(shared->sending);
  aza_cancel_drop(shared->stop);
  shared->sending = NULL;
  shared->stop = NULL;
  aza_sync_stop(core->lib->sync);
}

// ---- following the library ------------------------------------------------------------------------

static bool begin_watches(AzaDb *db, void *context) {
  static const char *const sql[] = {"SELECT id, value FROM settings", "SELECT id, state FROM playing", "SELECT hash FROM arrived"};
  StreamShared *shared = context;
  for (int i = 0; i < 3; i++) aza_watch_reads(shared->watches[i], db, sql[i]);
  return true;
}

void stream_shared_begin(StreamCore *core) {
  take_settings(core);
  stream_folders_moved(core);
  read_files(core);
}

// Follows what changes in the library, whichever device changed it.
void stream_shared_watch(StreamCore *core) {
  StreamShared *shared = core->shared;
  StreamAgain *again[] = {&shared->settings_again, &shared->theirs_again, &shared->arrived_again};
  if (shared->watches[0]) return;
  for (int i = 0; i < 3; i++) shared->watches[i] = aza_watch_new(core->lib->store, stream_again_raise, again[i]);
  stream_library_read(core->lib, begin_watches, shared);
  for (int i = 0; i < 3; i++) stream_again_raise(again[i]);
}

void stream_shared_unwatch(StreamCore *core) {
  for (int i = 0; i < 3; i++) {
    aza_watch_free(core->shared->watches[i]);
    core->shared->watches[i] = NULL;
  }
}

StreamShared *stream_shared_new(StreamCore *core) {
  StreamShared *shared = AZA_NEW(StreamShared);
  shared->core = core;
  shared->full_at = -1;
  shared->switches = SWITCHED_ON;
  shared->send = aza_signal_new();
  pthread_mutex_init(&shared->lock, NULL);
  stream_again_init(&shared->settings_again, core, 0, take_settings);
  stream_again_init(&shared->playing_again, core, 0, tell_playing);
  stream_again_init(&shared->theirs_again, core, 0, take_playing);
  stream_again_init(&shared->arrived_again, core, 0, take_songs);
  stream_again_init(&shared->files_again, core, 128, read_files);
  return shared;
}

void stream_shared_free(StreamShared *shared) {
  free_settings(&shared->kept);
  free_settings(&shared->changed);
  aza_publish(&shared->preferences, NULL);
  aza_publish(&shared->files, NULL);
  aza_publish(&shared->folders, NULL);
  aza_signal_free(shared->send);
  pthread_mutex_destroy(&shared->lock);
  free(shared);
}

const AzaPlace *stream_files_place(const StreamCore *core) {
  return &core->shared->files;
}

const AzaPlace *stream_preferences_place(const StreamCore *core) {
  return &core->shared->preferences;
}

const AzaPlace *stream_folders_place(const StreamCore *core) {
  return &core->shared->folders;
}
