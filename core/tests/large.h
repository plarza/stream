// The largest libraries are about speed, which only the plain build tells, and only before something is shipped:
// `LARGE=1`. Smaller ones go the same ways every time.
#pragma once
#include <stdlib.h>

static inline bool large(void) {
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
  return false;
#else
  return getenv("LARGE") != NULL;
#endif
}
