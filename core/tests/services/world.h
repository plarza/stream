// Spotify, SoundCloud, Last.fm, LRCLIB and the old node, invented: an access point that does the server's half of
// everything, and one HTTP server for the rest, on two ports of their own.
#pragma once

#include <CommonCrypto/CommonCrypto.h>
#include <Security/Security.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../../services/shannon.h"
#include "../../services/spotify.h"
#include "../../services/spotify_signin.h"
#include "key.h"

enum { WORLD_LINES = 64, WORLD_AUDIO = 700001, WORLD_HEADER = 0xa7 };

typedef struct {
  int http;
  int point;
  uint16_t http_port;
  uint16_t point_port;
  char base[64];  // http://127.0.0.1:port
  _Atomic bool closing;
  _Atomic int busy;  // threads that serve
  pthread_t doors[2];

  pthread_mutex_t lock;
  AzaBuf log;            // each request on a line
  int lines[WORLD_LINES];  // open sockets of the access point
  // What goes wrong, so many times each.
  _Atomic int refused_keys;
  _Atomic int no_keys;           // it says nothing at all
  _Atomic int try_another;
  _Atomic int busy_429;          // of the CDN, or the Web API
  _Atomic int unwell_503;        // of the API servers
  _Atomic int old_token;         // 401 from the Web API
  _Atomic int broken;            // CDN answers that break off halfway
  _Atomic int expired;           // CDN answers with 403
  _Atomic int lost_login;        // the access point hangs up before the login is answered
  _Atomic int silent_pings;      // 1: no answers to pongs
  _Atomic bool no_product;
  _Atomic bool offline;          // every connection is closed at once
  _Atomic uint32_t slow_ms;      // before each piece of the CDN's
  int64_t expiry;        // of its addresses, Unix seconds
  uint32_t token_number; // of the Web API's tokens
  char client_id[32];    // SoundCloud's
  AzaBuf proof;          // what the old node was shown
} World;

// ---- small things ----------------------------------------------------------------------------------------------------

static uint64_t world_dice(uint64_t *state) {
  *state += 0x9e3779b97f4a7c15;
  uint64_t z = *state;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9;
  z = (z ^ (z >> 27)) * 0x94d049bb133111eb;
  return z ^ (z >> 31);
}

static bool world_uses(_Atomic int *times) {
  int left = *times;
  while (left > 0) {
    if (atomic_compare_exchange_weak(times, &left, left - 1)) return true;
  }
  return false;
}

static void world_say(World *w, const char *format, ...) __attribute__((format(printf, 2, 3)));
static void world_say(World *w, const char *format, ...) {
  va_list args;
  va_start(args, format);
  pthread_mutex_lock(&w->lock);
  aza_add_vformat(&w->log, format, args);
  aza_add_byte(&w->log, '\n');
  pthread_mutex_unlock(&w->lock);
  va_end(args);
}

static int world_asked(World *w, const char *what) {
  int count = 0;
  pthread_mutex_lock(&w->lock);
  for (const char *at = w->log.at; at && (at = strstr(at, what)); at += strlen(what)) count++;
  pthread_mutex_unlock(&w->lock);
  return count;
}

static void world_forget(World *w) {
  pthread_mutex_lock(&w->lock);
  aza_clear(&w->log);
  pthread_mutex_unlock(&w->lock);
}

static AzaBuf world_hex(AzaStr bytes) {
  AzaBuf hex = {0};
  aza_add_hex(&hex, bytes);
  aza_add(&hex, AZA_STR(""));
  return hex;
}

static bool world_receive(int fd, void *out, size_t length) {
  uint8_t *to = out;
  while (length) {
    ssize_t got = recv(fd, to, length, 0);
    if (got < 0 && errno == EINTR) continue;
    if (got <= 0) return false;
    to += got;
    length -= (size_t)got;
  }
  return true;
}

static bool world_send(int fd, AzaStr bytes) {
  while (bytes.length) {
    ssize_t sent = send(fd, bytes.at, bytes.length, 0);
    if (sent < 0 && errno == EINTR) continue;
    if (sent <= 0) return false;
    bytes = aza_from(bytes, (size_t)sent);
  }
  return true;
}

