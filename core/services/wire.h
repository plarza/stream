// A TCP connection, through the system's own: it finds the address, tries IPv6 and IPv4, and goes over
// whichever network is up.
#pragma once

#include "base/base.h"
#include "base/task.h"

typedef struct StreamWire StreamWire;

// `until`: in `aza_ticks_ms`. NULL when it couldn't be reached by then.
StreamWire *stream_wire_open(const char *host, uint16_t port, uint64_t until, AzaCancel *cancel, AzaError *error);
// Behind the caller, in order. Once the connection is over it goes nowhere.
void stream_wire_send(StreamWire *wire, AzaStr bytes);

typedef enum { STREAM_WIRE_HERE, STREAM_WIRE_LATE, STREAM_WIRE_OVER } StreamWireRead;
// All `length` bytes, or none of them yet. Over: closed by the other side, or cancelled.
StreamWireRead stream_wire_read(StreamWire *wire, void *out, size_t length, uint64_t until, AzaCancel *cancel);
// Why it's over, "Connection reset by peer".
void stream_wire_why(StreamWire *wire, AzaError *error);
void stream_wire_close(StreamWire *wire);
