#include "wire.h"

#include <Network/Network.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>

// Counted: whoever opened it holds it, and so does everything the system has yet to answer. It answers all of it
// once the connection is cancelled, in an order of its own.
struct StreamWire {
  _Atomic uint32_t holds;
  nw_connection_t connection;
  dispatch_queue_t queue;
  AzaSignal *changed;
  pthread_mutex_t lock;
  AzaBuf in;
  size_t taken;    // of `in`
  bool ready;
  bool asking;     // for more bytes
  bool over;
  int code;        // an errno, or 0
};

// How much may wait to be read before the other side is held up.
enum { MOST_WAITING = 1 << 17 };

static void hold(StreamWire *wire) {
  atomic_fetch_add(&wire->holds, 1);
}

static void drop(StreamWire *wire) {
  if (atomic_fetch_sub(&wire->holds, 1) != 1) return;
  nw_release(wire->connection);
  dispatch_release(wire->queue);
  aza_signal_free(wire->changed);
  pthread_mutex_destroy(&wire->lock);
  aza_free(&wire->in);
  free(wire);
}

static void end(StreamWire *wire, nw_error_t why) {
  pthread_mutex_lock(&wire->lock);
  if (!wire->over && why) wire->code = nw_error_get_error_domain(why) == nw_error_domain_posix ? nw_error_get_error_code(why) : EHOSTUNREACH;
  wire->over = true;
  pthread_mutex_unlock(&wire->lock);
  aza_raise(wire->changed);
}

static void ask_for_more(StreamWire *wire);

static void take(StreamWire *wire, dispatch_data_t data, bool last, nw_error_t why) {
  pthread_mutex_lock(&wire->lock);
  wire->asking = false;
  if (wire->taken) {
    size_t left = wire->in.length - wire->taken;
    memmove(wire->in.at, wire->in.at + wire->taken, left);
    wire->in.length = left;
    wire->taken = 0;
  }
  if (data) {
    dispatch_data_apply(data, ^bool(dispatch_data_t region, size_t offset, const void *bytes, size_t length) {
      (void)region;
      (void)offset;
      aza_add(&wire->in, aza_bytes(bytes, length));
      return true;
    });
  }
  bool more = wire->in.length < MOST_WAITING;
  pthread_mutex_unlock(&wire->lock);
  if (last || why) return end(wire, why);
  aza_raise(wire->changed);
  if (more) ask_for_more(wire);
}

// From the wire's queue or, once it's ready, from the reader.
static void ask_for_more(StreamWire *wire) {
  pthread_mutex_lock(&wire->lock);
  bool ask = !wire->asking && !wire->over;
  if (ask) wire->asking = true;
  pthread_mutex_unlock(&wire->lock);
  if (!ask) return;
  hold(wire);
  nw_connection_receive(wire->connection, 1, 1 << 16, ^(dispatch_data_t data, nw_content_context_t context, bool complete, nw_error_t why) {
    // The stream's end is the end of its last message.
    bool last = complete && (!context || nw_content_context_get_is_final(context));
    take(wire, data, last, why);
    drop(wire);
  });
}

static void state_changed(StreamWire *wire, nw_connection_state_t state, nw_error_t why) {
  pthread_mutex_lock(&wire->lock);
  if (state == nw_connection_state_ready) wire->ready = true;
  pthread_mutex_unlock(&wire->lock);
  switch (state) {
    case nw_connection_state_ready:
      aza_raise(wire->changed);
      return ask_for_more(wire);
    // It would wait for another network; whoever asked goes on to another server instead.
    case nw_connection_state_waiting:
    case nw_connection_state_failed: return end(wire, why);
    case nw_connection_state_cancelled: return drop(wire);  // the last there is of these
    default: return;
  }
}

static nw_connection_t connection_to(const char *host, uint16_t port) {
  char text[8];
  snprintf(text, sizeof text, "%u", port);
  nw_endpoint_t place = nw_endpoint_create_host(host, text);
  nw_parameters_t how = nw_parameters_create_secure_tcp(NW_PARAMETERS_DISABLE_PROTOCOL, ^(nw_protocol_options_t tcp) {
    nw_tcp_options_set_no_delay(tcp, true);
  });
  nw_connection_t connection = nw_connection_create(place, how);
  nw_release(place);
  nw_release(how);
  return connection;
}

