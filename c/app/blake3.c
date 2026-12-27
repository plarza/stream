// BLAKE3, for the ids of your files' albums and artists and the names of cached lyrics: short texts, so it's
// plain and not fast.
#include "names.h"

enum { BLOCK = 64, CHUNK = 1024 };
enum { CHUNK_START = 1, CHUNK_END = 2, PARENT = 4, ROOT = 8 };

static const uint32_t IV[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};

typedef struct {
  uint32_t words[8];
} Chain;

static uint32_t turn(uint32_t n, int by) {
  return n >> by | n << (32 - by);
}

static void mix(uint32_t s[16], int a, int b, int c, int d, uint32_t x, uint32_t y) {
  s[a] = s[a] + s[b] + x;
  s[d] = turn(s[d] ^ s[a], 16);
  s[c] = s[c] + s[d];
  s[b] = turn(s[b] ^ s[c], 12);
  s[a] = s[a] + s[b] + y;
  s[d] = turn(s[d] ^ s[a], 8);
  s[c] = s[c] + s[d];
  s[b] = turn(s[b] ^ s[c], 7);
}

static Chain compress(const Chain *chain, const uint8_t block[BLOCK], uint64_t counter, uint32_t length, uint32_t flags) {
  static const uint8_t ORDER[16] = {2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8};
  uint32_t m[16];
  uint32_t s[16];
  for (int i = 0; i < 16; i++) m[i] = aza_le32(block + i * 4);
  memcpy(s, chain, 32);
  memcpy(s + 8, IV, 16);
  s[12] = (uint32_t)counter;
  s[13] = (uint32_t)(counter >> 32);
  s[14] = length;
  s[15] = flags;
  for (int round = 0; round < 7; round++) {
    mix(s, 0, 4, 8, 12, m[0], m[1]);
    mix(s, 1, 5, 9, 13, m[2], m[3]);
    mix(s, 2, 6, 10, 14, m[4], m[5]);
    mix(s, 3, 7, 11, 15, m[6], m[7]);
    mix(s, 0, 5, 10, 15, m[8], m[9]);
    mix(s, 1, 6, 11, 12, m[10], m[11]);
    mix(s, 2, 7, 8, 13, m[12], m[13]);
    mix(s, 3, 4, 9, 14, m[14], m[15]);
    uint32_t next[16];
    for (int i = 0; i < 16; i++) next[i] = m[ORDER[i]];
    memcpy(m, next, sizeof m);
  }
  Chain out;
  for (int i = 0; i < 8; i++) out.words[i] = s[i] ^ s[i + 8];
  return out;
}

static Chain of_chunk(AzaStr bytes, uint64_t place, uint32_t root) {
  Chain chain;
  memcpy(&chain, IV, sizeof chain);
  uint32_t flags = CHUNK_START;
  for (;;) {
    uint8_t block[BLOCK] = {0};
    size_t length = bytes.length < BLOCK ? bytes.length : BLOCK;
    if (length) memcpy(block, bytes.at, length);
    bool last = bytes.length <= BLOCK;
    chain = compress(&chain, block, place, (uint32_t)length, flags | (last ? CHUNK_END | root : 0));
    if (last) return chain;
    bytes = aza_from(bytes, BLOCK);
    flags = 0;
  }
}

// The left half is the largest power of two of chunks that leaves something for the right.
static Chain of_tree(AzaStr bytes, uint64_t place, uint32_t root) {
  if (bytes.length <= CHUNK) return of_chunk(bytes, place, root);
  size_t left = CHUNK;
  while (left * 2 < bytes.length) left *= 2;
  Chain both[2];
  both[0] = of_tree(aza_upto(bytes, left), place, 0);
  both[1] = of_tree(aza_from(bytes, left), place + left / CHUNK, 0);
  Chain key;
  memcpy(&key, IV, sizeof key);
  return compress(&key, (const uint8_t *)both, 0, BLOCK, PARENT | root);
}

void stream_blake3(AzaStr bytes, uint8_t out[32]) {
  Chain chain = of_tree(bytes, 0, ROOT);
  memcpy(out, &chain, 32);
}
