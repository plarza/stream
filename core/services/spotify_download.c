// A file from Spotify's CDN while it arrives: one request after the other, each about a second's worth, from
// where it's read on, then what was left out before. Whoever reads waits only for bytes that aren't here yet.
#include "spotify.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

enum {
  LEAST = 1 << 16,        // bytes to ask for at a time
  WAIT_MS = 8000,         // for the next bytes, before the way there counts as broken
  FIRST_WAIT_MS = 10000,  // for a CDN's first answer
  LARGEST_FILE = 1u << 31,
};

typedef struct {
  uint64_t from;
  uint64_t to;
} Span;

struct StreamDownload {
  StreamSpotify *spotify;
  StreamFileId id;
  char *path;
  int file;
  AzaCancel *over;
  AzaSignal *moved;  // for the reader: bytes, the size, or the end
  AzaSignal *asked;  // for the fetcher: somebody is waiting
  AzaSignal *ended;  // the fetcher has

  pthread_mutex_t lock;
  uint64_t size;  // 0: not known
  uint64_t at;    // where the reader is
  uint64_t came;  // bytes so far
  AZA_LIST(Span) here;  // in order, never touching
  Span coming;          // `from` moves on as it comes
  AzaCancel *call;      // the request under way
  bool elsewhere;       // the reader is where this request isn't going
  bool done;
  AzaError problem;     // why it's done without all of it

  // The fetcher's own.
  AzaArena arena;
  StreamCdnUrls urls;
  size_t url;
  uint64_t rate;  // bytes a second
};

// ---- which bytes are here -------------------------------------------------------------------------------------------------

static void add_span(StreamDownload *d, uint64_t from, uint64_t to) {
  size_t first = 0;
  while (first < d->here.count && d->here.items[first].to < from) first++;
  size_t last = first;
  for (; last < d->here.count && d->here.items[last].from <= to; last++) {
    if (d->here.items[last].from < from) from = d->here.items[last].from;
    if (d->here.items[last].to > to) to = d->here.items[last].to;
  }
  if (first == last) {
    AZA_PUSH(&d->here, ((Span){0}));
    last++;
    memmove(&d->here.items[first + 1], &d->here.items[first], (d->here.count - 1 - first) * sizeof(Span));
  }
  d->here.items[first] = (Span){from, to};
  size_t behind = d->here.count - last;
  memmove(&d->here.items[first + 1], &d->here.items[last], behind * sizeof(Span));
  d->here.count = first + 1 + behind;
}

// How many bytes from `at` on are here.
static uint64_t here_from(const StreamDownload *d, uint64_t at) {
  for (size_t i = 0; i < d->here.count; i++) {
    const Span *span = &d->here.items[i];
    if (span->from <= at && at < span->to) return span->to - at;
  }
  return 0;
}

// The first gap from `at` on.
static bool gap_from(const StreamDownload *d, uint64_t at, Span *gap) {
  at += here_from(d, at);
  if (at >= d->size) return false;
  *gap = (Span){at, d->size};
  for (size_t i = d->here.count; i-- > 0;) {
    if (d->here.items[i].from > at) gap->to = d->here.items[i].from;
  }
  return true;
}

// ---- fetching ---------------------------------------------------------------------------------------------------------------

typedef struct {
  StreamDownload *d;
  AzaAnswer *answer;
  uint64_t at;
  uint64_t to;
  bool good;
  bool full;  // the disk is
} Request;

// "bytes 0-65535/1234567"
static bool read_range(const char *header, uint64_t from, uint64_t *size) {
  AzaStr rest = aza_str(header);
  if (!aza_starts(rest, AZA_STR("bytes "))) return false;
  rest = aza_from(rest, 6);
  uint64_t start;
  if (!aza_uint(aza_split(&rest, AZA_STR("-")), &start) || start != from) return false;
  aza_split(&rest, AZA_STR("/"));
  return rest.at && aza_uint(rest, size) && *size > 0 && *size < LARGEST_FILE;
}

