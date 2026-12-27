// Protocol buffers, read and written tag by tag.
#pragma once

#include "base/base.h"

// Goes through a message's fields: `while (stream_proto_next(&p)) switch (p.tag) { case STREAM_BYTES(1): … }`.
// Then `broken` says whether it was one. A field of another kind than is asked for has another tag, and so is
// passed over, as is one nobody knows.
typedef struct {
  AzaStr left;
  uint32_t tag;
  uint64_t number;
  AzaStr bytes;
  bool broken;
} StreamProto;

#define STREAM_NUMBER(field) ((uint32_t)(field) << 3)
#define STREAM_BYTES(field) ((uint32_t)(field) << 3 | 2)

bool stream_proto_next(StreamProto *p);
static inline StreamProto stream_proto(AzaStr message) {
  return (StreamProto){.left = message};
}
static inline int32_t stream_proto_int(const StreamProto *p) {
  return (int32_t)(uint32_t)p->number;
}
// A `sint32`.
static inline int32_t stream_proto_signed(const StreamProto *p) {
  uint32_t n = (uint32_t)p->number;
  return (int32_t)(n >> 1 ^ (0 - (n & 1)));
}
// Into the arena; "" for what isn't UTF-8.
const char *stream_proto_text(AzaArena *arena, const StreamProto *p);

void stream_put_varint(AzaBuf *buf, uint64_t n);
void stream_put_number(AzaBuf *buf, uint32_t field, uint64_t n);
void stream_put_bytes(AzaBuf *buf, uint32_t field, AzaStr bytes);
void stream_put_message(AzaBuf *buf, uint32_t field, AzaBuf *message);  // and frees it
