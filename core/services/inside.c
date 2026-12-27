#include "inside.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>

// ---- threads --------------------------------------------------------------------------------------

static AzaPool *pool;

static void make_pool(void) {
  pool = aza_pool_new("services", 64);
}

AzaPool *stream_services_pool(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, make_pool);
  return pool;
}

typedef struct {
  void (*work)(void *context, size_t place);
  void *context;
  size_t count;
  _Atomic size_t next;
} Each;

static void work_on(void *context) {
  Each *each = context;
  for (;;) {
    size_t place = atomic_fetch_add(&each->next, 1);
    if (place >= each->count) return;
    each->work(each->context, place);
  }
}

void stream_each(size_t count, size_t width, void (*work)(void *context, size_t place), void *context) {
  enum { WIDEST = 16 };
  Each each = {.work = work, .context = context, .count = count};
  if (width > WIDEST) width = WIDEST;
  if (width > count) width = count;
  AzaWork works[WIDEST];
  void *contexts[WIDEST];
  for (size_t i = 0; i < width; i++) {
    works[i] = work_on;
    contexts[i] = &each;
  }
  aza_together(stream_services_pool(), works, contexts, width);
}

StreamTurn *stream_turn_new(void) {
  StreamTurn *turn = aza_signal_new();
  aza_raise(turn);
  return turn;
}

bool stream_turn_take(StreamTurn *turn, AzaCancel *cancel, AzaError *error) {
  while (!aza_wait(turn, cancel, AZA_FOREVER)) {
    if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  }
  return true;
}

void stream_turn_give(StreamTurn *turn) {
  aza_raise(turn);
}

// ---- JSON as serde_json has it ----------------------------------------------------------------------

uint64_t stream_json_uint(const AzaJson *value, uint64_t otherwise) {
  uint64_t n;
  return aza_json_is(value, AZA_NUMBER) && aza_uint(value->text, &n) ? n : otherwise;
}

const char *stream_json_text(AzaArena *arena, const AzaJson *value) {
  const char *text = stream_json_maybe(arena, value);
  return text ? text : "";
}

const char *stream_json_maybe(AzaArena *arena, const AzaJson *value) {
  return aza_put_text(arena, aza_json_str(value));
}

StreamId stream_json_id(const AzaJson *value) {
  return stream_id_str(aza_json_str(value));
}

const AzaJson *stream_json_nothing(AzaArena *arena) {
  return AZA_PUT(arena, AzaJson);
}

const AzaJson *stream_json_answer(AzaArena *arena, AzaStr body, AzaError *error) {
  return body.length ? aza_json_read(arena, body, error) : stream_json_nothing(arena);
}

const char *stream_joined(AzaArena *arena, const AzaJson *list, const char *path) {
  AzaBuf all = {0};
  bool more = false;
  if (aza_json_is(list, AZA_LISTED)) {
    AZA_EACH(item, list) {
      AzaStr name = aza_json_str_at(item, path);
      if (!name.at) continue;
      if (more) aza_add_text(&all, ", ");
      aza_add(&all, name);
      more = true;
    }
  }
  const char *text = aza_put_text(arena, aza_all(&all));
  aza_free(&all);
  return text;
}

const char *stream_upper(AzaArena *arena, AzaStr text) {
  char *upper = (char *)aza_put_text(arena, text);
  for (char *c = upper; c && *c; c++) {
    if (*c >= 'a' && *c <= 'z') *c = (char)(*c - 32);
  }
  return upper;
}

// ---- addresses --------------------------------------------------------------------------------------

const char *stream_clean_url(AzaArena *arena, AzaStr url) {
  AzaBuf clean = {0};
  aza_room(&clean, url.length);
  for (size_t i = 0; i < url.length; i++) {
    uint8_t c = (uint8_t)url.at[i];
    bool escape = c == '%' && url.length - i > 2 && isxdigit((uint8_t)url.at[i + 1]) && isxdigit((uint8_t)url.at[i + 2]);
    bool fine = c > ' ' && c < 0x7f && !strchr("\"<>\\^`{|}", c) && (c != '%' || escape);
    if (fine) aza_add_byte(&clean, c);
    else aza_add_format(&clean, "%%%02X", c);
  }
  const char *text = aza_put_text(arena, aza_all(&clean));
  aza_free(&clean);
  return text;
}

const char *stream_url_at(AzaArena *arena, const char *base, const char *path) {
  if (aza_starts(aza_str(path), AZA_STR("http"))) return stream_clean_url(arena, aza_str(path));
  return stream_clean_url(arena, aza_put_format(arena, "%s%s", base, path));
}

// ---- days -------------------------------------------------------------------------------------------

bool stream_day(int64_t year, int64_t month, int64_t day, int64_t *days) {
  static const uint8_t LENGTHS[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (year < -9999 || year > 9999 || month < 1 || month > 12 || day < 1) return false;
  bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
  if (day > LENGTHS[month - 1] + (month == 2 && leap)) return false;
  // Years that begin in March, so that the odd day is the last.
  int64_t y = month <= 2 ? year - 1 : year;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  int64_t of_era = y - era * 400;
  int64_t of_year = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  *days = era * 146097 + of_era * 365 + of_era / 4 - of_era / 100 + of_year - 719468;
  return true;
}