static bool begin(void *context, int status, int64_t length) {
  (void)length;
  Request *request = context;
  StreamDownload *d = request->d;
  uint64_t size;
  if (status != 206 || !read_range(aza_header(request->answer, "content-range"), request->at, &size)) return false;
  pthread_mutex_lock(&d->lock);
  bool same = !d->size || d->size == size;
  if (same && !d->size) {
    d->size = size;
    request->full = ftruncate(d->file, (off_t)size) != 0;
    if (request->to > size) request->to = size;
    if (d->coming.to > size) d->coming.to = size;
  }
  pthread_mutex_unlock(&d->lock);
  request->good = same && !request->full;
  if (request->good) aza_raise(d->moved);
  return request->good;
}

static bool write_at(int file, AzaStr bytes, uint64_t at) {
  while (bytes.length) {
    ssize_t wrote = pwrite(file, bytes.at, bytes.length, (off_t)at);
    if (wrote < 0 && errno == EINTR) continue;
    if (wrote <= 0) return false;
    bytes = aza_from(bytes, (size_t)wrote);
    at += (uint64_t)wrote;
  }
  return true;
}

static bool take_piece(void *context, AzaStr bytes) {
  Request *request = context;
  StreamDownload *d = request->d;
  bytes = aza_upto(bytes, request->to - request->at);
  if (!write_at(d->file, bytes, request->at)) {
    request->full = true;
    return false;
  }
  pthread_mutex_lock(&d->lock);
  if (bytes.length) add_span(d, request->at, request->at + bytes.length);
  d->came += bytes.length;
  request->at += bytes.length;
  d->coming.from = request->at;
  pthread_mutex_unlock(&d->lock);
  aza_raise(d->moved);
  return request->at < request->to;
}

typedef enum { FETCHED, AWAY, REFUSED, NO_ROOM, UNWANTED } Fetched;

static Fetched fetch(StreamDownload *d, const char *url, Span span, AzaError *why) {
  AzaArena arena = {0};
  AzaHeader headers[] = {
      {"Range", aza_put_format(&arena, "bytes=%llu-%llu", span.from, span.to - 1).at},
      {"Accept-Encoding", "identity"},
  };
  AzaCancel *call = aza_cancel_new(d->over);
  pthread_mutex_lock(&d->lock);
  d->call = call;
  d->coming = span;
  d->elsewhere = false;
  pthread_mutex_unlock(&d->lock);
  AzaAnswer answer;
  Request request = {.d = d, .answer = &answer, .at = span.from, .to = span.to};
  AzaAsk ask = {
      .url = url, .headers = headers, .header_count = 2, .quiet_ms = d->size ? WAIT_MS : FIRST_WAIT_MS, .connect_ms = STREAM_CONNECT_MS, .cancel = call, .begin = begin, .piece = take_piece, .context = &request,
  };
  uint64_t since = aza_ticks_ms();
  bool good = stream_spotify_http(d->spotify, &ask, &answer, why);
  uint64_t took = aza_ticks_ms() - since;
  pthread_mutex_lock(&d->lock);
  d->call = NULL;
  d->coming = (Span){0};
  bool elsewhere = d->elsewhere;
  pthread_mutex_unlock(&d->lock);
  uint64_t came = request.at - span.from;
  if (came && took) {
    uint64_t rate = came * 1000 / took;
    if (rate < 8 * 1024) rate = 8 * 1024;
    d->rate = d->rate ? (d->rate + rate) / 2 : rate;
  }
  int status = answer.status;
  aza_answer_free(&answer);
  aza_arena_free(&arena);
  aza_cancel_drop(call);
  if (request.full) return NO_ROOM;
  // Before the cancel: the reader may have closed on the very last byte, and the song is whole then.
  if (request.at == request.to) return FETCHED;
  if (aza_cancelled(d->over)) return UNWANTED;
  if (elsewhere) return FETCHED;
  if (request.good || why->problem == AZA_NO_NETWORK) return AWAY;
  if (good) aza_fail(why, AZA_REFUSED, "invalid status code %d", status);
  return REFUSED;
}

