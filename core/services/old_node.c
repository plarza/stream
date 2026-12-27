// The Stream node of before, which held his files until his account did. Only read, and only for files no updated
// device has given to the account yet.
#include "inside.h"

#include <stdatomic.h>

struct StreamOldNode {
  _Atomic uint32_t holds;
  AzaHttp *http;
  char *address;
  StreamProve prove;
  void *context;
  void (*end)(void *context);
  StreamTurn *turn;  // of the token
  char *token;
};

StreamOldNode *stream_old_node_new(AzaHttp *http, const char *address, StreamProve prove, void *context, void (*end)(void *context)) {
  StreamOldNode *node = AZA_NEW(StreamOldNode);
  node->holds = 1;
  node->http = http;
  node->address = aza_text(aza_str(address ? address : "https://stream.aza.network"));
  node->prove = prove;
  node->context = context;
  node->end = end;
  node->turn = stream_turn_new();
  return node;
}

StreamOldNode *stream_old_node_hold(StreamOldNode *node) {
  if (node) atomic_fetch_add(&node->holds, 1);
  return node;
}

void stream_old_node_drop(StreamOldNode *node) {
  if (!node || atomic_fetch_sub(&node->holds, 1) != 1) return;
  if (node->end) node->end(node->context);
  aza_signal_free(node->turn);
  free(node->token);
  free(node->address);
  free(node);
}

static const AzaJson *ask(StreamOldNode *node, AzaArena *arena, const char *path, AzaStr body, AzaCancel *cancel, AzaError *error) {
  AzaHeader headers[] = {{"Content-Type", "application/json"}};
  AzaAsk asking = {.url = aza_put_format(arena, "%s%s", node->address, path).at, .headers = headers, .header_count = body.at ? 1 : 0, .body = body, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  AzaAnswer answer;
  const AzaJson *v = NULL;
  if (aza_http_good(node->http, &asking, &answer, error)) v = aza_json_read(arena, aza_all(&answer.body), error);
  aza_answer_free(&answer);
  return v;
}

static void put_proof(AzaBuf *body, AzaStr challenge, const AzaBuf *certificate, const AzaBuf *proof) {
  AzaBuf text = {0};
  AzaJsonOut out = {.buf = body};
  aza_json_open(&out);
  aza_json_key(&out, "certificate");
  aza_add_base64(&text, aza_all(certificate), AZA_BASE64);
  aza_json_put_str(&out, aza_all(&text));
  aza_clear(&text);
  aza_json_key(&out, "proof");
  aza_add_base64(&text, aza_all(proof), AZA_BASE64);
  aza_json_put_str(&out, aza_all(&text));
  aza_json_key(&out, "challenge");
  aza_json_put_str(&out, challenge);
  aza_json_close(&out);
  aza_free(&text);
}

static bool sign_in(StreamOldNode *node, AzaArena *arena, AzaCancel *cancel, AzaError *error) {
  const AzaJson *v = ask(node, arena, "/v1/challenge", AZA_NONE, cancel, error);
  if (!v) return false;
  AzaStr challenge = aza_json_str(aza_json_get(v, "challenge"));
  if (!challenge.at) return aza_fail(error, AZA_MALFORMED, "no challenge");
  AzaBuf bytes = {0};
  AzaBuf certificate = {0};
  AzaBuf proof = {0};
  AzaBuf body = {0};
  bool good = aza_from_base64(&bytes, challenge, AZA_BASE64) || aza_fail(error, AZA_MALFORMED, "no challenge");
  good = good && node->prove(node->context, aza_all(&bytes), &certificate, &proof, cancel, error);
  if (good) {
    put_proof(&body, challenge, &certificate, &proof);
    v = ask(node, arena, "/v1/session", aza_all(&body), cancel, error);
    AzaStr token = aza_json_str(aza_json_get(v, "token"));
    good = token.at || aza_fail(error, AZA_MALFORMED, "no token");
    if (good) {
      free(node->token);
      node->token = aza_text(token);
    }
  }
  aza_free(&bytes);
  aza_free(&certificate);
  aza_free(&proof);
  aza_free(&body);
  return good;
}

// `refused`: one that was just turned away, or NULL.
static const char *token_of(StreamOldNode *node, AzaArena *arena, const char *refused, AzaCancel *cancel, AzaError *error) {
  if (!stream_turn_take(node->turn, cancel, error)) return NULL;
  bool good = node->token && (!refused || strcmp(node->token, refused) != 0);
  if (!good) good = sign_in(node, arena, cancel, error);
  const char *token = good ? aza_put_text(arena, aza_str(node->token)) : NULL;
  stream_turn_give(node->turn);
  return token;
}

static bool take_answer(const AzaAnswer *answer, uint64_t at, size_t length, AzaBuf *out, AzaError *error) {
  AzaStr all = aza_all(&answer->body);
  if (answer->status == 206) {
    aza_add(out, all);
    return true;
  }
  // The whole file, from one that doesn't do parts.
  if (answer->status == 200) {
    size_t from = at < all.length ? (size_t)at : all.length;
    aza_add(out, aza_upto(aza_from(all, from), length));
    return true;
  }
  if (error && error->problem == AZA_OK) error->status = answer->status;
  if (answer->status == 404) return aza_fail(error, AZA_MISSING, "the device that has this song hasn't sent it yet");
  return aza_fail(error, AZA_REFUSED, "the Stream node answered %d", answer->status);
}

bool stream_old_node_read(StreamOldNode *node, const char *hash, uint64_t at, size_t length, AzaBuf *out, AzaCancel *cancel, AzaError *error) {
  enum { TRIES = 2 };
  if (!length) return true;
  AzaArena arena = {0};
  const char *refused = NULL;
  bool good = false;
  bool answered = false;
  for (int tries = 0; tries < TRIES && !answered; tries++) {
    const char *token = token_of(node, &arena, refused, cancel, error);
    if (!token) break;
    AzaHeader headers[] = {
        {"Authorization", aza_put_format(&arena, "Bearer %s", token).at},
        {"Range", aza_put_format(&arena, "bytes=%llu-%llu", at, at + length - 1).at},
    };
    AzaAsk asking = {.url = aza_put_format(&arena, "%s/v1/files/%s", node->address, hash).at, .headers = headers, .header_count = 2, .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
    AzaAnswer answer;
    if (!aza_http(node->http, &asking, &answer, error)) answered = true;
    else if (answer.status == 401) refused = token;
    else {
      answered = true;
      good = take_answer(&answer, at, length, out, error);
    }
    aza_answer_free(&answer);
  }
  if (!good) aza_fail(error, AZA_REFUSED, "the Stream node doesn't let this device in");
  aza_arena_free(&arena);
  return good;
}
