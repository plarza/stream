// Spotify's sign-in and its tokens, for whoever asks its Web API.
#pragma once

#include "inside.h"

// On this port in place of the app's own.
bool stream_authorize_on(uint16_t port, AzaHttp *http, const StreamSpotifyPlaces *places, StreamApproval what, const char *client, void (*open)(void *context, const char *url),
                         void *context, AzaBuf *tokens, AzaCancel *cancel, AzaError *error);

typedef struct {
  char *access;
  char *refresh;  // or NULL
  uint64_t expires_at;  // Unix seconds
} StreamTokens;
bool stream_tokens_read(AzaStr json, StreamTokens *tokens);
void stream_tokens_write(AzaBuf *json, const StreamTokens *tokens);
bool stream_tokens_fresh(const StreamTokens *tokens);
bool stream_tokens_renew(AzaHttp *http, const StreamSpotifyPlaces *places, const char *client, StreamTokens *tokens, AzaCancel *cancel, AzaError *error);
void stream_tokens_free(StreamTokens *tokens);