static bool resolve(StreamDownload *d, AzaError *error) {
  AzaBuf name = {0};
  aza_add_hex(&name, aza_bytes(d->id.bytes, sizeof d->id.bytes));
  aza_arena_free(&d->arena);
  d->urls = (StreamCdnUrls){0};
  d->url = 0;
  AzaStr path = aza_put_format(&d->arena, "/storage-resolve/files/audio/interactive/%s", name.at);
  aza_free(&name);
  AzaStr message;
  return stream_spotify_api(d->spotify, &d->arena, STREAM_PLAIN, path.at, AZA_NONE, &message, d->over, error) && stream_cdn_read(&d->arena, message, &d->urls, error);
}

// The address to use now, or NULL once all were tried or are out of date.
static const char *address(StreamDownload *d) {
  int64_t now = aza_now_ms();
  while (d->url < d->urls.count && d->urls.items[d->url].until <= now) d->url++;
  return d->url < d->urls.count ? d->urls.items[d->url].url : NULL;
}

// The first bytes, and with them how many there are.
static bool start(StreamDownload *d, AzaError *error) {
  if (!resolve(d, error)) return false;
  if (!address(d)) return aza_fail(error, AZA_FAILED, "all URLs expired");
  AzaError why = {0};
  for (const char *url = address(d); url; url = address(d)) {
    why = (AzaError){0};
    Fetched fetched = fetch(d, url, (Span){0, LEAST}, &why);
    if (fetched == UNWANTED) return aza_fail(error, AZA_CANCELLED, "cancelled");
    if (fetched == NO_ROOM) return aza_fail(error, AZA_FULL, "no room on the disk");
    if (d->size) return true;
    d->url++;
  }
  return aza_failed_with(error, why);
}

static bool next_span(StreamDownload *d, Span *span) {
  pthread_mutex_lock(&d->lock);
  bool more = gap_from(d, d->at, span) || gap_from(d, 0, span);
  pthread_mutex_unlock(&d->lock);
  uint64_t most = d->rate > LEAST ? d->rate : LEAST;
  if (more && span->to - span->from > most) span->to = span->from + most;
  return more;
}

// Until all of it is here.
static bool go_on(StreamDownload *d, AzaError *error) {
  enum { FIRST_PAUSE = 256, MOST_DOUBLINGS = 7 };
  Span span;
  int failed = 0;
  while (next_span(d, &span)) {
    AzaError why = {0};
    const char *url = address(d);
    // They stop working after a while: a song may have been paused for a day.
    if (!url && resolve(d, &why)) url = address(d);
    pthread_mutex_lock(&d->lock);
    uint64_t before = d->came;
    pthread_mutex_unlock(&d->lock);
    Fetched fetched = url ? fetch(d, url, span, &why) : aza_cancelled(d->over) ? UNWANTED : AWAY;
    if (fetched == UNWANTED) return aza_fail(error, AZA_CANCELLED, "cancelled");
    if (fetched == NO_ROOM) return aza_fail(error, AZA_FULL, "no room on the disk");
    if (fetched == FETCHED || d->came > before) {
      failed = 0;
      continue;
    }
    // Nothing came from there: the next address, and once all were tried, new ones after a while.
    d->url++;
    if (address(d)) continue;
    aza_wait(d->asked, d->over, FIRST_PAUSE << (failed < MOST_DOUBLINGS ? failed : MOST_DOUBLINGS));
    failed++;
  }
  return true;
}

static void run(void *context) {
  StreamDownload *d = context;
  AzaError why = {0};
  bool good = start(d, &why) && go_on(d, &why);
  if (good) stream_song_cache_keep(d->spotify->cache, &d->id, d->path, d->size);
  else unlink(d->path);
  pthread_mutex_lock(&d->lock);
  d->done = true;
  d->problem = why;
  pthread_mutex_unlock(&d->lock);
  aza_raise(d->moved);
  aza_raise(d->ended);
}