static AzaStr world_field(AzaStr message, uint32_t tag, uint64_t *number) {
  AzaStr found = AZA_STR("");
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag != tag) continue;
    found = p.bytes;
    if (number) *number = p.number;
  }
  return found;
}

// ---- its catalogue -----------------------------------------------------------------------------------------------------

// Everything there has a number for its id: 1 is an ordinary song, 2 has no files but other releases, 3 is for
// another country, 4 isn't out yet; from 100 on ordinary songs; from 1000 on episodes, of which 1001 has a day that
// isn't one.
static void world_gid(uint32_t number, uint8_t gid[16]) {
  memset(gid, 0, 16);
  gid[0] = 7;
  aza_put_be32(gid + 12, number);
}

static void world_uri(const char *kind, uint32_t number, char text[64]) {
  uint8_t gid[16];
  char id[23];
  world_gid(number, gid);
  stream_to_base62(gid, id);
  snprintf(text, 64, "spotify:%s:%s", kind, id);
}

static StreamId world_id(const char *kind, uint32_t number) {
  char text[64];
  world_uri(kind, number, text);
  return stream_id(text);
}

static void world_put_signed(AzaBuf *buf, uint32_t field, int32_t n) {
  stream_put_number(buf, field, (uint32_t)n << 1 ^ (uint32_t)(n >> 31));
}

static void world_put_gid(AzaBuf *buf, uint32_t field, uint32_t number) {
  uint8_t gid[16];
  world_gid(number, gid);
  stream_put_bytes(buf, field, aza_bytes(gid, 16));
}

static void world_put_date(AzaBuf *buf, uint32_t field, int32_t year, int32_t month, int32_t day) {
  AzaBuf date = {0};
  world_put_signed(&date, 1, year);
  if (month) world_put_signed(&date, 2, month);
  if (day) world_put_signed(&date, 3, day);
  stream_put_message(buf, field, &date);
}

static void world_put_images(AzaBuf *buf, uint32_t field, uint8_t first) {
  AzaBuf group = {0};
  for (int i = 0; i < 3; i++) {
    uint8_t file[20] = {first, (uint8_t)i, 0xab};
    AzaBuf image = {0};
    stream_put_bytes(&image, 1, aza_bytes(file, sizeof file));
    world_put_signed(&image, 3, (int32_t[]){300, 640, 64}[i]);
    stream_put_message(&group, 1, &image);
  }
  stream_put_message(buf, field, &group);
}

// The file's id says its number and format.
static void world_put_file(AzaBuf *buf, uint32_t number, uint32_t format) {
  uint8_t id[20] = {0xf1, (uint8_t)format};
  aza_put_be32(id + 16, number);
  AzaBuf file = {0};
  stream_put_bytes(&file, 1, aza_bytes(id, sizeof id));
  stream_put_number(&file, 2, format);
  stream_put_message(buf, 12, &file);
}

static void world_track(AzaBuf *track, uint32_t number) {
  world_put_gid(track, 1, number);
  AzaBuf name = {0};
  aza_add_format(&name, "Song %u “é”", number);
  stream_put_bytes(track, 2, aza_all(&name));
  aza_free(&name);
  AzaBuf album = {0};
  world_put_gid(&album, 1, 5000 + number);
  stream_put_bytes(&album, 2, AZA_STR("An Album"));
  world_put_images(&album, 17, 0x11);
  stream_put_message(track, 3, &album);
  for (uint32_t i = 0; i < 2; i++) {
    AzaBuf artist = {0};
    world_put_gid(&artist, 1, 6000 + i);
    stream_put_bytes(&artist, 2, i ? AZA_STR("Somebody Else") : AZA_STR("Neon Coast"));
    stream_put_message(track, 4, &artist);
  }
  world_put_signed(track, 5, 3);
  world_put_signed(track, 6, 1);
  world_put_signed(track, 7, 180000 + (int32_t)number);
  AzaBuf isrc = {0};
  stream_put_bytes(&isrc, 1, AZA_STR("isrc"));
  stream_put_bytes(&isrc, 2, AZA_STR("usnc10000002"));
  stream_put_message(track, 10, &isrc);
  if (number == 3) {
    AzaBuf only = {0};
    stream_put_bytes(&only, 2, AZA_STR("USGB"));
    stream_put_bytes(&only, 5, AZA_STR("premium"));
    stream_put_message(track, 11, &only);
  }
  if (number == 2) {
    for (uint32_t other = 3; other <= 5; other++) {
      AzaBuf release = {0};
      world_put_gid(&release, 1, other);
      stream_put_message(track, 13, &release);
    }
  } else {
    world_put_file(track, number, 0);
    world_put_file(track, number, 2);
    world_put_file(track, number, 1);
    world_put_file(track, number, 8);
  }
  AzaBuf out = {0};
  world_put_date(&out, 2, number == 4 ? 2999 : 2019, 5, 0);
  stream_put_message(track, 19, &out);
}