static uint32_t left_until(uint64_t until) {
  uint64_t now = aza_ticks_ms();
  if (until <= now) return 0;
  return until - now < AZA_FOREVER ? (uint32_t)(until - now) : AZA_FOREVER - 1;
}

StreamWire *stream_wire_open(const char *host, uint16_t port, uint64_t until, AzaCancel *cancel, AzaError *error) {
  if (!host[0] || !port) {
    aza_fail(error, AZA_FAILED, "not an address");
    return NULL;
  }
  StreamWire *wire = AZA_NEW(StreamWire);
  wire->holds = 2;  // the caller's, and that of news of its state
  pthread_mutex_init(&wire->lock, NULL);
  // Its queue's threads look at this only with the lock.
  pthread_mutex_lock(&wire->lock);
  wire->changed = aza_signal_new();
  wire->queue = dispatch_queue_create("wire", DISPATCH_QUEUE_SERIAL);
  wire->connection = connection_to(host, port);
  nw_connection_set_queue(wire->connection, wire->queue);
  nw_connection_set_state_changed_handler(wire->connection, ^(nw_connection_state_t state, nw_error_t why) {
    state_changed(wire, state, why);
  });
  pthread_mutex_unlock(&wire->lock);
  nw_connection_start(wire->connection);
  for (;;) {
    bool moved = aza_wait(wire->changed, cancel, left_until(until));
    pthread_mutex_lock(&wire->lock);
    bool ready = wire->ready;
    bool over = wire->over;
    pthread_mutex_unlock(&wire->lock);
    if (ready && !over) return wire;
    if (aza_cancelled(cancel)) aza_fail(error, AZA_CANCELLED, "cancelled");
    else if (over) stream_wire_why(wire, error);
    else if (moved) continue;
    else aza_fail(error, AZA_NO_NETWORK, "timed out");
    stream_wire_close(wire);
    return NULL;
  }
}

void stream_wire_send(StreamWire *wire, AzaStr bytes) {
  dispatch_data_t data = dispatch_data_create(bytes.at, bytes.length, wire->queue, DISPATCH_DATA_DESTRUCTOR_DEFAULT);
  hold(wire);
  nw_connection_send(wire->connection, data, NW_CONNECTION_DEFAULT_MESSAGE_CONTEXT, true, ^(nw_error_t why) {
    if (why) end(wire, why);
    drop(wire);
  });
  dispatch_release(data);
}

StreamWireRead stream_wire_read(StreamWire *wire, void *out, size_t length, uint64_t until, AzaCancel *cancel) {
  for (;;) {
    pthread_mutex_lock(&wire->lock);
    bool here = wire->in.length - wire->taken >= length;
    bool over = wire->over;
    if (here) {
      if (length) memcpy(out, wire->in.at + wire->taken, length);
      wire->taken += length;
    }
    bool room = wire->in.length - wire->taken < MOST_WAITING;
    pthread_mutex_unlock(&wire->lock);
    if (room) ask_for_more(wire);
    if (here) return STREAM_WIRE_HERE;
    if (over || aza_cancelled(cancel)) return STREAM_WIRE_OVER;
    if (!aza_wait(wire->changed, cancel, left_until(until)) && !aza_cancelled(cancel) && left_until(until) == 0) return STREAM_WIRE_LATE;
  }
}

void stream_wire_why(StreamWire *wire, AzaError *error) {
  pthread_mutex_lock(&wire->lock);
  int code = wire->code;
  pthread_mutex_unlock(&wire->lock);
  char why[128];
  if (!code || strerror_r(code, why, sizeof why) != 0) strlcpy(why, "the connection was closed", sizeof why);
  aza_fail(error, AZA_NO_NETWORK, "%s", why);
}

void stream_wire_close(StreamWire *wire) {
  if (!wire) return;
  nw_connection_cancel(wire->connection);
  drop(wire);
}
