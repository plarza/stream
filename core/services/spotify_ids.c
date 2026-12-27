#include "spotify.h"

#include <stdio.h>

typedef unsigned __int128 Wide;

static const char DIGITS[] = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

static int digit_of(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'z') return c - 'a' + 10;
  if (c >= 'A' && c <= 'Z') return c - 'A' + 36;
  return -1;
}

bool stream_from_base62(AzaStr text, uint8_t id[static 16]) {
  if (text.length != 22) return false;
  Wide n = 0;
  for (size_t i = 0; i < text.length; i++) {
    int digit = digit_of(text.at[i]);
    if (digit < 0 || __builtin_mul_overflow(n, (Wide)62, &n) || __builtin_add_overflow(n, (Wide)digit, &n)) return false;
  }
  aza_put_be64(id, (uint64_t)(n >> 64));
  aza_put_be64(id + 8, (uint64_t)n);
  return true;
}

void stream_to_base62(const uint8_t id[static 16], char text[static 23]) {
  Wide n = (Wide)aza_be64(id) << 64 | aza_be64(id + 8);
  for (int i = 21; i >= 0; i--) {
    text[i] = DIGITS[(int)(n % 62)];
    n /= 62;
  }
  text[22] = 0;
}

static const struct {
  const char *name;
  StreamUriKind kind;
} KINDS[] = {
    {"track", STREAM_URI_TRACK},   {"episode", STREAM_URI_EPISODE},   {"album", STREAM_URI_ALBUM},
    {"artist", STREAM_URI_ARTIST}, {"playlist", STREAM_URI_PLAYLIST}, {"show", STREAM_URI_SHOW},
};

// `spotify:track:…`, or `spotify:user:somebody:playlist:…`.
bool stream_uri_read(AzaStr text, StreamUri *uri) {
  *uri = (StreamUri){0};
  AzaStr colon = AZA_STR(":");
  if (!text.at || !aza_same(aza_split(&text, colon), AZA_STR("spotify"))) return false;
  AzaStr kind = aza_split(&text, colon);
  if (aza_same(kind, AZA_STR("user"))) {
    aza_split(&text, colon);
    kind = aza_split(&text, colon);
  }
  AzaStr id = aza_split(&text, colon);
  if (!kind.at || !id.at) return false;
  for (size_t i = 0; i < sizeof KINDS / sizeof *KINDS; i++) {
    if (!aza_same(kind, aza_str(KINDS[i].name))) continue;
    uri->kind = KINDS[i].kind;
    return stream_from_base62(id, uri->id);
  }
  return true;
}

void stream_uri_text(const StreamUri *uri, char text[64]) {
  const char *kind = "unknown";
  for (size_t i = 0; i < sizeof KINDS / sizeof *KINDS; i++) {
    if (KINDS[i].kind == uri->kind) kind = KINDS[i].name;
  }
  char id[23];
  stream_to_base62(uri->id, id);
  snprintf(text, 64, "spotify:%s:%s", kind, id);
}

StreamFileId stream_file_id(AzaStr bytes) {
  StreamFileId id = {0};
  if (bytes.length && bytes.length <= sizeof id.bytes) memcpy(id.bytes, bytes.at, bytes.length);
  return id;
}

// ---- what is kept to sign in again ------------------------------------------------------------------------

bool stream_credentials_read(AzaArena *arena, AzaStr saved, StreamCredentials *credentials) {
  *credentials = (StreamCredentials){0};
  const AzaJson *v = aza_json_read(arena, saved, NULL);
  if (!aza_json_is(v, AZA_OBJECT)) return false;
  const AzaJson *username = aza_json_get(v, "username");
  if (!aza_json_is_null(username) && !aza_json_is(username, AZA_STRING)) return false;
  int64_t kind = aza_json_int(aza_json_get(v, "auth_type"), -1);
  const AzaJson *data = aza_json_get(v, "auth_data");
  if (!data) data = aza_json_get(v, "encoded_auth_blob");
  if (kind < 0 || kind > 4 || !aza_json_is(data, AZA_STRING)) return false;
  AzaBuf bytes = {0};
  bool good = aza_from_base64(&bytes, aza_json_str(data), AZA_BASE64);
  credentials->username = stream_json_maybe(arena, username);
  credentials->kind = (uint32_t)kind;
  credentials->data = aza_put_str(arena, aza_all(&bytes));
  aza_free(&bytes);
  return good;
}

void stream_credentials_write(AzaBuf *saved, const StreamCredentials *credentials) {
  AzaBuf data = {0};
  aza_add_base64(&data, credentials->data, AZA_BASE64);
  AzaJsonOut out = {.buf = saved};
  aza_json_open(&out);
  aza_json_key(&out, "username");
  aza_json_put_text(&out, credentials->username);
  aza_json_key(&out, "auth_type");
  aza_json_put_uint(&out, credentials->kind);
  aza_json_key(&out, "auth_data");
  aza_json_put_str(&out, aza_all(&data));
  aza_json_close(&out);
  aza_free(&data);
}
