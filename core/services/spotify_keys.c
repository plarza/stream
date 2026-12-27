#include "spotify_keys.h"

#include <CommonCrypto/CommonCrypto.h>
#include <Security/Security.h>

// ---- Diffie-Hellman ---------------------------------------------------------------------------------

enum { LIMBS = STREAM_DH / 8 };
typedef struct {
  uint64_t limb[LIMBS];  // the lowest first
} Number;
typedef unsigned __int128 Wide;

static const Number PRIME = {{
    0xffffffffffffffff, 0xf44c42e9a63a3620, 0xe485b576625e7ec6, 0x4fe1356d6d51c245, 0x302b0a6df25f1437, 0xef9519b3cd3a431b,
    0x514a08798e3404dd, 0x020bbea63b139b22, 0x29024e088a67cc74, 0xc4c6628b80dc1cd1, 0xc90fdaa22168c234, 0xffffffffffffffff,
}};

// Takes the prime off `n` if it's no smaller, or if `over`, which stands above its highest bit.
static void reduce(Number *n, uint64_t over) {
  Number less;
  uint64_t borrow = 0;
  for (int i = 0; i < LIMBS; i++) {
    Wide d = (Wide)n->limb[i] - PRIME.limb[i] - borrow;
    less.limb[i] = (uint64_t)d;
    borrow = (uint64_t)(d >> 64) & 1;
  }
  uint64_t take = 0 - (over | (borrow ^ 1));
  for (int i = 0; i < LIMBS; i++) n->limb[i] = (less.limb[i] & take) | (n->limb[i] & ~take);
}

// a·b/2⁷⁶⁸ mod the prime. The prime ends in 64 ones, so that what makes the lowest limb 0 is that limb itself.
static void times(Number *out, const Number *a, const Number *b) {
  uint64_t t[LIMBS + 2] = {0};
  for (int i = 0; i < LIMBS; i++) {
    uint64_t carry = 0;
    for (int k = 0; k < LIMBS; k++) {
      Wide w = (Wide)a->limb[i] * b->limb[k] + t[k] + carry;
      t[k] = (uint64_t)w;
      carry = (uint64_t)(w >> 64);
    }
    Wide top = (Wide)t[LIMBS] + carry;
    t[LIMBS] = (uint64_t)top;
    t[LIMBS + 1] = (uint64_t)(top >> 64);
    uint64_t m = t[0];
    Wide w = (Wide)m * PRIME.limb[0] + t[0];
    carry = (uint64_t)(w >> 64);
    for (int k = 1; k < LIMBS; k++) {
      w = (Wide)m * PRIME.limb[k] + t[k] + carry;
      t[k - 1] = (uint64_t)w;
      carry = (uint64_t)(w >> 64);
    }
    top = (Wide)t[LIMBS] + carry;
    t[LIMBS - 1] = (uint64_t)top;
    t[LIMBS] = t[LIMBS + 1] + (uint64_t)(top >> 64);
  }
  memcpy(out->limb, t, sizeof out->limb);
  reduce(out, t[LIMBS]);
}

static Number from_bytes(AzaStr bytes) {
  uint8_t whole[STREAM_DH] = {0};
  if (bytes.length) memcpy(whole + STREAM_DH - bytes.length, bytes.at, bytes.length);
  Number n;
  for (int i = 0; i < LIMBS; i++) n.limb[i] = aza_be64(whole + STREAM_DH - 8 * (i + 1));
  reduce(&n, 0);
  return n;
}

// 2⁷⁶⁸ mod the prime: 1 as `times` has it.
static Number one(void) {
  Number n;
  uint64_t carry = 1;
  for (int i = 0; i < LIMBS; i++) {
    Wide w = (Wide)~PRIME.limb[i] + carry;
    n.limb[i] = (uint64_t)w;
    carry = (uint64_t)(w >> 64);
  }
  return n;
}

static void twice(Number *n) {
  uint64_t over = 0;
  for (int i = 0; i < LIMBS; i++) {
    uint64_t next = n->limb[i] >> 63;
    n->limb[i] = n->limb[i] << 1 | over;
    over = next;
  }
  reduce(n, over);
}

bool stream_dh(uint8_t out[static STREAM_DH], AzaStr base, const uint8_t secret[static STREAM_DH_SECRET]) {
  base = stream_short_number((const uint8_t *)base.at, base.length);
  if (base.length > STREAM_DH) return false;
  Number result = one();
  Number square = one();  // 2¹⁵³⁶ mod the prime, which brings a number into the form of `times`
  for (int i = 0; i < 64 * LIMBS; i++) twice(&square);
  Number power = from_bytes(base);
  times(&power, &power, &square);
  for (int bit = 8 * STREAM_DH_SECRET - 1; bit >= 0; bit--) {
    times(&result, &result, &result);
    Number more;
    times(&more, &result, &power);
    uint64_t take = 0 - (uint64_t)(secret[bit / 8] >> (bit % 8) & 1);
    for (int i = 0; i < LIMBS; i++) result.limb[i] = (more.limb[i] & take) | (result.limb[i] & ~take);
  }
  Number plain = {{1}};
  times(&result, &result, &plain);
  for (int i = 0; i < LIMBS; i++) aza_put_be64(out + STREAM_DH - 8 * (i + 1), result.limb[i]);
  return true;
}

