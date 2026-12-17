#define UNIT_TEST
#include "../src/devq.c"
#include <assert.h>

static void test_host(double n, double mem) {
  cores = n;
  ramMiB = mem;
  cfg = defaults(n, mem);
  Meter m = {.load = n * 2.9,
             .swap = mem * .001,
             .cpu = 1,
             .pressure = 1,
             .lag = 3,
             .ram = mem,
             .wired = mem * .12,
             .cache = mem * .15};
  setlevel(&m);
  assert(m.level == 0 && m.budget > mem * .7 && m.budget < mem);
  assert(delay_for(m, 0, m.budget * .9, n, n, true) == READY);
  assert(delay_for(m, m.budget * .8, m.budget * .5, n, n, false) == MEMORY);
  m.load = 4 * n;
  setlevel(&m);
  double stressed = m.level;
  assert(stressed > 0 && stressed < 1 && m.pace > 0);
  lastAdmission = now;
  assert(delay_for(m, 0, 1, n, n, false) == PACE);
  lastAdmission = now - m.pace - .01;
  assert(delay_for(m, 0, 1, n, n, false) == CPU);
  lastAdmission = -1e8;
  m.cpu = .3;
  setlevel(&m);
  assert(m.level < stressed);
  m.cpu = 1;
  m.load = n * 5;
  setlevel(&m);
  assert(m.level == 1 && delay_for(m, 0, 1, 0, 0, true) == LOAD);
  m.load = n;
  m.swap = mem * .015;
  setlevel(&m);
  assert(m.level == 1 && delay_for(m, 0, 1, 0, 0, true) == SWAP);
  m.swap = 1;
  m.lag = 18;
  setlevel(&m);
  assert(m.level == 1 && delay_for(m, 0, 1, 0, 0, true) == WAKE);
  m.lag = 2;
  m.pressure = 4;
  setlevel(&m);
  assert(m.level == 1 && delay_for(m, 0, 1, 0, 0, true) == VM);
  m.pressure = 2;
  m.cache = 0;
  setlevel(&m);
  assert(m.level > 0 && m.level < 1);
  m.pressure = 1;
  setlevel(&m);
  assert(m.level == 0);
  printf("PASS simulated %.0f CPU / %.0f GiB: saturation, backlog, low utilization, paging, delay, "
         "pressure, recovery\n",
         n, mem / 1024);
}
static void test_protection(void) {
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  assert(sleeping_lid(true, true, false) && sleeping_lid(true, false, true));
  assert(!sleeping_lid(false, true, false) && !sleeping_lid(true, false, false));
  Meter healthy = {.ram = ramMiB, .wired = 6000, .cache = 12000, .load = 20,
                   .lag = 2, .pressure = 1, .cpu = 1};
  setlevel(&healthy);
  double until = 0;
  now = 1000;
  lastAdmission = now - 10;
  Meter m = healthy;
  m.power.thermal = FAIR;
  apply_power(&m, &until);
  assert(m.pace == OBSERVE && m.budget == healthy.budget);
  for (int state = SERIOUS; state <= CRITICAL; state++) {
    m = healthy;
    m.power.thermal = state;
    apply_power(&m, &until);
    assert(m.budget == 0 && delay_for(m, 0, 1, 0, 0, true) == HEAT);
  }
  m = healthy;
  m.power.lidSleep = true;
  apply_power(&m, &until);
  assert(delay_for(m, 0, 1, 0, 0, true) == LID);
  now += 3.99;
  m = healthy;
  apply_power(&m, &until);
  assert(delay_for(m, 0, 1, 0, 0, true) == COOLING);
  now += .02;
  m = healthy;
  apply_power(&m, &until);
  assert(delay_for(m, 0, 1, 0, 0, true) == READY);
  puts("PASS thermal pacing, serious and critical heat, sleeping lid, docked Mac and cooldown");

  Job j = {.held = true, .delay = MEMORY, .queued = now - cfg.wait - 1};
  assert(stale_reservations(&j, healthy, 1000, 1000));
  assert(!stale_reservations(&j, healthy, healthy.budget - 1, 2));
  m = healthy;
  m.pressure = 2;
  assert(delay_for(m, 0, m.budget + 1, 0, 0, true) == MEMORY);
  lastAdmission = now - 3.99;
  assert(!stale_reservations(&j, healthy, 1000, 1000));
  lastAdmission = now - 10;
  for (int i = 0; i < 8; i++) {
    m = healthy;
    switch (i) {
    case 0: m.pressure = 2; break;
    case 1: m.pressure = 4; break;
    case 2: m.swap = cfg.lowSwap; break;
    case 3: m.lag = cfg.goodLag; break;
    case 4: m.load = cfg.lowLoad; break;
    case 5: m.power.thermal = FAIR; break;
    case 6: m.power.lidSleep = true; break;
    case 7: m.cache = cfg.cache - 1; break;
    }
    assert(!stale_reservations(&j, m, 1000, 1000));
  }
  j.launch = true;
  assert(!stale_reservations(&j, healthy, 1000, 1000));
  j.launch = false;
  j.delay = FIFO;
  assert(!stale_reservations(&j, healthy, 1000, 1000));
  puts("PASS aged requests respect pressure, actual memory, the head forecast and FIFO");
}