static void world_episode(AzaBuf *episode, uint32_t number) {
  world_put_gid(episode, 1, number);
  AzaBuf name = {0};
  aza_add_format(&name, "Episode %u", number - 1000);
  stream_put_bytes(episode, 2, aza_all(&name));
  aza_free(&name);
  world_put_signed(episode, 7, 1800000);
  world_put_file(episode, number, 6);
  stream_put_bytes(episode, 64, AZA_STR("What it's about"));
  world_put_date(episode, 66, 2020 + (int32_t)number % 5, number == 1001 ? 13 : 2, (int32_t)number % 28 + 1);
  if (number % 2) world_put_images(episode, 68, 0x33);
}

static void world_show(AzaBuf *show, uint32_t number) {
  world_put_gid(show, 1, number);
  stream_put_bytes(show, 2, AZA_STR("A Podcast"));
  stream_put_bytes(show, 64, AZA_STR("About it"));
  stream_put_bytes(show, 66, AZA_STR("A Publisher"));
  world_put_images(show, 69, 0x22);
  for (uint32_t i = 1000; i < 1060; i++) {
    AzaBuf episode = {0};
    world_put_gid(&episode, 1, i);
    stream_put_message(show, 70, &episode);
  }
}

static void world_playlist(AzaBuf *list) {
  AzaBuf about = {0};
  stream_put_bytes(&about, 1, AZA_STR("Made for you"));
  stream_put_number(list, 2, 22);
  stream_put_message(list, 3, &about);
  AzaBuf items = {0};
  stream_put_number(&items, 1, 0);
  stream_put_number(&items, 2, 0);
  for (uint32_t i = 0; i < 22; i++) {
    char uri[64];
    world_uri(i == 4 ? "episode" : "track", i == 4 ? 1000 : i == 7 ? 9999 : 100 + i, uri);
    AzaBuf item = {0};
    stream_put_bytes(&item, 1, i == 5 ? AZA_STR("spotify:local:Me:Mine:Song:12") : aza_str(uri));
    stream_put_message(&items, 3, &item);
  }
  stream_put_message(list, 5, &items);
}

// What's inside Spotify's file: its own page with the loudness, then the song, here an Ogg page's mark and noise.
static void world_audio(uint32_t number, uint32_t format, uint8_t *bytes) {
  uint64_t state = number * 100 + format;
  for (size_t i = 0; i < WORLD_AUDIO; i++) {
    if (i % 8 == 0) state = world_dice(&state);
    bytes[i] = (uint8_t)(state >> (8 * (i % 8)));
  }
  memcpy(bytes + WORLD_HEADER, "OggS", 4);
  float loudness[] = {-6.5f, 0.9f};
  memcpy(bytes + 144, loudness, sizeof loudness);
}

static void world_key(const uint8_t file[20], uint8_t key[16]) {
  uint8_t digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(file, 20, digest);
  memcpy(key, digest, 16);
}