StreamDownload *stream_download_new(StreamSpotify *spotify, const StreamFileId *file) {
  StreamDownload *d = AZA_NEW(StreamDownload);
  d->spotify = spotify;
  d->id = *file;
  d->over = aza_cancel_new(spotify->over);
  d->moved = aza_signal_new();
  d->asked = aza_signal_new();
  d->ended = aza_signal_new();
  pthread_mutex_init(&d->lock, NULL);
  d->path = stream_song_cache_part(spotify->cache);
  d->file = open(d->path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (d->file >= 0 && aza_run(stream_services_pool(), run, d)) return d;
  d->done = true;
  aza_fail(&d->problem, AZA_FULL, "no room on the disk");
  aza_raise(d->ended);
  return d;
}

bool stream_download_whole(StreamDownload *d) {
  pthread_mutex_lock(&d->lock);
  bool whole = d->done && d->problem.problem == AZA_OK;
  pthread_mutex_unlock(&d->lock);
  return whole;
}

void stream_download_close(StreamDownload *d) {
  if (!d) return;
  aza_cancel(d->over);
  while (!aza_wait(d->ended, NULL, AZA_FOREVER)) {
  }
  if (d->file >= 0) close(d->file);
  aza_cancel_drop(d->over);
  aza_signal_free(d->moved);
  aza_signal_free(d->asked);
  aza_signal_free(d->ended);
  pthread_mutex_destroy(&d->lock);
  aza_arena_free(&d->arena);
  free(d->here.items);
  free(d->path);
  free(d);
}

// ---- reading ------------------------------------------------------------------------------------------------------------------

bool stream_download_size(StreamDownload *d, uint64_t *size, AzaCancel *cancel, AzaError *error) {
  for (;;) {
    pthread_mutex_lock(&d->lock);
    *size = d->size;
    bool done = d->done;
    AzaError problem = d->problem;
    pthread_mutex_unlock(&d->lock);
    if (*size) return true;
    if (done) return aza_failed_with(error, problem);
    if (aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
    aza_wait(d->moved, cancel, AZA_FOREVER);
  }
}

// Has the bytes at `at` come next, if they aren't on their way already.
static void go_to(StreamDownload *d, uint64_t at) {
  d->at = at;
  bool coming = d->coming.from <= at && at < d->coming.to;
  if (!d->call || coming || d->elsewhere) return;
  d->elsewhere = true;
  aza_cancel(d->call);
}

ptrdiff_t stream_download_read(StreamDownload *d, void *out, size_t length, uint64_t at, AzaCancel *cancel, AzaError *error) {
  uint64_t came = 0;
  uint64_t since = aza_ticks_ms();
  bool told = false;
  for (;;) {
    pthread_mutex_lock(&d->lock);
    bool past = at >= d->size;
    uint64_t here = past ? 0 : here_from(d, at);
    AzaError problem = d->problem;
    if (here) d->at = at;
    else if (!past) go_to(d, at);
    if (d->came != came) since = aza_ticks_ms();
    came = d->came;
    pthread_mutex_unlock(&d->lock);
    if (past || !length) return 0;
    if (here) {
      ssize_t got = pread(d->file, out, length < here ? length : (size_t)here, (off_t)at);
      if (got > 0) return got;
      if (got < 0 && errno == EINTR) continue;
      aza_fail(error, AZA_FAILED, "the file can't be read");
      return -1;
    }
    if (problem.problem != AZA_OK) {
      aza_failed_with(error, problem);
      return -1;
    }
    if (!told) aza_raise(d->asked);
    told = true;
    uint64_t waited = aza_ticks_ms() - since;
    if (aza_cancelled(cancel)) {
      aza_fail(error, AZA_CANCELLED, "cancelled");
      return -1;
    }
    if (waited >= WAIT_MS) {
      stream_lost(error);
      return -1;
    }
    aza_wait(d->moved, cancel, (uint32_t)(WAIT_MS - waited));
  }
}
