#include "spotify_signin.h"

#include <CommonCrypto/CommonCrypto.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

const StreamSpotifyPlaces stream_spotify_places = {.accounts = "https://accounts.spotify.com", .api = "https://api.spotify.com/v1"};

enum { WEB_PORT = 8989, PLAYBACK_PORT = 8898 };
static const char PLAYBACK_SCOPES[] = "streaming";
static const char WEB_SCOPES[] =
    "playlist-modify-private playlist-modify-public playlist-read-collaborative playlist-read-private user-follow-read user-library-modify user-library-read "
    "user-modify-playback-state user-read-playback-state user-read-playback-position user-read-private user-read-recently-played";
// Where the browser goes once it's done, which brings the app back.
#define APP_CALLBACK "network-aza-stream://auth-done"

// ---- tokens ------------------------------------------------------------------------------------------------------------------

bool stream_tokens_read(AzaStr json, StreamTokens *tokens) {
  *tokens = (StreamTokens){0};
  AzaArena arena = {0};
  const AzaJson *v = aza_json_read(&arena, json, NULL);
  AzaStr access = aza_json_str(aza_json_get(v, "access_token"));
  if (access.at) {
    tokens->access = aza_text(access);
    tokens->refresh = aza_text(aza_json_str(aza_json_get(v, "refresh_token")));
    tokens->expires_at = stream_json_uint(aza_json_get(v, "expires_at"), 0);
  }
  aza_arena_free(&arena);
  return tokens->access;
}

void stream_tokens_write(AzaBuf *json, const StreamTokens *tokens) {
  AzaJsonOut out = {.buf = json};
  aza_json_open(&out);
  aza_json_key(&out, "access_token");
  aza_json_put_text(&out, tokens->access);
  aza_json_key(&out, "refresh_token");
  aza_json_put_text(&out, tokens->refresh);
  aza_json_key(&out, "expires_at");
  aza_json_put_uint(&out, tokens->expires_at);
  aza_json_close(&out);
}

static uint64_t now_seconds(void) {
  return (uint64_t)(aza_now_ms() / 1000);
}

bool stream_tokens_fresh(const StreamTokens *tokens) {
  return tokens->access && now_seconds() + 90 < tokens->expires_at;
}

void stream_tokens_free(StreamTokens *tokens) {
  free(tokens->access);
  free(tokens->refresh);
  *tokens = (StreamTokens){0};
}

AzaStr stream_tokens_access(AzaArena *arena, AzaStr tokens) {
  return aza_json_str(aza_json_get(aza_json_read(arena, tokens, NULL), "access_token"));
}

static const char *reason(int status) {
  static const struct {
    int status;
    const char *reason;
  } REASONS[] = {
      {400, "Bad Request"},       {401, "Unauthorized"},          {402, "Payment Required"},    {403, "Forbidden"},           {404, "Not Found"},
      {405, "Method Not Allowed"}, {406, "Not Acceptable"},       {408, "Request Timeout"},     {409, "Conflict"},            {410, "Gone"},
      {413, "Payload Too Large"}, {415, "Unsupported Media Type"}, {422, "Unprocessable Entity"}, {429, "Too Many Requests"}, {500, "Internal Server Error"},
      {501, "Not Implemented"},   {502, "Bad Gateway"},           {503, "Service Unavailable"}, {504, "Gateway Timeout"},
  };
  for (size_t i = 0; i < sizeof REASONS / sizeof *REASONS; i++) {
    if (REASONS[i].status == status) return REASONS[i].reason;
  }
  return "<unknown status code>";
}

static bool refused_tokens(int status, AzaStr why, AzaError *error) {
  const char *detail = "sign in again";
  if (aza_same(why, AZA_STR("invalid_grant"))) detail = "the grant expired or was revoked; sign in again";
  if (aza_same(why, AZA_STR("invalid_client"))) detail = "check the Spotify app's Client ID";
  if (error && error->problem == AZA_OK) error->status = status;
  return aza_fail(error, AZA_REFUSED, "Spotify token request failed (%d %s): %s", status, reason(status), detail);
}

