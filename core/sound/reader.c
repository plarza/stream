#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "inside.h"

// ---- a file ---------------------------------------------------------------------------------------

typedef struct {
  StreamBytes bytes;
  int file;
  uint64_t length;
} File;

static ptrdiff_t file_read(StreamBytes *bytes, void *out, size_t length, AzaError *error) {
  File *file = (File *)bytes;
  for (;;) {
    ptrdiff_t got = read(file->file, out, length);
    if (got >= 0) return got;
    if (errno == EINTR) continue;
    aza_fail(error, AZA_FAILED, "%s", strerror(errno));
    if (error) error->status = errno;
    return -1;
  }
}

static bool file_seek(StreamBytes *bytes, uint64_t to) {
  return to <= INT64_MAX && lseek(((File *)bytes)->file, (off_t)to, SEEK_SET) >= 0;
}

static uint64_t file_length(StreamBytes *bytes) {
  return ((File *)bytes)->length;
}

static void file_close(StreamBytes *bytes) {
  close(((File *)bytes)->file);
  free(bytes);
}

StreamBytes *stream_open_file(const char *path, AzaError *error) {
  int descriptor = open(path, O_RDONLY | O_CLOEXEC);
  struct stat about;
  if (descriptor < 0 || fstat(descriptor, &about) != 0) {
    int why = errno;
    if (descriptor >= 0) close(descriptor);
    aza_fail(error, why == ENOENT ? AZA_MISSING : AZA_FAILED, "%s", strerror(why));
    if (error) error->status = why;
    return NULL;
  }
  File *file = AZA_NEW(File);
  file->bytes = (StreamBytes){file_read, file_seek, file_length, file_close, NULL};
  file->file = descriptor;
  file->length = (uint64_t)about.st_size;
  return &file->bytes;
}

// ---- the reader -----------------------------------------------------------------------------------

void reader_open(Reader *reader, StreamBytes *bytes) {
  *reader = (Reader){.bytes = bytes, .buf = aza_alloc(READER_ROOM)};
}

void reader_close(Reader *reader) {
  reader->bytes->close(reader->bytes);
  free(reader->buf);
}

bool reader_broke(const Reader *reader) {
  return reader->broke.problem != AZA_OK;
}

uint64_t reader_at(const Reader *reader) {
  return reader->first + reader->next;
}

uint64_t reader_length(Reader *reader) {
  return reader->bytes->length(reader->bytes);
}

void reader_seek(Reader *reader, uint64_t to) {
  if (to >= reader->first && to <= reader->first + reader->held) {
    reader->next = (size_t)(to - reader->first);
    return;
  }
  reader->first = to;
  reader->held = 0;
  reader->next = 0;
}

bool reader_skip(Reader *reader, uint64_t length) {
  uint64_t to = 0;
  if (__builtin_add_overflow(reader_at(reader), length, &to)) return false;
  reader_seek(reader, to);
  return true;
}

// Reads on behind what's held. Below 0 when it broke, 0 at the end.
static ptrdiff_t reader_more(Reader *reader) {
  if (reader_broke(reader)) return -1;
  uint64_t from = reader->first + reader->held;
  if (reader->theirs != from) {
    if (!reader->bytes->seek(reader->bytes, from)) {
      uint64_t length = reader_length(reader);
      if (length && from >= length) return 0;
      aza_fail(&reader->broke, AZA_FAILED, "can't go to another place in the file");
      return -1;
    }
    reader->theirs = from;
  }
  size_t room = READER_ROOM - reader->held;
  ptrdiff_t got = reader->bytes->read(reader->bytes, reader->buf + reader->held, room < READER_LOOK ? room : READER_LOOK, &reader->broke);
  if (got < 0) {
    if (!reader_broke(reader)) aza_fail(&reader->broke, AZA_FAILED, "the file can't be read");
    return -1;
  }
  reader->held += (size_t)got;
  reader->theirs += (uint64_t)got;
  return got;
}

const uint8_t *reader_look(Reader *reader, size_t want, size_t *got) {
  // What was just read stays, to go back to: a quarter of the buffer.
  size_t keep = reader->next < READER_ROOM / 4 ? reader->next : READER_ROOM / 4;
  if (reader->next + want > READER_ROOM) {
    size_t gone = reader->next - keep;
    memmove(reader->buf, reader->buf + gone, reader->held - gone);
    reader->first += gone;
    reader->held -= gone;
    reader->next = keep;
  }
  while (reader->held - reader->next < want) {
    ptrdiff_t more = reader_more(reader);
    if (more < 0) return NULL;
    if (more == 0) break;
  }
  size_t there = reader->held - reader->next;
  *got = there < want ? there : want;
  return reader->buf + reader->next;
}

bool reader_read(Reader *reader, void *out, size_t length) {
  uint8_t *to = out;
  while (length) {
    size_t got = 0;
    const uint8_t *from = reader_look(reader, length < READER_LOOK ? length : READER_LOOK, &got);
    if (!from || got == 0) return false;
    memcpy(to, from, got);
    reader->next += got;
    to += got;
    length -= got;
  }
  return true;
}

bool box_failed(Reader *reader, AzaError *error, const char *why) {
  if (reader_broke(reader)) return aza_failed_with(error, reader->broke);
  return aza_fail(error, AZA_MALFORMED, "%s", why);
}
