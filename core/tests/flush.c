// For tests only: asking the disk to empty its own memory costs milliseconds and one asks at a time, on the whole Mac.
// No test cuts the power, so here it is done at once. Put in front of a test with DYLD_INSERT_LIBRARIES.
#include <fcntl.h>
#include <stdarg.h>
#include <unistd.h>

static int no_flush(int file) { return fcntl(file, F_GETFD) < 0 ? -1 : 0; }
static int no_full_flush(int file, int what, ...) {
  va_list rest;
  va_start(rest, what);
  void *with = va_arg(rest, void *);
  va_end(rest);
  return what == F_FULLFSYNC || what == F_BARRIERFSYNC ? no_flush(file) : fcntl(file, what, with);
}
__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *mine, *its; } PUT[] = {
    {no_flush, fsync}, {no_full_flush, fcntl}};