// Trades `form` for tokens. Where no new token to renew with comes, the one there was stays.
static bool ask_tokens(AzaHttp *http, const StreamSpotifyPlaces *places, const AzaBuf *form, StreamTokens *tokens, AzaCancel *cancel, AzaError *error) {
  AzaArena arena = {0};
  AzaHeader headers[] = {{"Content-Type", "application/x-www-form-urlencoded"}};
  AzaAsk ask = {.url = aza_put_format(&arena, "%s/api/token", places->accounts).at, .headers = headers, .header_count = 1, .body = aza_all(form), .connect_ms = STREAM_CONNECT_MS, .cancel = cancel};
  AzaAnswer answer;
  bool good = aza_http(http, &ask, &answer, error);
  const AzaJson *v = good ? aza_json_read(&arena, aza_all(&answer.body), NULL) : NULL;
  AzaStr access = aza_json_str(aza_json_get(v, "access_token"));
  if (good && (answer.status < 200 || answer.status > 299)) good = refused_tokens(answer.status, aza_json_str(aza_json_get(v, "error")), error);
  if (good && !access.at) good = aza_fail(error, AZA_MALFORMED, "no access token");
  if (good) {
    free(tokens->access);
    tokens->access = aza_text(access);
    AzaStr refresh = aza_json_str(aza_json_get(v, "refresh_token"));
    if (refresh.at) {
      free(tokens->refresh);
      tokens->refresh = aza_text(refresh);
    }
    uint64_t good_for = stream_json_uint(aza_json_get(v, "expires_in"), 3600);
    tokens->expires_at = now_seconds() + (good_for < UINT32_MAX ? good_for : UINT32_MAX);
  }
  aza_answer_free(&answer);
  aza_arena_free(&arena);
  return good;
}

bool stream_tokens_renew(AzaHttp *http, const StreamSpotifyPlaces *places, const char *client, StreamTokens *tokens, AzaCancel *cancel, AzaError *error) {
  if (!tokens->refresh) return aza_fail(error, AZA_FAILED, "sign in to Spotify again");
  AzaBuf form = {0};
  aza_add_pair(&form, "client_id", aza_str(client));
  aza_add_pair(&form, "grant_type", AZA_STR("refresh_token"));
  aza_add_pair(&form, "refresh_token", aza_str(tokens->refresh));
  bool good = ask_tokens(http, places, &form, tokens, cancel, error);
  aza_free(&form);
  return good;
}

// ---- waiting for the browser ---------------------------------------------------------------------------------------------------

// A pipe that a cancel writes to, so that whatever waits for a socket wakes up.
typedef struct {
  int ends[2];
  AzaCancel *cancel;
  AzaStop stop;
} Wake;

static void wake_up(void *context) {
  Wake *wake = context;
  while (write(wake->ends[1], "", 1) < 0 && errno == EINTR) {
  }
}

static bool wake_open(Wake *wake, AzaCancel *cancel) {
  *wake = (Wake){.ends = {-1, -1}, .cancel = cancel};
  if (pipe(wake->ends) != 0) return false;
  wake->stop = (AzaStop){.stop = wake_up, .context = wake};
  aza_on_cancel(cancel, &wake->stop);
  return true;
}

static void wake_close(Wake *wake) {
  if (wake->ends[0] < 0) return;
  aza_uncancel(wake->cancel, &wake->stop);
  close(wake->ends[0]);
  close(wake->ends[1]);
}

// Until the socket can be read or the time is up; false for the time, and for a cancel.
static bool readable(int socket, const Wake *wake, uint64_t until) {
  for (;;) {
    uint64_t now = aza_ticks_ms();
    if (now >= until || aza_cancelled(wake->cancel)) return false;
    uint64_t left = until - now;
    struct pollfd both[] = {{.fd = socket, .events = POLLIN}, {.fd = wake->ends[0], .events = POLLIN}};
    int ready = poll(both, 2, left < 1 << 30 ? (int)left : 1 << 30);
    if (ready < 0 && errno != EINTR) return false;
    if (ready > 0) return !both[1].revents;
  }
}

static int listen_on(uint16_t port, AzaError *error) {
  int listener = socket(AF_INET, SOCK_STREAM, 0);
  int on = 1;
  struct sockaddr_in here = {.sin_len = sizeof here, .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
  if (listener >= 0) {
    fcntl(listener, F_SETFD, FD_CLOEXEC);
    fcntl(listener, F_SETFL, O_NONBLOCK);
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(listener, (struct sockaddr *)&here, sizeof here) == 0 && listen(listener, 128) == 0) return listener;
  }
  int code = errno;
  if (listener >= 0) close(listener);
  aza_fail(error, AZA_FAILED,
           "Port %u is in use, so Spotify can't hand the sign-in back. Quit whatever is using it (another copy of Stream?) and try again.: %s (os error %d)", port, strerror(code),
           code);
  return -1;
}

