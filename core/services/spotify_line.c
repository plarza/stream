#include "shannon.h"
#include "spotify.h"

#include <stdlib.h>

// What this client says it is, everywhere: Spotify's desktop client on a Mac, on the iPhone too, since that is
// whose sign-in it has. As a phone every access point would send it away.
enum { MAC = 1, MAC_OS = 2, ARM = 5, PROTOCOL = 124200290 };
#define CLIENT "librespot 0.8.0"
#define SYSTEM "librespot-0.8.0-Stream20"

struct StreamLine {
  StreamWire *wire;
  pthread_mutex_t lock;  // of sending
  StreamShannon send;
  uint32_t sent;
  StreamShannon receive;
  uint32_t received;
  bool has_head;  // of the packet under way
  uint8_t packet;
  uint16_t length;
};

enum { HEAD = 3, MAC_SIZE = 4 };

// ---- the handshake ------------------------------------------------------------------------------------------

static void put_nested(AzaBuf *buf, uint32_t outer, uint32_t inner, AzaBuf *message) {
  AzaBuf middle = {0};
  stream_put_message(&middle, inner, message);
  stream_put_message(buf, outer, &middle);
}

static void put_hello(AzaBuf *packet, AzaStr public_key) {
  AzaBuf message = {0};
  AzaBuf build = {0};
  stream_put_number(&build, 10, 0);  // the client itself
  stream_put_number(&build, 20, 0);
  stream_put_number(&build, 30, MAC);
  stream_put_number(&build, 40, PROTOCOL);
  stream_put_message(&message, 10, &build);
  stream_put_number(&message, 30, 0);  // Shannon
  AzaBuf keys = {0};
  stream_put_bytes(&keys, 10, public_key);
  stream_put_number(&keys, 20, 1);
  put_nested(&message, 50, 10, &keys);
  uint8_t nonce[16];
  aza_random(nonce, sizeof nonce);
  stream_put_bytes(&message, 60, aza_bytes(nonce, sizeof nonce));
  stream_put_bytes(&message, 70, AZA_STR("\x1e"));
  aza_add(packet, aza_bytes("\0\4", 2));
  aza_put_be32(aza_add_space(packet, 4), (uint32_t)message.length + 6);
  aza_add(packet, aza_all(&message));
  aza_free(&message);
}

static AzaStr inside(AzaStr message, uint32_t field) {
  AzaStr found = AZA_STR("");
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(field)) found = p.bytes;
  }
  return p.broken ? AZA_STR("") : found;
}

static bool wire_failed(StreamWire *wire, StreamWireRead read, AzaCancel *cancel, AzaError *error) {
  if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  if (read == STREAM_WIRE_LATE) return aza_fail(error, AZA_NO_NETWORK, "timed out");
  stream_wire_why(wire, error);
  return false;
}

// The server's half, which is added to `packets`.
static bool read_challenge(StreamWire *wire, AzaBuf *packets, AzaStr *message, uint64_t until, AzaCancel *cancel, AzaError *error) {
  enum { MOST = 1 << 16 };
  uint8_t head[4];
  StreamWireRead read = stream_wire_read(wire, head, sizeof head, until, cancel);
  if (read != STREAM_WIRE_HERE) return wire_failed(wire, read, cancel, error);
  uint32_t size = aza_be32(head);
  if (size < 4 || size > MOST) return aza_fail(error, AZA_MALFORMED, "the server isn't Spotify's");
  aza_add(packets, aza_bytes(head, sizeof head));
  char *body = aza_add_space(packets, size - 4);
  read = stream_wire_read(wire, body, size - 4, until, cancel);
  if (read != STREAM_WIRE_HERE) return wire_failed(wire, read, cancel, error);
  *message = aza_bytes(body, size - 4);
  return true;
}

static void put_answer(AzaBuf *packet, const uint8_t answer[static STREAM_SHA1]) {
  AzaBuf message = {0};
  AzaBuf mac = {0};
  stream_put_bytes(&mac, 10, aza_bytes(answer, STREAM_SHA1));
  put_nested(&message, 10, 10, &mac);
  stream_put_bytes(&message, 20, AZA_STR(""));
  stream_put_bytes(&message, 30, AZA_STR(""));
  aza_put_be32(aza_add_space(packet, 4), (uint32_t)message.length + 4);
  aza_add(packet, aza_all(&message));
  aza_free(&message);
}

