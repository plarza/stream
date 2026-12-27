#include "names.h"

#include <stdlib.h>

#include "crypto/blake3.h"

// ---- folding --------------------------------------------------------------------------------------

static uint32_t plain_letter(uint32_t c) {
  if (c < 0xe0 || c > 0xff) return c;
  static const char letters[] = "aaaaaa\0ceeeeiiii\0nooooo\0ouuuuy\0y";
  char plain = letters[c - 0xe0];
  return plain ? (uint32_t)plain : c;
}

void stream_add_folded(AzaBuf *buf, AzaStr word) {
  while (word.length) aza_add_char(buf, plain_letter(aza_take_char(&word)));
}

AzaStr stream_lowered(AzaArena *arena, AzaStr s) {
  AzaBuf buf = {0};
  aza_add_lower(&buf, s);
  AzaStr lower = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return lower;
}

const char *stream_sorting(AzaArena *arena, AzaStr s) {
  AzaBuf lower = {0};
  AzaBuf out = {0};
  aza_add_lower(&lower, aza_trim(s));
  AzaStr rest = aza_all(&lower);
  bool gap = false;
  while (rest.length) {
    uint32_t c = aza_take_char(&rest);
    if (aza_is_space(c)) {
      gap = true;
      continue;
    }
    if (gap && out.length) aza_add_byte(&out, ' ');
    gap = false;
    aza_add_char(&out, plain_letter(c));
  }
  const char *sorting = aza_put_text(arena, aza_all(&out));
  aza_free(&lower);
  aza_free(&out);
  return sorting;
}

static char ascii_lower(char c) {
  return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

bool stream_same_ascii(AzaStr a, AzaStr b) {
  if (a.length != b.length) return false;
  for (size_t i = 0; i < a.length; i++) {
    if (ascii_lower(a.at[i]) != ascii_lower(b.at[i])) return false;
  }
  return true;
}

AzaStr stream_replace(AzaArena *arena, AzaStr s, AzaStr what, AzaStr with) {
  AzaBuf buf = {0};
  ptrdiff_t at;
  while ((at = aza_find(s, what)) >= 0) {
    aza_add(&buf, aza_upto(s, (size_t)at));
    aza_add(&buf, with);
    s = aza_from(s, (size_t)at + what.length);
  }
  aza_add(&buf, s);
  AzaStr out = aza_put_str(arena, aza_all(&buf));
  aza_free(&buf);
  return out;
}

// ---- artists --------------------------------------------------------------------------------------

// Not in the middle of a character, where lowering a text changed how long it is.
static size_t whole_chars(AzaStr s, size_t at) {
  if (at >= s.length) return s.length;
  while (at > 0 && ((uint8_t)s.at[at] & 0xc0) == 0x80) at--;
  return at;
}

const char *stream_primary_artist(AzaArena *arena, AzaStr artist) {
  static const AzaStr markers[] = {
      {" feat. ", 7}, {" feat ", 6}, {" ft. ", 5}, {" ft ", 4}, {" featuring ", 11}, {" (feat", 6}, {" [feat", 6}, {" with ", 6}, {";", 1}, {"\0", 1},
  };
  AzaStr lower = stream_lowered(arena, artist);
  size_t cut = artist.length;
  for (size_t i = 0; i < sizeof markers / sizeof *markers; i++) {
    ptrdiff_t at = aza_find(lower, markers[i]);
    if (at >= 0 && (size_t)at < cut) cut = (size_t)at;
  }
  AzaStr name = aza_trim(aza_upto(artist, whole_chars(artist, cut)));
  while (aza_ends(name, AZA_STR(","))) name.length--;
  name = aza_trim(name);
  return aza_put_text(arena, name.length ? name : aza_trim(artist));
}

AzaStr stream_artist_key(AzaArena *arena, AzaStr name) {
  AzaBuf key = {0};
  AzaStr rest = name;
  while (rest.length) {
    uint32_t c = aza_take_char(&rest);
    if (!aza_is_alphanumeric(c)) continue;
    uint32_t lower[3];
    size_t count = aza_lower(c, lower);
    for (size_t i = 0; i < count; i++) aza_add_char(&key, lower[i]);
  }
  AzaStr out = key.length ? aza_put_str(arena, aza_all(&key)) : stream_lowered(arena, aza_trim(name));
  aza_free(&key);
  return out;
}

static void split_at(AzaArena *arena, AzaStr s, AzaStr by, StreamTexts *out) {
  AzaStr lower = stream_lowered(arena, s);
  if (lower.length != s.length) {
    AZA_PUSH(out, s);
    return;
  }
  size_t from = 0;
  ptrdiff_t at;
  while ((at = aza_find(aza_from(lower, from), by)) >= 0) {
    AZA_PUSH(out, aza_trim(aza_upto(aza_from(s, from), (size_t)at)));
    from += (size_t)at + by.length;
  }
  AZA_PUSH(out, aza_trim(aza_from(s, from)));
}

static bool names_one(AzaArena *arena, AzaStr artist, AzaStr owner) {
  static const AzaStr between[] = {{", ", 2}, {" & ", 3}, {" and ", 5}, {" x ", 3}, {" / ", 3}};
  StreamTexts parts = {0};
  AZA_PUSH(&parts, artist);
  for (size_t i = 0; i < sizeof between / sizeof *between; i++) {
    StreamTexts more = {0};
    for (size_t k = 0; k < parts.count; k++) split_at(arena, parts.items[k], between[i], &more);
    free(parts.items);
    parts = more;
  }
  AzaStr key = stream_artist_key(arena, owner);
  bool found = false;
  for (size_t i = 0; i < parts.count && parts.count > 1; i++) found = found || aza_same(stream_artist_key(arena, parts.items[i]), key);
  free(parts.items);
  return found;
}

const char *stream_credited_artist(AzaArena *arena, AzaStr artist, AzaStr owner) {
  const char *primary = stream_primary_artist(arena, artist);
  if (owner.length == 0) return primary;
  if (aza_same(stream_artist_key(arena, aza_str(primary)), stream_artist_key(arena, owner))) return primary;
  return names_one(arena, aza_str(primary), owner) ? aza_put_text(arena, owner) : primary;
}

// ---- ids ------------------------------------------------------------------------------------------

static StreamId id_of(const char *kind, const AzaStr *parts, size_t count) {
  AzaArena arena = {0};
  AzaBuf buf = {0};
  AzaBuf hex = {0};
  for (size_t i = 0; i < count; i++) {
    aza_add(&buf, aza_trim(stream_lowered(&arena, parts[i])));
    aza_add_byte(&buf, 0);
  }
  uint8_t hash[32];
  aza_blake3(aza_all(&buf), hash);
  aza_add_hex(&hex, aza_bytes(hash, 8));
  StreamId id = stream_id_format("local:%s:%.*s", kind, AZA_ARG(aza_all(&hex)));
  aza_free(&buf);
  aza_free(&hex);
  aza_arena_free(&arena);
  return id;
}

StreamId stream_local_album(AzaStr artist, AzaStr album) {
  AzaArena arena = {0};
  StreamId id = id_of("album", (AzaStr[]){stream_artist_key(&arena, artist), album}, 2);
  aza_arena_free(&arena);
  return id;
}

StreamId stream_local_artist(AzaStr name) {
  AzaArena arena = {0};
  StreamId id = id_of("artist", (AzaStr[]){stream_artist_key(&arena, name)}, 1);
  aza_arena_free(&arena);
  return id;
}

StreamId stream_remote_id(AzaStr hash) {
  return stream_id_format("local:track:%.*s", AZA_ARG(aza_upto(hash, 16)));
}
