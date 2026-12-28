// Every test is a process of its own: `playing` runs all of a program's, `playing <name>` one, here, and `playing names`
// says which there are, for tests/run.c, which runs those of every program at the same time.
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
    bool names = strcmp(arguments[1], "names") == 0;
    for (size_t i = 0; i < count; i++) {
      if (names) puts(all[i].name);
      if (names || strcmp(all[i].name, arguments[1]) != 0) continue;
      uint64_t since = aza_ticks_ms();
      all[i].run();
      printf("%s %s (%llu ms, %d checks)\n", aza_failures ? "FAIL" : "ok  ", all[i].name, aza_ticks_ms() - since, aza_checks);
      return aza_failures ? 1 : 0;
    }
    return names ? 0 : 2;
  }
  int failed = 0;
  size_t next = 0;
  for (int running = 0; next < count || running;) {
    if (next < count && running < 8) {
      pid_t child;
      char *own[] = {arguments[0], (char *)all[next++].name, NULL};
      if (posix_spawn(&child, arguments[0], NULL, NULL, own, environ) == 0) running++;
      else failed++;
      continue;
    }
    int status = 0;
    pid_t child = wait(&status);
    running--;
    failed += status != 0;
    if (WIFSIGNALED(status)) printf("FAIL: process %d ended by signal %d\n", child, WTERMSIG(status));
  }
  printf("%zu tests, %d failed\n", count, failed);
  return failed ? 1 : 0;
}