static bool shake_hands(StreamLine *line, const uint8_t *server_key, uint64_t until, AzaCancel *cancel, AzaError *error) {
  uint8_t secret[STREAM_DH_SECRET];
  uint8_t number[STREAM_DH];
  aza_random(secret, sizeof secret);
  stream_dh_public(number, secret);
  AzaBuf packets = {0};
  put_hello(&packets, stream_short_number(number, sizeof number));
  stream_wire_send(line->wire, aza_all(&packets));
  AzaStr message;
  bool good = read_challenge(line->wire, &packets, &message, until, cancel, error);
  if (good) {
    AzaStr keys = inside(inside(inside(message, 10), 10), 10);
    AzaStr theirs = inside(keys, 10);
    // Else anybody on the way could be the server.
    good = stream_rsa_signed(server_key, theirs, inside(keys, 30)) && stream_dh(number, theirs, secret);
    if (!good) aza_fail(error, AZA_MALFORMED, "server key verification failed");
  }
  if (good) {
    StreamLineKeys keys;
    stream_line_keys(&keys, stream_short_number(number, sizeof number), aza_all(&packets));
    stream_shannon_key(&line->send, keys.send, sizeof keys.send);
    stream_shannon_key(&line->receive, keys.receive, sizeof keys.receive);
    aza_clear(&packets);
    put_answer(&packets, keys.answer);
    stream_wire_send(line->wire, aza_all(&packets));
    memset_s(&keys, sizeof keys, 0, sizeof keys);
  }
  memset_s(secret, sizeof secret, 0, sizeof secret);
  memset_s(number, sizeof number, 0, sizeof number);
  aza_free(&packets);
  return good;
}

StreamLine *stream_line_open(const char *host, uint16_t port, const uint8_t *server_key, uint64_t until, AzaCancel *cancel, AzaError *error) {
  StreamWire *wire = stream_wire_open(host, port, until, cancel, error);
  if (!wire) return NULL;
  StreamLine *line = AZA_NEW(StreamLine);
  line->wire = wire;
  pthread_mutex_init(&line->lock, NULL);
  if (shake_hands(line, server_key, until, cancel, error)) return line;
  stream_line_close(line);
  return NULL;
}

void stream_line_close(StreamLine *line) {
  if (!line) return;
  stream_wire_close(line->wire);
  pthread_mutex_destroy(&line->lock);
  memset_s(line, sizeof *line, 0, sizeof *line);
  free(line);
}

// ---- packets ----------------------------------------------------------------------------------------------------

void stream_line_send(StreamLine *line, StreamPacket packet, AzaStr payload) {
  if (payload.length > UINT16_MAX) return;
  AzaBuf bytes = {0};
  aza_add_byte(&bytes, packet);
  aza_put_be16(aza_add_space(&bytes, 2), (uint16_t)payload.length);
  aza_add(&bytes, payload);
  size_t length = bytes.length;
  aza_add_space(&bytes, MAC_SIZE);
  // Encrypted and sent in the same order.
  pthread_mutex_lock(&line->lock);
  stream_shannon_nonce(&line->send, line->sent++);
  stream_shannon_encrypt(&line->send, bytes.at, length);
  stream_shannon_mac(&line->send, bytes.at + length, MAC_SIZE);
  stream_wire_send(line->wire, aza_all(&bytes));
  pthread_mutex_unlock(&line->lock);
  aza_free(&bytes);
}

StreamWireRead stream_line_read(StreamLine *line, uint8_t *packet, AzaBuf *payload, uint64_t until, AzaCancel *cancel) {
  aza_clear(payload);
  StreamWireRead read;
  if (!line->has_head) {
    uint8_t head[HEAD];
    read = stream_wire_read(line->wire, head, HEAD, until, cancel);
    if (read != STREAM_WIRE_HERE) return read;
    stream_shannon_nonce(&line->receive, line->received++);
    stream_shannon_decrypt(&line->receive, head, HEAD);
    line->has_head = true;
    line->packet = head[0];
    line->length = aza_be16(head + 1);
  }
  char *bytes = aza_add_space(payload, line->length + (size_t)MAC_SIZE);
  read = stream_wire_read(line->wire, bytes, line->length + (size_t)MAC_SIZE, until, cancel);
  if (read != STREAM_WIRE_HERE) {
    aza_clear(payload);
    return read;
  }
  line->has_head = false;
  stream_shannon_decrypt(&line->receive, bytes, line->length);
  uint8_t mac[MAC_SIZE];
  stream_shannon_mac(&line->receive, mac, MAC_SIZE);
  if (!aza_same_secret(mac, bytes + line->length, MAC_SIZE)) return STREAM_WIRE_OVER;
  payload->length = line->length;
  payload->at[payload->length] = 0;
  *packet = line->packet;
  return STREAM_WIRE_HERE;
}

