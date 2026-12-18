#define _DARWIN_C_SOURCE
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/resource.h>
#include <sys/proc.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <libproc.h>
#include <CommonCrypto/CommonHMAC.h>
#include <ctype.h>
#include <signal.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/event.h>
#include "power.h"

#define MIB (1024. * 1024.)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define EQ(a, b) (strcmp((a), (b)) == 0)
#define HAS(a, b) (strstr((a), (b)) != NULL)
#define MAXJ 4096
#define MAXP 4096
#define OBSERVE 1.5
enum Scope { IGNORE, INDIRECT, BATCH, REVIEW };
enum Delay {
  READY,
  VM,
  SWAP,
  WAKE,
  LOAD,
  CACHE,
  PACE,
  MEMORY,
  CPU,
  FIFO,
  RELEASE_PENDING,
  HEAT,
  LID,
  COOLING,
  REASONS
};
static const char *const reasons[REASONS] = {"ready",
                                             "critical memory pressure",
                                             "swap traffic",
                                             "scheduler wake delay",
                                             "CPU backlog",
                                             "low memory headroom",
                                             "spacing out starts",
                                             "memory budget",
                                             "predicted CPU contention",
                                             "earlier worker ahead",
                                             "release pending",
                                             "thermal pressure",
                                             "closed-lid sleep",
                                             "cooling down"};
typedef struct {
  double lowLoad, highLoad, lowSwap, highSwap, cache, goodLag, wait;
  int nice;
} Config;
typedef struct {
  double load, swap, lag, ram, wired, cache, usedSwap, level, pace, budget;
  double cpu, system, compressed, uncompressed, swapIn;
  bool manual;
  int pressure;
  Power power;
  enum Delay cause;
} Meter;
typedef struct {
  uint64_t key;
  unsigned runs;
  double mem, cpu, seconds;
  long long last;
} Pattern;
typedef struct {
  pid_t pid, ppid;
  uint64_t birth, image, key, instance, roleKey;
  const char *operation, *origin, *entry;
  enum Scope launchScope;
  bool completeArgs, rolePromoted, roleProtect;
  uint64_t terminalParent;
  uint32_t terminalDevice;
  bool terminalWrapped, terminalObserve;
  char exe[96];
  double mem, cpu, peakMem, peakCPU, started, queued, paused, admitted, last, consumed;
  double estimateMem, estimateCPU, quietSince, cold;
  double blockedSince, fillLimit, spacing, probeSince;
  enum Delay delay;
  int position;
  unsigned predictionRevision;
  uint64_t ticket, fillThrough;
  bool launch, gitLaunch, detachedTest, testRunner, sessionLeader, gitReader, managed;
  int stream;
  bool eligible, held, active, observing, child, waitingChild, priority, priorityOnly, material;
  bool guarded, learnable, seeded, learned, wasParent, seen, pending, backfilled, adjusted, probe;
} Job;

static Config cfg;
static double cores, ramMiB, tickSeconds;
static Job jobs[MAXJ], prev[MAXJ];
static int nj, np;
static bool dry;
static volatile sig_atomic_t done;
static double now, booted, lastAdmission = -1e8;
static unsigned long admitted, queued, released, expired;
static unsigned long backfilled, adjustedHints, probes;
static double mono(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }
static void onexit(int sig) {
  (void)sig;
  done = 1;
}
static const char *base(const char *s) {
  const char *p = strrchr(s, '/');
  return p ? p + 1 : s;
}
static bool member(const char *s, const char *const names[]) {
  for (int i = 0; names[i]; i++)
    if (EQ(s, names[i]))
      return true;
  return false;
}
#define IS(s, ...) member(s, (const char *const[]){__VA_ARGS__, NULL})
static double clamp(double x) { return fmax(0, fmin(x, 1)); }
static Config defaults(double cpus, double mem) {
  /* Initial ratios from the measured responsive and overloaded ranges.
     The host's policy can refine these without changing any binaries. */
  return (Config){3.08 * cpus, 4.383 * cpus, mem * .002165, mem * .01154, mem * .119, 5.6, 240, 10};
}
static void hardware(void) {
  int cpu = 0;
  uint64_t bytes = 0;
  size_t size = sizeof(cpu);
  sysctlbyname("hw.logicalcpu", &cpu, &size, NULL, 0);
  size = sizeof(bytes);
  sysctlbyname("hw.memsize", &bytes, &size, NULL, 0);
  mach_timebase_info_data_t tb;
  if (cpu <= 0 || !bytes || mach_timebase_info(&tb) != KERN_SUCCESS || !tb.denom)
    exit(5);
  cores = cpu;
  ramMiB = bytes / MIB;
  tickSeconds = 1e-9 * tb.numer / tb.denom;
  cfg = defaults(cores, ramMiB);
}
static void print_config(FILE *f) {
  fprintf(f, "load %g %g\nswap %g %g\ncache %g\nwake %g\nsafety %g\nnice %d\n", cfg.lowLoad,
          cfg.highLoad, cfg.lowSwap, cfg.highSwap, cfg.cache, cfg.goodLag, cfg.wait, cfg.nice);
}
#include "learning.h"
#include "meter.h"
#include "discovery.h"
#include "trees.h"
#include "jev.h"
#include "queue.h"
#include "report.h"
#include "client.h"
#include "service.h"
