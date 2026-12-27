// For tests that wait more than they work: each in a process of its own, all at the same time.
#pragma once

#include <spawn.h>
#include <sys/wait.h>

#include "tests/test.h"

typedef struct {
  const char *name;
  void (*run)(void);
} Aside;
#define ASIDE(test) {#test, test}

extern char **environ;

static int run_aside(const Aside *all, size_t count, int argument_count, char **arguments) {
  if (argument_count > 1) {
    for (size_t i = 0; i < count; i++) {
      if (strcmp(all[i].name, arguments[1]) != 0) continue;
      uint64_t since = aza_ticks_ms();
      all[i].run();
      printf("%s %s (%llu ms, %d checks)\n", aza_failures ? "FAIL" : "ok  ", all[i].name, aza_ticks_ms() - since, aza_checks);
      return aza_failures ? 1 : 0;
    }
    return 2;
  }
  pid_t children[count];
  for (size_t i = 0; i < count; i++) {
    char *own[] = {arguments[0], (char *)all[i].name, NULL};
    if (posix_spawn(&children[i], arguments[0], NULL, NULL, own, environ) != 0) return 2;
  }
  int failed = 0;
  for (size_t i = 0; i < count; i++) {
    int status = 0;
    waitpid(children[i], &status, 0);
    failed += status != 0;
    if (WIFSIGNALED(status)) printf("FAIL %s: signal %d\n", all[i].name, WTERMSIG(status));
  }
  printf("%zu tests, %d failed\n", count, failed);
  return failed ? 1 : 0;
}