static void test_exit_after_snapshot(void) {
  /* Keep our child alive until we have its birth time, then reap it before
     collect inspects the still-running entry from the earlier snapshot. */
  int gate[2];
  assert(pipe(gate) == 0);
  pid_t pid = fork();
  assert(pid >= 0);
  if (pid == 0) {
    close(gate[1]);
    char c;
    _exit(read(gate[0], &c, 1) == 0 ? 0 : 1);
  }
  close(gate[0]);
  struct proc_bsdinfo b;
  bool identified = info(pid, &b);
  close(gate[1]);
  int result;
  assert(waitpid(pid, &result, 0) == pid && result == 0 && identified);
  assert((unsigned)pid < COUNT(pidmap));
  struct kinfo_proc entry = {0};
  entry.kp_proc.p_pid = pid;
  entry.kp_proc.p_stat = SRUN;
  procs = &entry;
  count = pidmap[pid] = 1;
  jobs[0] = (Job){.pid = pid, .birth = birthof(&b), .key = 43, .active = true,
                  .learnable = true, .last = 100, .started = 95, .peakCPU = .8};
  nj = 1;
  collect();
  assert(nj == 0 && pattern(43) && pattern(43)->runs == 1);
  procs = NULL;
  count = pidmap[pid] = 0;
  puts("PASS learning retained for a worker that exits between snapshot and inspection");
}

int main(void) {
  hardware();
  assert(tickSeconds > 0);
  uint64_t second = (uint64_t)(1 / tickSeconds);
  firstScan = second;
  previousScan = 4 * second;
  assert(!fresh_worker(firstScan - 1, firstScan + 1));
  assert(!fresh_worker(previousScan - 1, 7 * second));
  assert(fresh_worker(previousScan - 1, previousScan + second / 2));
  assert(fresh_worker(previousScan + 1, 7 * second));
  puts("PASS startup exclusion, fork and exec across scans, delayed discovery");
  now = 100;
  test_host(4, 8192);
  test_host(8, 16384);
  test_host(15, 49152);
  test_host(24, 131072);
  cfg = defaults(15, 49152);
  cores = 15;
  ramMiB = 49152;
  Meter m = {.load = 44.45,
             .swap = 106.33,
             .pressure = 2,
             .lag = 5.1,
             .ram = 49152,
             .wired = 6148,
             .cache = 5900,
             .cpu = 1};
  setlevel(&m);
  assert(m.level == 0);
  m.load = 71.84;
  m.swap = 1254;
  setlevel(&m);
  assert(m.level == 1);
  assert(protected_name("claude") && protected_name("codex") && protected_name("t3") &&
         protected_name("bash"));
  assert(!protected_name("seldomseen"));
  char *watch[] = {"starlight", "--watch"};
  assert(interactive_args(2, watch));
  char *one[] = {"x", "kernel.test", "--token", "ABCD"};
  char *two[] = {"x", "kernel.test", "--token", "OTHER"};
  assert(signature("x", 4, one) == signature("x", 4, two));
  assert(signature("y", 4, one) != signature("x", 4, two));
  Job s = {.key = 42,
           .active = true,
           .learnable = true,
           .last = 100,
           .started = 50,
           .peakCPU = 2,
           .peakMem = 4000};
  s.paused = 30;
  finish(&s);
  assert(nPatterns == 1 && pattern(42)->runs == 1 && pattern(42)->seconds == 20);
  s.paused = 0;
  s.peakMem = 1000;
  s.peakCPU = .2;
  finish(&s);
  assert(pattern(42)->mem < 4000 && pattern(42)->mem > 1000);
  s.peakMem = 8000;
  finish(&s);
  assert(pattern(42)->mem == 8000);
  s.held = true;
  finish(&s);
  assert(pattern(42)->runs == 3);
  test_protection();
  test_exit_after_snapshot();
  puts("PASS observed ranges, session exclusions, private signatures, spike response, outlier "
       "decay, incomplete runs");
}