static void world_encrypt(const uint8_t file[20], uint8_t *bytes) {
  static const uint8_t FIRST[] = {0x72, 0xe0, 0x67, 0xfb, 0xdd, 0xcb, 0xcf, 0x77, 0xeb, 0xe8, 0xbc, 0x64, 0x3f, 0x63, 0x0d, 0x93};
  uint8_t key[16];
  world_key(file, key);
  CCCryptorRef cipher;
  size_t moved;
  CCCryptorCreateWithMode(kCCEncrypt, kCCModeCTR, kCCAlgorithmAES, ccNoPadding, FIRST, key, 16, NULL, 0, 0, kCCModeOptionCTR_BE, &cipher);
  CCCryptorUpdate(cipher, bytes, WORLD_AUDIO, bytes, WORLD_AUDIO, &moved);
  CCCryptorRelease(cipher);
}

// ---- the access point ----------------------------------------------------------------------------------------------------

typedef struct {
  World *world;
  int fd;
  StreamShannon send;
  uint32_t sent;
  StreamShannon receive;
  uint32_t received;
} Gate;

static bool point_send(Gate *p, uint8_t packet, AzaStr payload) {
  AzaBuf bytes = {0};
  aza_add_byte(&bytes, packet);
  aza_put_be16(aza_add_space(&bytes, 2), (uint16_t)payload.length);
  aza_add(&bytes, payload);
  size_t length = bytes.length;
  aza_add_space(&bytes, 4);
  stream_shannon_nonce(&p->send, p->sent++);
  stream_shannon_encrypt(&p->send, bytes.at, length);
  stream_shannon_mac(&p->send, bytes.at + length, 4);
  bool good = world_send(p->fd, aza_all(&bytes));
  aza_free(&bytes);
  return good;
}

static bool point_read(Gate *p, uint8_t *packet, AzaBuf *payload) {
  uint8_t head[3];
  uint8_t mac[4];
  uint8_t theirs[4];
  if (!world_receive(p->fd, head, 3)) return false;
  stream_shannon_nonce(&p->receive, p->received++);
  stream_shannon_decrypt(&p->receive, head, 3);
  size_t length = aza_be16(head + 1);
  aza_clear(payload);
  if (!world_receive(p->fd, aza_add_space(payload, length), length) || !world_receive(p->fd, theirs, 4)) return false;
  stream_shannon_decrypt(&p->receive, payload->at, length);
  stream_shannon_mac(&p->receive, mac, 4);
  *packet = head[0];
  return memcmp(mac, theirs, 4) == 0;
}

static AzaBuf world_sign(AzaStr bytes) {
  CFDataRef der = CFDataCreate(NULL, WORLD_KEY, sizeof WORLD_KEY);
  const void *names[] = {kSecAttrKeyType, kSecAttrKeyClass};
  const void *values[] = {kSecAttrKeyTypeRSA, kSecAttrKeyClassPrivate};
  CFDictionaryRef about = CFDictionaryCreate(NULL, names, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  SecKeyRef key = SecKeyCreateWithData(der, about, NULL);
  CFDataRef data = CFDataCreate(NULL, (const uint8_t *)bytes.at, (CFIndex)bytes.length);
  CFDataRef sign = SecKeyCreateSignature(key, kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA1, data, NULL);
  AzaBuf out = {0};
  aza_add(&out, aza_bytes(CFDataGetBytePtr(sign), (size_t)CFDataGetLength(sign)));
  CFRelease(sign);
  CFRelease(data);
  CFRelease(key);
  CFRelease(about);
  CFRelease(der);
  return out;
}

static bool point_packet(int fd, AzaBuf *packets, size_t head, AzaStr *message) {
  uint8_t bytes[6];
  if (!world_receive(fd, bytes, head)) return false;
  uint32_t size = aza_be32(bytes + head - 4);
  if (size < head || size > 1 << 16) return false;
  aza_add(packets, aza_bytes(bytes, head));
  char *body = aza_add_space(packets, size - head);
  *message = aza_bytes(body, size - head);
  return world_receive(fd, body, size - head);
}

static void put_deep(AzaBuf *buf, uint32_t a, uint32_t b, AzaBuf *message) {
  AzaBuf middle = {0};
  stream_put_message(&middle, b, message);
  stream_put_message(buf, a, &middle);
}

// The hello without what is another each time.
static void say_hello(World *w, AzaStr hello) {
  AzaBuf plain = {0};
  StreamProto p = stream_proto(hello);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(50)) aza_add_format(&plain, " known=%llu", ({ uint64_t n = 0; world_field(world_field(p.bytes, STREAM_BYTES(10), NULL), STREAM_NUMBER(20), &n); n; }));
    else if (p.tag == STREAM_BYTES(60)) aza_add_format(&plain, " nonce:%zu", p.bytes.length);
    else if (p.tag & 7) {
      AzaBuf hex = world_hex(p.bytes);
      aza_add_format(&plain, " %u=%s", p.tag >> 3, hex.at);
      aza_free(&hex);
    } else aza_add_format(&plain, " %u=%llu", p.tag >> 3, p.number);
  }
  world_say(w, "AP hello%s", plain.at);
  aza_free(&plain);
}