static void send_all(int socket, AzaStr bytes) {
  while (bytes.length) {
    ssize_t sent = send(socket, bytes.at, bytes.length, 0);
    if (sent < 0 && errno == EINTR) continue;
    if (sent <= 0) return;
    bytes = aza_from(bytes, (size_t)sent);
  }
}

typedef struct {
  AzaBuf code;
  AzaBuf state;
  AzaBuf error;
  bool has_code;
  bool has_state;
  bool has_error;
} Handed;

static void take_pair(Handed *handed, AzaStr name, AzaStr value) {
  AzaBuf *to = NULL;
  if (aza_same(name, AZA_STR("code"))) {
    to = &handed->code;
    handed->has_code = true;
  } else if (aza_same(name, AZA_STR("state"))) {
    to = &handed->state;
    handed->has_state = true;
  } else if (aza_same(name, AZA_STR("error"))) {
    to = &handed->error;
    handed->has_error = true;
  }
  if (!to) return;
  aza_clear(to);
  aza_from_url(to, value);
  if (!aza_is_utf8(aza_all(to))) aza_clear(to);
}

static void answer_browser(int socket, bool well) {
  AzaBuf body = {0};
  aza_add_format(&body,
                 "<!doctype html><meta name=viewport content='width=device-width'><title>Stream</title>"
                 "<body style='font:17px -apple-system;display:grid;place-items:center;height:90vh;background:#111;color:#eee'>"
                 "<p>%s</p><script>location.href='" APP_CALLBACK "'</script>",
                 well ? "Signed in. You can return to Stream." : "Sign-in was not completed.");
  AzaBuf all = {0};
  aza_add_format(&all, "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", body.length, body.at);
  send_all(socket, aza_all(&all));
  shutdown(socket, SHUT_WR);
  aza_free(&all);
  aza_free(&body);
}

typedef enum { HANDED_OVER, NOT_YET, HANDED_ERROR } Hand;

// One request: Spotify's redirect, a favicon, or anybody's.
static Hand take_request(AzaStr request, int socket, const char *state, AzaBuf *code, AzaError *error) {
  AzaStr line = aza_trim(aza_split(&request, AZA_STR("\n")));
  aza_split(&line, AZA_STR(" "));
  AzaStr target = aza_split(&line, AZA_STR(" "));
  if (!target.length) return NOT_YET;
  if (!aza_starts(target, AZA_STR("/login"))) {
    send_all(socket, AZA_STR("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"));
    return NOT_YET;
  }
  Handed handed = {0};
  aza_split(&target, AZA_STR("?"));
  while (target.at) {
    AzaStr value = aza_split(&target, AZA_STR("&"));
    AzaStr name = aza_split(&value, AZA_STR("="));
    take_pair(&handed, name, value);
  }
  bool ours = handed.has_state && aza_same(aza_all(&handed.state), aza_str(state));
  answer_browser(socket, !handed.has_error && ours && handed.has_code);
  Hand hand = NOT_YET;
  if (handed.has_error) {
    if (aza_same(aza_all(&handed.error), AZA_STR("access_denied"))) aza_fail(error, AZA_REFUSED, "Access wasn't allowed in Spotify.");
    else aza_fail(error, AZA_REFUSED, "Spotify didn't complete the sign-in (%s).", handed.error.at ? handed.error.at : "");
    hand = HANDED_ERROR;
  } else if (ours && handed.has_code) {
    aza_add(code, aza_all(&handed.code));
    hand = HANDED_OVER;
  }
  aza_free(&handed.code);
  aza_free(&handed.state);
  aza_free(&handed.error);
  return hand;
}

