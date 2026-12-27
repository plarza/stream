#include "shannon.h"

enum { N = 16, KEY_PLACE = 13 };
static const uint32_t FIRST_KONST = 0x6996c53a;

static uint32_t turn(uint32_t w, int by) {
  return w << by | w >> (32 - by);
}

static uint32_t box1(uint32_t w) {
  w ^= turn(w, 5) | turn(w, 7);
  return w ^ (turn(w, 19) | turn(w, 22));
}

static uint32_t box2(uint32_t w) {
  w ^= turn(w, 7) | turn(w, 22);
  return w ^ (turn(w, 5) | turn(w, 19));
}

static void cycle(StreamShannon *c) {
  uint32_t t = box1(c->r[12] ^ c->r[13] ^ c->konst) ^ turn(c->r[0], 1);
  memmove(c->r, c->r + 1, (N - 1) * sizeof *c->r);
  c->r[N - 1] = t;
  t = box2(c->r[2] ^ c->r[15]);
  c->r[0] ^= t;
  c->sbuf = t ^ c->r[8] ^ c->r[12];
}

static void diffuse(StreamShannon *c) {
  for (int i = 0; i < N; i++) cycle(c);
}

static void load(StreamShannon *c, const uint8_t *key, size_t length) {
  for (size_t i = 0; i < length; i += 4) {
    uint32_t word = 0;
    memcpy(&word, key + i, length - i < 4 ? length - i : 4);
    c->r[KEY_PLACE] ^= word;
    cycle(c);
  }
  c->r[KEY_PLACE] ^= (uint32_t)length;
  cycle(c);
  memcpy(c->crc, c->r, sizeof c->crc);
  diffuse(c);
  // The register from before goes in once more, so that there's no way back to the key.
  for (int i = 0; i < N; i++) c->r[i] ^= c->crc[i];
}

void stream_shannon_key(StreamShannon *c, const void *key, size_t length) {
  *c = (StreamShannon){.konst = FIRST_KONST};
  c->r[0] = 1;
  c->r[1] = 1;
  for (int i = 2; i < N; i++) c->r[i] = c->r[i - 1] + c->r[i - 2];
  load(c, key, length);
  c->konst = c->r[0];
  memcpy(c->start, c->r, sizeof c->start);
}

void stream_shannon_nonce(StreamShannon *c, uint32_t nonce) {
  uint8_t bytes[4];
  aza_put_be32(bytes, nonce);
  memcpy(c->r, c->start, sizeof c->r);
  c->konst = FIRST_KONST;
  load(c, bytes, sizeof bytes);
  c->konst = c->r[0];
  c->left = 0;
}

static void authenticate(StreamShannon *c, uint32_t word) {
  uint32_t t = c->crc[0] ^ c->crc[2] ^ c->crc[15] ^ word;
  memmove(c->crc, c->crc + 1, (N - 1) * sizeof *c->crc);
  c->crc[N - 1] = t;
  c->r[KEY_PLACE] ^= word;
}

// One byte of a word that isn't whole yet.
static void pass_byte(StreamShannon *c, uint8_t *byte, bool encrypt) {
  uint32_t shift = 32 - c->left;
  uint8_t key = (uint8_t)(c->sbuf >> shift);
  uint8_t plain = encrypt ? *byte : *byte ^ key;
  c->mbuf ^= (uint32_t)plain << shift;
  *byte ^= key;
  c->left -= 8;
}

static void pass(StreamShannon *c, uint8_t *bytes, size_t length, bool encrypt) {
  while (c->left && length) {
    pass_byte(c, bytes++, encrypt);
    length--;
    if (c->left == 0) authenticate(c, c->mbuf);
  }
  for (; length >= 4; bytes += 4, length -= 4) {
    cycle(c);
    uint32_t word = aza_le32(bytes);
    uint32_t other = word ^ c->sbuf;
    authenticate(c, encrypt ? word : other);
    aza_put_le32(bytes, other);
  }
  if (length == 0) return;
  cycle(c);
  c->mbuf = 0;
  c->left = 32;
  while (length--) pass_byte(c, bytes++, encrypt);
}

void stream_shannon_encrypt(StreamShannon *c, void *bytes, size_t length) {
  pass(c, bytes, length, true);
}

void stream_shannon_decrypt(StreamShannon *c, void *bytes, size_t length) {
  pass(c, bytes, length, false);
}

void stream_shannon_mac(StreamShannon *c, void *mac, size_t length) {
  if (c->left) authenticate(c, c->mbuf);
  cycle(c);
  c->r[KEY_PLACE] ^= FIRST_KONST ^ c->left << 3;
  c->left = 0;
  for (int i = 0; i < N; i++) c->r[i] ^= c->crc[i];
  diffuse(c);
  uint8_t *out = mac;
  for (size_t i = 0; i < length; i += 4) {
    cycle(c);
    memcpy(out + i, &c->sbuf, length - i < 4 ? length - i : 4);
  }
}