static bool point_shake(Gate *p) {
  AzaBuf packets = {0};
  AzaStr hello;
  uint8_t secret[STREAM_DH_SECRET];
  uint8_t ours[STREAM_DH];
  uint8_t shared[STREAM_DH];
  aza_random(secret, sizeof secret);
  stream_dh_public(ours, secret);
  bool good = point_packet(p->fd, &packets, 6, &hello);
  if (good) {
    say_hello(p->world, hello);
    AzaStr theirs = world_field(world_field(world_field(hello, STREAM_BYTES(50), NULL), STREAM_BYTES(10), NULL), STREAM_BYTES(10), NULL);
    good = stream_dh(shared, theirs, secret);
  }
  if (good) {
    AzaStr number = stream_short_number(ours, sizeof ours);
    AzaBuf sign = world_sign(number);
    AzaBuf keys = {0};
    stream_put_bytes(&keys, 10, number);
    stream_put_number(&keys, 20, 0);
    stream_put_bytes(&keys, 30, aza_all(&sign));
    aza_free(&sign);
    AzaBuf challenge = {0};
    put_deep(&challenge, 10, 10, &keys);
    stream_put_bytes(&challenge, 20, AZA_STR(""));
    stream_put_bytes(&challenge, 30, AZA_STR(""));
    stream_put_bytes(&challenge, 40, AZA_STR(""));
    stream_put_bytes(&challenge, 50, AZA_STR("0123456789abcdef"));
    AzaBuf message = {0};
    stream_put_message(&message, 10, &challenge);
    AzaBuf packet = {0};
    aza_put_be32(aza_add_space(&packet, 4), (uint32_t)message.length + 4);
    aza_add(&packet, aza_all(&message));
    good = world_send(p->fd, aza_all(&packet));
    aza_add(&packets, aza_all(&packet));
    aza_free(&packet);
    aza_free(&message);
  }
  if (good) {
    StreamLineKeys keys;
    stream_line_keys(&keys, stream_short_number(shared, sizeof shared), aza_all(&packets));
    stream_shannon_key(&p->send, keys.receive, 32);
    stream_shannon_key(&p->receive, keys.send, 32);
    AzaStr answer;
    AzaBuf reply = {0};
    good = point_packet(p->fd, &reply, 4, &answer);
    AzaStr mac = world_field(world_field(world_field(answer, STREAM_BYTES(10), NULL), STREAM_BYTES(10), NULL), STREAM_BYTES(10), NULL);
    if (good) good = mac.length == 20 && memcmp(mac.at, keys.answer, 20) == 0;
    if (good) world_say(p->world, "AP answer of %zu", answer.length);
    aza_free(&reply);
  }
  aza_free(&packets);
  return good;
}

static bool point_refuse(Gate *p, uint32_t code) {
  AzaBuf message = {0};
  stream_put_number(&message, 10, code);
  point_send(p, STREAM_LOGIN_FAILED, aza_all(&message));
  aza_free(&message);
  return false;
}

