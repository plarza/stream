#include "spotify.h"

#include <CommonCrypto/CommonCrypto.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

// Spotify's own page before the Ogg stream, with the song's loudness in it.
enum { HEADER = 0xa7, LOUDNESS = 144 };

struct StreamSound {
  StreamBytes face;
  StreamSpotify *spotify;
  bool holds;         // the session, once it's somebody's
  AzaCancel *cancel;  // theirs
  StreamDownload *download;  // or
  int file;                  // from the cache
  uint64_t size;
  uint64_t start;  // of the song in it
  uint64_t at;     // from there
  bool ogg;
  float db;  // NAN: not known
  float peak;
  bool encrypted;
  uint8_t key[16];
  CCCryptorRef cipher;
  uint64_t cipher_at;  // what it would decrypt next
};

// ---- decrypting -------------------------------------------------------------------------------------------------------------

// AES-128 in counter mode, from any byte on.
static bool cipher_from(StreamSound *s, uint64_t at) {
  static const uint8_t FIRST[] = {0x72, 0xe0, 0x67, 0xfb, 0xdd, 0xcb, 0xcf, 0x77, 0xeb, 0xe8, 0xbc, 0x64, 0x3f, 0x63, 0x0d, 0x93};
  if (s->cipher && s->cipher_at == at) return true;
  if (s->cipher) CCCryptorRelease(s->cipher);
  s->cipher = NULL;
  unsigned __int128 counter = (unsigned __int128)aza_be64(FIRST) << 64 | aza_be64(FIRST + 8);
  counter += at / 16;
  uint8_t block[16];
  aza_put_be64(block, (uint64_t)(counter >> 64));
  aza_put_be64(block + 8, (uint64_t)counter);
  if (CCCryptorCreateWithMode(kCCDecrypt, kCCModeCTR, kCCAlgorithmAES, ccNoPadding, block, s->key, sizeof s->key, NULL, 0, 0, kCCModeOptionCTR_BE, &s->cipher) != kCCSuccess) {
    s->cipher = NULL;
    return false;
  }
  uint8_t skipped[16] = {0};
  size_t moved;
  s->cipher_at = at;
  return at % 16 == 0 || CCCryptorUpdate(s->cipher, skipped, at % 16, skipped, sizeof skipped, &moved) == kCCSuccess;
}

static ptrdiff_t read_file(StreamSound *s, void *out, size_t length, uint64_t at, AzaCancel *cancel, AzaError *error) {
  if (s->download) return stream_download_read(s->download, out, length, at, cancel, error);
  for (;;) {
    ssize_t got = pread(s->file, out, length, (off_t)at);
    if (got >= 0) return got;
    if (errno == EINTR) continue;
    aza_fail(error, AZA_FAILED, "the file can't be read");
    return -1;
  }
}

// Of the file as a whole, decrypted.
static ptrdiff_t read_at(StreamSound *s, void *out, size_t length, uint64_t at, AzaCancel *cancel, AzaError *error) {
  if (length > 1 << 30) length = 1 << 30;
  ptrdiff_t got = read_file(s, out, length, at, cancel, error);
  if (got <= 0 || !s->encrypted) return got;
  size_t moved;
  if (!cipher_from(s, at) || CCCryptorUpdate(s->cipher, out, (size_t)got, out, (size_t)got, &moved) != kCCSuccess) {
    aza_fail(error, AZA_FAILED, "the song can't be decrypted");
    return -1;
  }
  s->cipher_at = at + (uint64_t)got;
  return got;
}

static bool read_all(StreamSound *s, void *out, size_t length, uint64_t at, AzaCancel *cancel, AzaError *error) {
  uint8_t *to = out;
  while (length) {
    ptrdiff_t got = read_at(s, to, length, at, cancel, error);
    if (got < 0) return false;
    if (got == 0) return aza_fail(error, AZA_MALFORMED, "the song is cut short");
    to += got;
    at += (uint64_t)got;
    length -= (size_t)got;
  }
  return true;
}

// ---- as bytes to play ---------------------------------------------------------------------------------------------------------

static ptrdiff_t sound_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  StreamSound *s = (StreamSound *)bytes;
  if (s->at >= s->size - s->start) return 0;
  ptrdiff_t got = read_at(s, out, length, s->start + s->at, s->cancel, error);
  if (got > 0) s->at += (uint64_t)got;
  return got;
}

static bool sound_seek(StreamBytes *bytes, uint64_t to) {
  ((StreamSound *)bytes)->at = to;
  return true;
}

