// Runs every test of every program given, each in a process of its own, as many at once as the processors have room for.
//   run TIMES FLUSH PROGRAM…
// The longest go first, so none is waited for at the end. How much of a processor one uses is known from before (TIMES):
// those that mostly wait go beside many others, and nobody's time is measured on a Mac with more to do than it can. FLUSH is tests/flush.c.
// Only what fails is shown.
#include <fcntl.h>
#include <mach/mach.h>
#include <math.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { MOST = 4096, LONGEST = 128 };  // tests; seconds one may take
typedef struct {
  char program[128], name[128], log[256];
  long last, took, work;  // ms: the quickest it ever was, this time, and of it at work
  double load;            // processors it keeps busy
  uint64_t since;
  pid_t child;
} Piece;
static Piece all[MOST];
static int count;
static char put_in_front[1024];
extern char **environ;

static uint64_t ms(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1000000; }
// How many processors nothing used since this was last asked. Whoever sits at this Mac has theirs first: what is started beyond the rest only waits.
static double idle(int processors) {
  static host_cpu_load_info_data_t was;
  host_cpu_load_info_data_t is;
  mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
  host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&is, &n);
  double all = 0, free_ = is.cpu_ticks[CPU_STATE_IDLE] - was.cpu_ticks[CPU_STATE_IDLE];
  for (int i = 0; i < CPU_STATE_MAX; i++) all += is.cpu_ticks[i] - was.cpu_ticks[i];
  was = is;
  return all > 0 ? processors * free_ / all : 0;
}
static int longest_first(const void *a, const void *b) {
  long x = ((const Piece *)a)->last, y = ((const Piece *)b)->last;
  return (y > x) - (y < x);
}
static void started(Piece *p) {
  posix_spawn_file_actions_t files;
  posix_spawn_file_actions_init(&files);
  posix_spawn_file_actions_addopen(&files, 1, p->log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  posix_spawn_file_actions_adddup2(&files, 1, 2);
  char *words[] = {p->program, p->name, NULL};
  p->since = ms();
  if (posix_spawn(&p->child, p->program, &files, NULL, words, environ) != 0) exit((perror(p->program), 2));
  posix_spawn_file_actions_destroy(&files);
}

int main(int words, char **word) {
  if (words < 4) return 2;
  int processors = 8;
  sysctlbyname("hw.ncpu", &processors, &(size_t){sizeof processors}, NULL, 0);
  for (int i = 3; i < words; i++) {
    char ask[256], line[128];
    snprintf(ask, sizeof ask, "%s names", word[i]);
    FILE *names = popen(ask, "r");
    int before = count;
    while (names && fgets(line, sizeof line, names) && count < MOST) {
      line[strcspn(line, "\n")] = 0;
      Piece *p = &all[count++];
      snprintf(p->program, sizeof p->program, "%s", word[i]);
      snprintf(p->name, sizeof p->name, "%s", line);
      snprintf(p->log, sizeof p->log, "%s.%s.log", p->program, p->name);
      p->last = 1 << 20;  // a new one goes first
      p->load = 1;
    }
    if (!names || pclose(names) != 0 || count == before) return fprintf(stderr, "%s has no tests\n", word[i]), 2;
  }
  FILE *times = fopen(word[1], "r");
  char program[128], name[128];
  long took, work;
  while (times && fscanf(times, "%ld %ld %127s %127s", &took, &work, program, name) == 4)
    for (int i = 0; i < count; i++)
      if (strcmp(all[i].name, name) == 0 && strcmp(all[i].program, program) == 0) {
        all[i].last = took;
        all[i].load = fmin(8, fmax(.125, (double)work / (double)(took + 1)));
      }
  if (times) fclose(times);
  qsort(all, count, sizeof *all, longest_first);
  setenv("DYLD_INSERT_LIBRARIES", word[2], 1);

  double room = 0;                                            // what may still be started, until it is looked at again
  uint64_t looked = 0;
  idle(processors);
  usleep(1 << 17);
  uint64_t since = ms();
  int failed = 0, running = 0;
  double busy = 0;
  for (int first = 0, done = 0; done < count;) {
    if (ms() - looked > 128) looked = ms(), room = fmax(idle(processors), busy < 2 ? 2 : 0);
    // The longest that there is room for.
    for (int i = first; i < count; i++) {
      Piece *p = &all[i];
      if (p->since || (running && (p->load > room || busy + p->load > processors))) continue;
      started(p), running++, busy += p->load, room -= p->load;
    }
    while (first < count && all[first].since) first++;
    int status;
    struct rusage used;
    pid_t child = wait4(-1, &status, WNOHANG, &used);
    if (child <= 0) {
      for (int i = 0; i < count; i++)
        if (all[i].child && ms() - all[i].since > LONGEST * 1000) kill(all[i].child, SIGKILL);
      usleep(1 << 10);
      continue;
    }
    for (int i = 0; i < count; i++) {
      Piece *p = &all[i];
      if (p->child != child) continue;
      p->child = 0, running--, done++, busy -= p->load;
      p->took = (long)(ms() - p->since);
      p->work = (used.ru_utime.tv_sec + used.ru_stime.tv_sec) * 1000 + (used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1000;
      if (!status) break;
      failed++;
      printf("✗ %s %s%s\n", p->program, p->name, WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL ? " ran too long" : "");
      FILE *log = fopen(p->log, "r");
      for (int lines = 0; log && lines < 40 && fgets(put_in_front, sizeof put_in_front, log); lines++) printf("    %s", put_in_front);
      if (log) fclose(log);
      break;
    }
  }
  if ((times = fopen(word[1], "w"))) {
    for (int i = 0; i < count; i++) fprintf(times, "%ld %ld %s %s\n", all[i].took < all[i].last ? all[i].took : all[i].last, all[i].work, all[i].program, all[i].name);
    fclose(times);
  }
  printf("%d tests, %d failed, %.1f s\n", count, failed, (double)(ms() - since) / 1000);
  return failed != 0;
}