static bool point_login(Gate *p, bool *paid) {
  AzaBuf payload = {0};
  uint8_t packet;
  bool good = point_read(p, &packet, &payload) && packet == STREAM_LOGIN;
  if (good) {
    AzaBuf hex = world_hex(aza_all(&payload));
    world_say(p->world, "AP login %s", hex.at);
    aza_free(&hex);
    AzaStr who = world_field(aza_all(&payload), STREAM_BYTES(10), NULL);
    AzaStr data = world_field(who, STREAM_BYTES(30), NULL);
    uint64_t kind = 99;
    world_field(who, STREAM_NUMBER(20), &kind);
    *paid = !aza_same(data, AZA_STR("free"));
    if (world_uses(&p->world->lost_login)) good = false;
    else if (world_uses(&p->world->try_another)) good = point_refuse(p, 2);
    else if (aza_same(data, AZA_STR("bad"))) good = point_refuse(p, 12);
    else if (aza_same(data, AZA_STR("invalid"))) good = point_refuse(p, 13);
    else if (aza_same(data, AZA_STR("unpaid"))) good = point_refuse(p, 11);
    else if (aza_same(data, AZA_STR("abroad"))) good = point_refuse(p, 9);
    else if (kind == 1 && !aza_same(data, AZA_STR("\1saved\0blob")) && *paid) good = point_refuse(p, 12);
  }
  if (good) {
    AzaBuf welcome = {0};
    stream_put_bytes(&welcome, 10, AZA_STR("aiden"));
    stream_put_number(&welcome, 20, 0);
    stream_put_number(&welcome, 25, 0);
    stream_put_number(&welcome, 30, 1);
    stream_put_bytes(&welcome, 40, *paid ? AZA_STR("\1saved\0blob") : AZA_STR("free"));
    good = point_send(p, STREAM_WELCOMED, aza_all(&welcome));
    aza_free(&welcome);
  }
  aza_free(&payload);
  return good;
}

static void point_answer_key(Gate *p, AzaStr request) {
  AzaBuf hex = world_hex(aza_upto(request, 36));
  world_say(p->world, "AP key %s %zu", hex.at, request.length);
  aza_free(&hex);
  if (request.length != 42 || world_uses(&p->world->no_keys)) return;
  uint8_t reply[20];
  memcpy(reply, request.at + 36, 4);
  bool podcast = request.at[1] == 6;
  if (podcast || world_uses(&p->world->refused_keys)) {
    reply[4] = 0;
    reply[5] = 1;
    point_send(p, STREAM_KEY_ERROR, aza_bytes(reply, 6));
    return;
  }
  world_key((const uint8_t *)request.at, reply + 4);
  point_send(p, STREAM_KEY, aza_bytes(reply, 20));
}

static void point_talk(Gate *p, bool paid) {
  uint8_t now[4];
  AzaBuf payload = {0};
  uint8_t packet;
  aza_put_be32(now, (uint32_t)(aza_now_ms() / 1000));
  point_send(p, 0x02, AZA_STR("secret"));
  point_send(p, STREAM_PING, aza_bytes(now, 4));
  if (!p->world->no_product) {
    point_send(p, STREAM_COUNTRY, AZA_STR("AU"));
    AzaBuf xml = {0};
    aza_add_format(&xml, "<?xml version=\"1.0\"?><products><product><type>%s</type><catalogue>premium</catalogue><empty/><filter-explicit-content>0</filter-explicit-content></product></products>",
                   paid ? "premium" : "free");
    point_send(p, STREAM_PRODUCT, aza_all(&xml));
    aza_free(&xml);
  }
  point_send(p, 0xb5, aza_bytes("\0\x08\0\0\0\0\0\0\0\0\x01\0\x01\0\x03 \xb0\x06", 18));  // mercury, which nobody asked for
  point_send(p, 0x76, AZA_STR(""));
  while (point_read(p, &packet, &payload)) {
    if (packet == STREAM_REQUEST_KEY) point_answer_key(p, aza_all(&payload));
    if (packet == STREAM_PONG) {
      world_say(p->world, "AP pong %zu", payload.length);
      if (p->world->silent_pings) continue;
      point_send(p, STREAM_PONG_ACK, AZA_STR(""));
      aza_sleep(NULL, 50);
      point_send(p, STREAM_PING, aza_bytes(now, 4));
    }
  }
  aza_free(&payload);
}