static uint64_t sound_length(StreamBytes *bytes) {
  StreamSound *s = (StreamSound *)bytes;
  return s->size - s->start;
}

bool stream_sound_whole(StreamSound *s) {
  return !s->download || stream_download_whole(s->download);
}

static bool sound_whole(StreamBytes *bytes) {
  return stream_sound_whole((StreamSound *)bytes);
}

static void sound_close(StreamBytes *bytes) {
  stream_sound_close((StreamSound *)bytes);
}

void stream_sound_close(StreamSound *s) {
  if (!s) return;
  stream_download_close(s->download);
  if (s->file >= 0) close(s->file);
  if (s->cipher) CCCryptorRelease(s->cipher);
  aza_cancel_drop(s->cancel);
  StreamSession *session = s->holds ? &s->spotify->face : NULL;
  memset_s(s->key, sizeof s->key, 0, sizeof s->key);
  free(s);
  if (session) session->drop(session);
}

void stream_sound_opened(StreamSound *s, bool loudness, AzaCancel *cancel, StreamOpened *opened) {
  s->spotify->face.hold(&s->spotify->face);
  s->holds = true;
  s->cancel = aza_cancel_hold(cancel);
  *opened = (StreamOpened){.bytes = &s->face, .gain = {.factor = 1}};
  strlcpy(opened->extension, s->ogg ? "ogg" : "mp3", sizeof opened->extension);
  if (loudness && s->ogg) opened->gain = stream_gain_spotify(s->db, s->peak);
}

// ---- opening --------------------------------------------------------------------------------------------------------------------

typedef struct {
  StreamSpotify *spotify;
  AzaCancel *cancel;
  const StreamPlayable *item;
  pthread_mutex_t lock;
  bool found;
  StreamPlayable other;
  AzaArena *arena;
} Others;

static void try_other(void *context, size_t place) {
  Others *others = context;
  if (aza_cancelled(others->cancel)) return;
  StreamUri uri = {.kind = STREAM_URI_TRACK};
  memcpy(uri.id, others->item->others[place], sizeof uri.id);
  AzaArena arena = {0};
  StreamPlayable other;
  bool good = stream_spotify_playable(others->spotify, &arena, &uri, &other, others->cancel, NULL) && other.available && other.file_count;
  pthread_mutex_lock(&others->lock);
  bool first = good && !others->found;
  if (first) {
    others->found = true;
    others->other = other;
  }
  pthread_mutex_unlock(&others->lock);
  aza_arena_free(&arena);
  if (first) aza_cancel(others->cancel);
}

// The song itself, or another release of it that can be played here.
static bool find_release(StreamSpotify *spotify, AzaArena *arena, const StreamUri *uri, StreamPlayable *item, AzaCancel *cancel, AzaError *error) {
  if (!stream_spotify_playable(spotify, arena, uri, item, cancel, error)) return false;
  if (item->available && item->file_count) return true;
  Others others = {.spotify = spotify, .item = item, .lock = PTHREAD_MUTEX_INITIALIZER};
  if (item->available) {
    others.cancel = aza_cancel_new(cancel);
    stream_each(item->other_count, 4, try_other, &others);
    aza_cancel_drop(others.cancel);
  }
  pthread_mutex_destroy(&others.lock);
  if (!others.found && aza_cancelled(cancel)) return aza_fail(error, AZA_CANCELLED, "cancelled");
  if (!others.found) return aza_fail(error, AZA_FAILED, "this song is unavailable on Spotify");
  *item = others.other;
  return true;
}

// Best first; most podcasts only have the last few.
static int best_format(const StreamPlayable *item) {
  static const StreamFormat BEST[] = {STREAM_OGG_320, STREAM_MP3_320, STREAM_MP3_256, STREAM_OGG_160, STREAM_MP3_160, STREAM_OGG_96, STREAM_MP3_96};
  for (size_t i = 0; i < sizeof BEST / sizeof *BEST; i++) {
    if (item->has[BEST[i]]) return (int)BEST[i];
  }
  return -1;
}

static bool is_ogg(int format) {
  return format == STREAM_OGG_96 || format == STREAM_OGG_160 || format == STREAM_OGG_320;
}

