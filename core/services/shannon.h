// The stream cipher of Spotify's access points: it encrypts and authenticates at the same time.
#pragma once

#include "base/base.h"

typedef struct {
  uint32_t r[16];
  uint32_t crc[16];
  uint32_t start[16];  // `r` once the key was in it
  uint32_t konst;
  uint32_t sbuf;
  uint32_t mbuf;
  uint32_t left;  // bits of the word under way
} StreamShannon;

void stream_shannon_key(StreamShannon *c, const void *key, size_t length);
void stream_shannon_nonce(StreamShannon *c, uint32_t nonce);  // before each message
void stream_shannon_encrypt(StreamShannon *c, void *bytes, size_t length);
void stream_shannon_decrypt(StreamShannon *c, void *bytes, size_t length);
void stream_shannon_mac(StreamShannon *c, void *mac, size_t length);