static void world_serve_point(World *w, int fd) {
  int place = -1;
  pthread_mutex_lock(&w->lock);
  for (int i = 0; i < WORLD_LINES && place < 0; i++) {
    if (!w->lines[i]) place = i;
  }
  if (place >= 0) w->lines[place] = fd;
  pthread_mutex_unlock(&w->lock);
  Gate p = {.world = w, .fd = fd};
  bool paid;
  if (point_shake(&p) && point_login(&p, &paid)) point_talk(&p, paid);
  pthread_mutex_lock(&w->lock);
  if (place >= 0) w->lines[place] = 0;
  pthread_mutex_unlock(&w->lock);
}

static void world_hang_up(World *w) {
  pthread_mutex_lock(&w->lock);
  for (int i = 0; i < WORLD_LINES; i++) {
    if (w->lines[i]) shutdown(w->lines[i], SHUT_RDWR);
  }
  pthread_mutex_unlock(&w->lock);
}

// ---- HTTP ---------------------------------------------------------------------------------------------------------------------

typedef struct {
  World *world;
  int fd;
  AzaArena arena;
  AzaStr method;
  AzaStr target;
  AzaStr path;
  AzaStr query;
  AzaStr heads;
  AzaStr body;
} Asked;

static AzaStr asked_header(const Asked *a, const char *name) {
  AzaStr rest = a->heads;
  size_t length = strlen(name);
  while (rest.at) {
    AzaStr line = aza_split(&rest, AZA_STR("\r\n"));
    if (line.length > length && line.at[length] == ':' && strncasecmp(line.at, name, length) == 0) return aza_trim(aza_from(line, length + 1));
  }
  return AZA_NONE;
}

static AzaStr asked_value(Asked *a, AzaStr query, const char *name) {
  while (query.at) {
    AzaStr value = aza_split(&query, AZA_STR("&"));
    if (!aza_same(aza_split(&value, AZA_STR("=")), aza_str(name))) continue;
    AzaBuf plain = {0};
    aza_from_url(&plain, value);
    AzaStr kept = aza_put_str(&a->arena, aza_all(&plain));
    aza_free(&plain);
    return kept;
  }
  return AZA_NONE;
}

static void reply_with(Asked *a, int status, const char *more, AzaStr body) {
  AzaBuf head = {0};
  aza_add_format(&head, "HTTP/1.1 %d X\r\n%sContent-Length: %zu\r\nConnection: close\r\n\r\n", status, more, body.length);
  if (world_send(a->fd, aza_all(&head))) world_send(a->fd, body);
  aza_free(&head);
}

static void reply(Asked *a, const char *json) {
  reply_with(a, 200, "Content-Type: application/json\r\n", aza_str(json));
}

static void reply_status(Asked *a, int status) {
  reply_with(a, status, "", AZA_STR("{}"));
}

static bool asks(const Asked *a, const char *method, const char *path) {
  return aza_same(a->method, aza_str(method)) && aza_same(a->path, aza_str(path));
}

static bool asks_under(const Asked *a, const char *root, AzaStr *rest) {
  if (!aza_starts(a->path, aza_str(root))) return false;
  *rest = aza_from(a->path, strlen(root));
  return true;
}

#include "world_spotify.h"
#include "world_others.h"