static bool wait_for_code(int listener, const char *state, AzaBuf *code, AzaCancel *cancel, AzaError *error) {
  enum { LONGEST_MS = 600000, READ_MS = 5000 };
  Wake wake;
  if (!wake_open(&wake, cancel)) return aza_fail(error, AZA_FAILED, "no room for another file");
  uint64_t until = aza_ticks_ms() + LONGEST_MS;
  Hand hand = NOT_YET;
  while (hand == NOT_YET && readable(listener, &wake, until)) {
    int browser = accept(listener, NULL, NULL);
    if (browser < 0) continue;
    int on = 1;
    fcntl(browser, F_SETFD, FD_CLOEXEC);
    // What it's sent fits its buffer; one that doesn't read can't hold this up.
    fcntl(browser, F_SETFL, O_NONBLOCK);
    setsockopt(browser, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    char request[8192];
    ssize_t length = readable(browser, &wake, aza_ticks_ms() + READ_MS) ? recv(browser, request, sizeof request, 0) : -1;
    if (length > 0) hand = take_request(aza_bytes(request, (size_t)length), browser, state, code, error);
    close(browser);
  }
  wake_close(&wake);
  if (hand == HANDED_OVER) return true;
  if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  return aza_fail(error, AZA_FAILED, "The sign-in timed out. Try again.");
}

// ---- the whole of it --------------------------------------------------------------------------------------------------------------

static void random_word(AzaBuf *word, size_t bytes) {
  uint8_t random[64];
  aza_random(random, bytes);
  aza_add_base64(word, aza_bytes(random, bytes), AZA_BASE64_URL);
}

static void put_page(AzaBuf *url, const StreamSpotifyPlaces *places, StreamApproval what, const char *client, const AzaBuf *redirect, const AzaBuf *state, const AzaBuf *verifier) {
  uint8_t digest[CC_SHA256_DIGEST_LENGTH];
  CC_SHA256(verifier->at, (CC_LONG)verifier->length, digest);
  AzaBuf challenge = {0};
  aza_add_base64(&challenge, aza_bytes(digest, sizeof digest), AZA_BASE64_URL);
  AzaBuf query = {0};
  aza_add_pair(&query, "response_type", AZA_STR("code"));
  aza_add_pair(&query, "client_id", aza_str(client));
  aza_add_pair(&query, "scope", aza_str(what == STREAM_APPROVE_WEB ? WEB_SCOPES : PLAYBACK_SCOPES));
  aza_add_pair(&query, "redirect_uri", aza_all(redirect));
  aza_add_pair(&query, "state", aza_all(state));
  aza_add_pair(&query, "code_challenge_method", AZA_STR("S256"));
  aza_add_pair(&query, "code_challenge", aza_all(&challenge));
  aza_add_pair(&query, "show_dialog", AZA_STR("false"));
  aza_add_format(url, "%s/authorize?%s", places->accounts, query.at);
  aza_free(&query);
  aza_free(&challenge);
}

bool stream_authorize_on(uint16_t port, AzaHttp *http, const StreamSpotifyPlaces *places, StreamApproval what, const char *client, void (*open)(void *context, const char *url),
                         void *context, AzaBuf *tokens, AzaCancel *cancel, AzaError *error) {
  int listener = listen_on(port, error);
  if (listener < 0) return false;
  AzaBuf verifier = {0};
  AzaBuf state = {0};
  AzaBuf redirect = {0};
  AzaBuf url = {0};
  AzaBuf code = {0};
  random_word(&verifier, 48);
  random_word(&state, 16);
  aza_add_format(&redirect, "http://127.0.0.1:%u/login", port);
  put_page(&url, places, what, client, &redirect, &state, &verifier);
  open(context, url.at);
  bool good = wait_for_code(listener, state.at, &code, cancel, error);
  close(listener);
  if (good) {
    AzaBuf form = {0};
    aza_add_pair(&form, "client_id", aza_str(client));
    aza_add_pair(&form, "grant_type", AZA_STR("authorization_code"));
    aza_add_pair(&form, "code", aza_all(&code));
    aza_add_pair(&form, "redirect_uri", aza_all(&redirect));
    aza_add_pair(&form, "code_verifier", aza_all(&verifier));
    StreamTokens got = {0};
    good = ask_tokens(http, places, &form, &got, cancel, error);
    if (good) stream_tokens_write(tokens, &got);
    stream_tokens_free(&got);
    aza_free(&form);
  }
  aza_free(&verifier);
  aza_free(&state);
  aza_free(&redirect);
  aza_free(&url);
  aza_free(&code);
  return good;
}

bool stream_spotify_authorize(AzaHttp *http, const StreamSpotifyPlaces *places, StreamApproval what, const char *client, void (*open)(void *context, const char *url),
                              void *context, AzaBuf *tokens, AzaCancel *cancel, AzaError *error) {
  uint16_t port = what == STREAM_APPROVE_WEB ? WEB_PORT : PLAYBACK_PORT;
  return stream_authorize_on(port, http, places, what, client, open, context, tokens, cancel, error);
}
