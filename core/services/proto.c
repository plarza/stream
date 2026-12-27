#include "proto.h"

enum { VARINT, EIGHT, LENGTH, GROUP, GROUP_END, FOUR };

static bool take_varint(AzaStr *left, uint64_t *out) {
  uint64_t n = 0;
  for (size_t i = 0; i < 10 && i < left->length; i++) {
    uint8_t byte = (uint8_t)left->at[i];
    if (i == 9 && byte > 1) return false;
    n |= (uint64_t)(byte & 0x7f) << (7 * i);
    if (byte & 0x80) continue;
    *out = n;
    *left = aza_from(*left, i + 1);
    return true;
  }
  return false;
}

static bool take_bytes(AzaStr *left, uint64_t length, AzaStr *out) {
  if (length > left->length) return false;
  *out = aza_upto(*left, (size_t)length);
  *left = aza_from(*left, (size_t)length);
  return true;
}

static bool take_tag(StreamProto *p) {
  uint64_t tag;
  if (!take_varint(&p->left, &tag) || tag > UINT32_MAX || tag >> 3 == 0) return false;
  p->tag = (uint32_t)tag;
  return true;
}

static bool take_value(StreamProto *p) {
  p->number = 0;
  p->bytes = AZA_STR("");
  uint64_t length;
  switch (p->tag & 7) {
    case VARINT: return take_varint(&p->left, &p->number);
    case EIGHT: return take_bytes(&p->left, 8, &p->bytes);
    case FOUR: return take_bytes(&p->left, 4, &p->bytes);
    case LENGTH: return take_varint(&p->left, &length) && take_bytes(&p->left, length, &p->bytes);
    default: return false;
  }
}

// To the end of a group that began, and of those inside it.
static bool pass_group(StreamProto *p) {
  size_t deep = 1;
  while (deep) {
    if (!take_tag(p)) return false;
    uint32_t kind = p->tag & 7;
    if (kind == GROUP) deep++;
    else if (kind == GROUP_END) deep--;
    else if (!take_value(p)) return false;
  }
  return true;
}

bool stream_proto_next(StreamProto *p) {
  while (p->left.length && !p->broken) {
    p->broken = true;
    if (!take_tag(p)) return false;
    bool group = (p->tag & 7) == GROUP;
    if (group ? !pass_group(p) : !take_value(p)) return false;
    p->broken = false;
    if (!group) return true;
  }
  return false;
}

const char *stream_proto_text(AzaArena *arena, const StreamProto *p) {
  return aza_is_utf8(p->bytes) ? aza_put_text(arena, p->bytes) : "";
}

void stream_put_varint(AzaBuf *buf, uint64_t n) {
  for (; n >= 0x80; n >>= 7) aza_add_byte(buf, (uint8_t)(n | 0x80));
  aza_add_byte(buf, (uint8_t)n);
}

void stream_put_number(AzaBuf *buf, uint32_t field, uint64_t n) {
  stream_put_varint(buf, STREAM_NUMBER(field));
  stream_put_varint(buf, n);
}

void stream_put_bytes(AzaBuf *buf, uint32_t field, AzaStr bytes) {
  stream_put_varint(buf, STREAM_BYTES(field));
  stream_put_varint(buf, bytes.length);
  aza_add(buf, bytes);
}

void stream_put_message(AzaBuf *buf, uint32_t field, AzaBuf *message) {
  stream_put_bytes(buf, field, aza_all(message));
  aza_free(message);
}