static void world_serve_http(World *w, int fd) {
  Asked a = {.world = w, .fd = fd};
  AzaBuf all = {0};
  ptrdiff_t end = -1;
  char piece[4096];
  while (end < 0) {
    ssize_t got = recv(fd, piece, sizeof piece, 0);
    if (got <= 0) break;
    aza_add(&all, aza_bytes(piece, (size_t)got));
    end = aza_find(aza_all(&all), AZA_STR("\r\n\r\n"));
  }
  if (end >= 0 && !w->offline) {
    AzaStr heads = aza_put_str(&a.arena, aza_upto(aza_all(&all), (size_t)end));
    AzaStr line = aza_split(&heads, AZA_STR("\r\n"));
    a.heads = heads;
    a.method = aza_split(&line, AZA_STR(" "));
    a.target = aza_split(&line, AZA_STR(" "));
    AzaStr query = a.target;
    a.path = aza_split(&query, AZA_STR("?"));
    a.query = query;
    uint64_t length = 0;
    aza_uint(asked_header(&a, "content-length"), &length);
    size_t have = all.length - (size_t)end - 4;
    if (length > have && length < 1 << 24) world_receive(fd, aza_add_space(&all, length - have), length - have);
    a.body = aza_put_str(&a.arena, aza_from(aza_all(&all), (size_t)end + 4));
    if (!world_spotify(&a) && !world_others(&a)) {
      world_say(w, "%.*s %.*s", AZA_ARG(a.method), AZA_ARG(a.target));
      reply_status(&a, 404);
    }
  }
  aza_free(&all);
  aza_arena_free(&a.arena);
}

// ---- opening --------------------------------------------------------------------------------------------------------------------

typedef struct {
  World *world;
  int fd;
  bool point;
} Visit;

static void *world_visit(void *context) {
  Visit visit = *(Visit *)context;
  free(context);
  if (visit.point && !visit.world->offline) world_serve_point(visit.world, visit.fd);
  if (!visit.point) world_serve_http(visit.world, visit.fd);
  close(visit.fd);
  atomic_fetch_sub(&visit.world->busy, 1);
  return NULL;
}

static void world_door(World *w, int listener, bool point) {
  for (;;) {
    int fd = accept(listener, NULL, NULL);
    if (w->closing) {
      if (fd >= 0) close(fd);
      return;
    }
    if (fd < 0) continue;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    Visit *visit = AZA_NEW(Visit);
    *visit = (Visit){w, fd, point};
    atomic_fetch_add(&w->busy, 1);
    pthread_t thread;
    pthread_create(&thread, NULL, world_visit, visit);
    pthread_detach(thread);
  }
}

static void *world_http_door(void *w) {
  world_door(w, ((World *)w)->http, false);
  return NULL;
}

static void *world_point_door(void *w) {
  world_door(w, ((World *)w)->point, true);
  return NULL;
}

static int world_listen(uint16_t *port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  int on = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
  struct sockaddr_in here = {.sin_len = sizeof here, .sin_family = AF_INET, .sin_port = htons(*port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  socklen_t size = sizeof here;
  if (bind(fd, (struct sockaddr *)&here, sizeof here) != 0 || listen(fd, 128) != 0) abort();
  getsockname(fd, (struct sockaddr *)&here, &size);
  *port = ntohs(here.sin_port);
  return fd;
}

static World *world_open(uint16_t http_port, uint16_t point_port) {
  World *w = AZA_NEW(World);
  pthread_mutex_init(&w->lock, NULL);
  w->http_port = http_port;
  w->point_port = point_port;
  w->http = world_listen(&w->http_port);
  w->point = world_listen(&w->point_port);
  w->expiry = aza_now_ms() / 1000 + 86400;
  strlcpy(w->client_id, "webplayerclientid0001", sizeof w->client_id);
  snprintf(w->base, sizeof w->base, "http://127.0.0.1:%u", w->http_port);
  pthread_create(&w->doors[0], NULL, world_http_door, w);
  pthread_create(&w->doors[1], NULL, world_point_door, w);
  return w;
}

static void world_knock(uint16_t port) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in there = {.sin_len = sizeof there, .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  connect(fd, (struct sockaddr *)&there, sizeof there);
  close(fd);
}

static void world_close(World *w) {
  w->closing = true;
  world_knock(w->http_port);
  world_knock(w->point_port);
  pthread_join(w->doors[0], NULL);
  pthread_join(w->doors[1], NULL);
  close(w->http);
  close(w->point);
  world_hang_up(w);
  while (w->busy) aza_sleep(NULL, 1);
  aza_free(&w->log);
  aza_free(&w->proof);
  pthread_mutex_destroy(&w->lock);
  free(w);
}
