// The arithmetic of signing in to Spotify's servers.
#pragma once

#include "base/base.h"
#include "base/task.h"

enum { STREAM_DH = 96, STREAM_DH_SECRET = 95, STREAM_RSA = 256, STREAM_SHA1 = 20 };

// Diffie-Hellman over the 768-bit prime of RFC 2409. Takes the same time whatever the secret.
// `base`^`secret` mod the prime; numbers big-endian but the secret, which is little-endian. False when `base`
// is longer than the prime.
bool stream_dh(uint8_t out[static STREAM_DH], AzaStr base, const uint8_t secret[static STREAM_DH_SECRET]);
void stream_dh_public(uint8_t out[static STREAM_DH], const uint8_t secret[static STREAM_DH_SECRET]);
AzaStr stream_short_number(const uint8_t *number, size_t length);  // without the zeros in front

// Whether `signature` is `key`'s, an RSA modulus with 65537, of `bytes`: PKCS#1 1.5 with SHA-1.
bool stream_rsa_signed(const uint8_t key[static STREAM_RSA], AzaStr bytes, AzaStr signature);

typedef struct {
  uint8_t answer[STREAM_SHA1];  // to the server's challenge
  uint8_t send[32];
  uint8_t receive[32];
} StreamLineKeys;
// `packets`: everything both sides said so far.
void stream_line_keys(StreamLineKeys *keys, AzaStr shared, AzaStr packets);

typedef enum { STREAM_SOLVED, STREAM_UNSOLVED, STREAM_UNWANTED } StreamSolved;
// Looks for a suffix with which SHA-1 of it after `prefix` ends in `length` zero bits, for five seconds.
StreamSolved stream_hashcash(AzaStr context, AzaStr prefix, int32_t length, uint8_t suffix[static 16], AzaCancel *cancel);