// ---- signing in ---------------------------------------------------------------------------------------------------

static void put_login(AzaBuf *message, const StreamCredentials *credentials, const char *device) {
  AzaBuf who = {0};
  if (credentials->username) stream_put_bytes(&who, 10, aza_str(credentials->username));
  stream_put_number(&who, 20, credentials->kind);
  stream_put_bytes(&who, 30, credentials->data);
  stream_put_message(message, 10, &who);
  AzaBuf system = {0};
  stream_put_number(&system, 10, ARM);
  stream_put_number(&system, 60, MAC_OS);
  stream_put_bytes(&system, 90, AZA_STR(SYSTEM));
  stream_put_bytes(&system, 100, aza_str(device));
  stream_put_message(message, 50, &system);
  stream_put_bytes(message, 70, AZA_STR(CLIENT));
}

bool stream_welcome_read(AzaArena *arena, AzaStr message, StreamCredentials *welcome) {
  *welcome = (StreamCredentials){0};
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_BYTES(10)) welcome->username = stream_proto_text(arena, &p);
    if (p.tag == STREAM_NUMBER(30)) welcome->kind = (uint32_t)p.number;
    if (p.tag == STREAM_BYTES(40)) welcome->data = aza_put_str(arena, p.bytes);
  }
  return !p.broken && welcome->username && welcome->data.at;
}

static const char *refusal(int *code) {
  switch (*code) {
    case STREAM_TRY_ANOTHER: return "Try another access point";
    case 5: return "Bad connection ID";
    case 9: return "Travel restriction";
    case STREAM_NEEDS_PREMIUM: return "Premium account required";
    case STREAM_BAD_CREDENTIALS: return "Bad credentials";
    case STREAM_NOT_VALIDATED: return "Could not validate credentials";
    case 14: return "Account exists";
    case 15: return "Extra verification required";
    case 16: return "Invalid app key";
    case 17: return "Application banned";
    default: *code = 0; return "Protocol error";
  }
}

bool stream_refusal_read(AzaStr message, int *refused, AzaError *error) {
  int code = STREAM_NOT_REFUSED;
  StreamProto p = stream_proto(message);
  while (stream_proto_next(&p)) {
    if (p.tag == STREAM_NUMBER(10)) code = p.number <= 17 ? (int)p.number : 0;
  }
  if (p.broken || code == STREAM_NOT_REFUSED) return aza_fail(error, AZA_MALFORMED, "the server's answer makes no sense");
  const char *why = refusal(&code);
  *refused = code;
  return aza_fail(error, AZA_REFUSED, "Permission denied { Login failed with reason: %s }", why);
}

bool stream_line_login(StreamLine *line, const StreamCredentials *credentials, const char *device, AzaArena *arena, StreamCredentials *welcome, int *refused, AzaCancel *cancel,
                       AzaError *error) {
  AzaBuf message = {0};
  put_login(&message, credentials, device);
  stream_line_send(line, STREAM_LOGIN, aza_all(&message));
  uint8_t packet = 0;
  StreamWireRead read = stream_line_read(line, &packet, &message, UINT64_MAX, cancel);
  bool good = false;
  if (read != STREAM_WIRE_HERE) wire_failed(line->wire, read, cancel, error);
  else if (packet == STREAM_WELCOMED) good = stream_welcome_read(arena, aza_all(&message), welcome) || aza_fail(error, AZA_MALFORMED, "the server's answer makes no sense");
  else if (packet == STREAM_LOGIN_FAILED) stream_refusal_read(aza_all(&message), refused, error);
  else aza_fail(error, AZA_MALFORMED, "invalid packet %u", packet);
  aza_free(&message);
  return good;
}