static StreamSound *new_sound(StreamSpotify *spotify, const StreamFileId *file, bool ogg) {
  StreamSound *s = AZA_NEW(StreamSound);
  s->face = (StreamBytes){.read = sound_read, .seek = sound_seek, .length = sound_length, .whole = sound_whole, .close = sound_close};
  s->spotify = spotify;
  s->ogg = ogg;
  s->start = ogg ? HEADER : 0;
  s->db = NAN;
  s->peak = NAN;
  s->file = stream_song_cache_open(spotify->cache, file);
  struct stat about;
  if (s->file >= 0 && fstat(s->file, &about) == 0) s->size = (uint64_t)about.st_size;
  if (s->file >= 0 && s->size <= s->start) {
    close(s->file);
    s->file = -1;
    stream_song_cache_drop(spotify->cache, file);
  }
  if (s->file < 0) s->download = stream_download_new(spotify, file);
  return s;
}

static bool read_loudness(StreamSound *s, AzaCancel *cancel, AzaError *error) {
  uint8_t bytes[8];
  if (!read_all(s, bytes, sizeof bytes, LOUDNESS, cancel, error)) return false;
  memcpy(&s->db, bytes, 4);
  memcpy(&s->peak, bytes + 4, 4);
  return true;
}

StreamSound *stream_sound_open(StreamSpotify *spotify, StreamId id, AzaCancel *cancel, AzaError *error) {
  StreamUri uri;
  if (!stream_uri_read(stream_str(id), &uri)) {
    aza_fail(error, AZA_FAILED, "not a song of Spotify's");
    return NULL;
  }
  AzaArena arena = {0};
  StreamPlayable item;
  bool good = find_release(spotify, &arena, &uri, &item, cancel, error);
  aza_arena_free(&arena);
  if (!good) return NULL;
  int format = best_format(&item);
  if (format < 0) {
    aza_fail(error, AZA_FAILED, "this song has no audio on Spotify");
    return NULL;
  }
  const StreamFileId *file = &item.files[format];
  // Its first bytes are on their way while the key is asked for.
  StreamSound *s = new_sound(spotify, file, is_ogg(format));
  s->encrypted = stream_spotify_key(spotify, item.gid, file, s->key, cancel, uri.kind == STREAM_URI_TRACK ? error : NULL);
  // Some podcasts aren't encrypted: there's no key then, and none is needed.
  good = s->encrypted || uri.kind != STREAM_URI_TRACK;
  if (good && s->download) good = stream_download_size(s->download, &s->size, cancel, error);
  if (good && s->size <= s->start) good = aza_fail(error, AZA_MALFORMED, "the song is cut short");
  if (good && s->ogg) good = read_loudness(s, cancel, error);
  if (good) return s;
  stream_sound_close(s);
  return NULL;
}

// ---- keeping one ------------------------------------------------------------------------------------------------------------------

static bool copy_out(StreamSound *s, int out, void (*progress)(void *context, float part), void *context, AzaCancel *cancel, AzaError *error) {
  enum { PIECE = 1 << 16 };
  uint64_t all = s->size - s->start;
  uint8_t *piece = aza_alloc(PIECE);
  uint64_t got = 0;
  bool good = true;
  while (good && got < all) {
    if (aza_cancelled(cancel)) {
      good = aza_fail(error, AZA_CANCELLED, "cancelled");
      break;
    }
    ptrdiff_t n = read_at(s, piece, PIECE, s->start + got, cancel, error);
    if (n <= 0) {
      good = n == 0 && aza_fail(error, AZA_NO_NETWORK, "the download broke off");
      break;
    }
    if (got == 0 && (n < 4 || memcmp(piece, "OggS", 4) != 0)) good = aza_fail(error, AZA_MALFORMED, "the download isn't a song");
    for (ptrdiff_t done = 0; good && done < n;) {
      ssize_t wrote = write(out, piece + done, (size_t)(n - done));
      if (wrote < 0 && errno == EINTR) continue;
      if (wrote <= 0) good = aza_fail(error, errno == ENOSPC || errno == EDQUOT ? AZA_FULL : AZA_FAILED, "the song can't be written: %s", strerror(errno));
      else done += wrote;
    }
    got += (uint64_t)n;
    if (good && progress) progress(context, (float)got / (float)all);
  }
  free(piece);
  return good;
}

bool stream_sound_save(StreamSound *s, const char *to, void (*progress)(void *context, float part), void *context, float *db, float *peak, AzaCancel *cancel, AzaError *error) {
  if (!s->ogg) return aza_fail(error, AZA_FAILED, "no Vorbis audio for this song");
  int out = open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (out < 0) return aza_fail(error, AZA_FAILED, "the song can't be written: %s", strerror(errno));
  bool good = copy_out(s, out, progress, context, cancel, error);
  if (good && fsync(out) != 0) good = aza_fail(error, AZA_FAILED, "the song can't be written: %s", strerror(errno));
  close(out);
  *db = s->db;
  *peak = s->peak;
  return good;
}