void stream_dh_public(uint8_t out[static STREAM_DH], const uint8_t secret[static STREAM_DH_SECRET]) {
  stream_dh(out, AZA_STR("\2"), secret);
}

AzaStr stream_short_number(const uint8_t *number, size_t length) {
  while (length && *number == 0) {
    number++;
    length--;
  }
  return aza_bytes(number, length);
}

// ---- RSA ----------------------------------------------------------------------------------------------

// A public key as PKCS#1 writes it: a sequence of the modulus, with a 0 before it as it isn't negative, and 65537.
static SecKeyRef key_of(const uint8_t modulus[static STREAM_RSA]) {
  static const uint8_t HEAD[] = {0x30, 0x82, 0x01, 0x0a, 0x02, 0x82, 0x01, 0x01, 0x00};
  static const uint8_t TAIL[] = {0x02, 0x03, 0x01, 0x00, 0x01};
  uint8_t der[sizeof HEAD + STREAM_RSA + sizeof TAIL];
  memcpy(der, HEAD, sizeof HEAD);
  memcpy(der + sizeof HEAD, modulus, STREAM_RSA);
  memcpy(der + sizeof HEAD + STREAM_RSA, TAIL, sizeof TAIL);
  CFDataRef data = CFDataCreate(NULL, der, sizeof der);
  const void *names[] = {kSecAttrKeyType, kSecAttrKeyClass};
  const void *values[] = {kSecAttrKeyTypeRSA, kSecAttrKeyClassPublic};
  CFDictionaryRef about = CFDictionaryCreate(NULL, names, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
  SecKeyRef key = SecKeyCreateWithData(data, about, NULL);
  CFRelease(about);
  CFRelease(data);
  return key;
}

bool stream_rsa_signed(const uint8_t key[static STREAM_RSA], AzaStr bytes, AzaStr signature) {
  if (signature.length != STREAM_RSA) return false;
  SecKeyRef known = key_of(key);
  if (!known) return false;
  CFDataRef said = CFDataCreate(NULL, (const uint8_t *)bytes.at, (CFIndex)bytes.length);
  CFDataRef sign = CFDataCreate(NULL, (const uint8_t *)signature.at, (CFIndex)signature.length);
  bool good = SecKeyVerifySignature(known, kSecKeyAlgorithmRSASignatureMessagePKCS1v15SHA1, said, sign, NULL);
  CFRelease(sign);
  CFRelease(said);
  CFRelease(known);
  return good;
}

// ---- keys of a line -------------------------------------------------------------------------------------

void stream_line_keys(StreamLineKeys *keys, AzaStr shared, AzaStr packets) {
  uint8_t data[5 * STREAM_SHA1];
  for (uint8_t i = 0; i < 5; i++) {
    uint8_t place = i + 1;
    CCHmacContext mac;
    CCHmacInit(&mac, kCCHmacAlgSHA1, shared.at, shared.length);
    CCHmacUpdate(&mac, packets.at, packets.length);
    CCHmacUpdate(&mac, &place, 1);
    CCHmacFinal(&mac, data + i * STREAM_SHA1);
  }
  CCHmac(kCCHmacAlgSHA1, data, STREAM_SHA1, packets.at, packets.length, keys->answer);
  memcpy(keys->send, data + STREAM_SHA1, sizeof keys->send);
  memcpy(keys->receive, data + STREAM_SHA1 + sizeof keys->send, sizeof keys->receive);
}

// ---- hashcash -------------------------------------------------------------------------------------------

StreamSolved stream_hashcash(AzaStr context, AzaStr prefix, int32_t length, uint8_t suffix[static 16], AzaCancel *cancel) {
  enum { SECONDS = 5, LOOK = 1 << 12 };
  uint8_t digest[STREAM_SHA1];
  CC_SHA1(context.at, (CC_LONG)context.length, digest);
  uint64_t target = aza_be64(digest + 12);
  CC_SHA1_CTX begun;
  CC_SHA1_Init(&begun);
  CC_SHA1_Update(&begun, prefix.at, (CC_LONG)prefix.length);
  uint64_t since = aza_ticks_ms();
  for (uint64_t counter = 0;; counter++) {
    if (counter % LOOK == 0) {
      if (aza_cancelled(cancel)) return STREAM_UNWANTED;
      if (aza_ticks_ms() - since >= SECONDS * 1000) return STREAM_UNSOLVED;
    }
    aza_put_be64(suffix, target + counter);
    aza_put_be64(suffix + 8, counter);
    CC_SHA1_CTX sha = begun;
    CC_SHA1_Update(&sha, suffix, 16);
    CC_SHA1_Final(digest, &sha);
    uint64_t end = aza_be64(digest + 12);
    uint32_t zeros = end ? (uint32_t)__builtin_ctzll(end) : 64;
    if (zeros >= (uint32_t)length) return STREAM_SOLVED;
  }
}
