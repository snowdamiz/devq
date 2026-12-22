#define UNIT_TEST
#include "../src/devq.c"
#include <assert.h>

static void test_headroom(void) {
  // Replay the underfilled Mac sample with a waiting 2 GiB job.
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  Meter m = {.load = 15.94, .swap = .04, .lag = 3.53, .cpu = .3638,
             .pressure = 1, .cache = 17211, .budget = 37242, .power.thermal = FAIR};
  now = 1000;
  double until = 0;
  apply_power(&m, &until);
  Job head = {.held = true, .position = 1, .estimateMem = 2082};
  for (int i = 0; i < 7; i++) {
    now += .25;
    lastAdmission = now - .5;
    observeUntil = lastAdmission + OBSERVE;
    track_headroom(m, 21, false);
    assert(capacity(m, 6663, 2082, 1, 1, false, &head) == (i == 6 ? READY : PACE));
  }
  assert(head.spacing == .4);
  Job launch = {.launch = true, .position = 1, .estimateMem = 768};
  lastLaunch = lastAdmission;
  assert(capacity(m, 6663, 768, 1, 1, false, &launch) == READY);
  assert(pace_waiter(&launch, m, READY) == READY);
  assert(pace_waiter(&launch, m, FIFO) == FIFO);
  launch.position = 0;
  assert(capacity(m, 6663, 768, 1, 1, false, &launch) == PACE);
  assert(capacity(m, 28000, 2082, 1, 1, false, &head) == PACE);
  assert(capacity(m, 36000, 2082, 1, 1, false, &head) == MEMORY);
  head.estimateMem = 4096;
  assert(capacity(m, 6663, 4096, 1, 1, false, &head) == PACE);
  head.estimateMem = 2082;
  lastAdmission = now;
  assert(capacity(m, 6663, 2082, 1, 1, false, &head) == PACE);
  for (int i = 0; i < 14; i++) {
    Meter v = m;
    spareSince = now - 2;
    spareSample = now - .25;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.pressure = 2; break;
    case 2: v.power.thermal = SERIOUS; break;
    case 3: v.power.lidSleep = true; break;
    case 4: v.level = .1; break;
    case 5: v.load = cfg.lowLoad; break;
    case 6: v.swap = cfg.lowSwap / 2; break;
    case 7: v.cpu = .75; break;
    case 8: v.lag = cfg.goodLag; break;
    case 9: v.cache = cfg.cache - 1; break;
    case 10: spareSample = now - 3; break;
    case 11: v.cache = cfg.cache + 2100; break;
    }
    track_headroom(v, i == 12 ? 1 : 21, i == 13);
    assert(!can_accelerate(&head, v, 8745));
  }
  puts("PASS sustained headroom speeds queued workers and launches with immediate safety fallback");
}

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
    case 5: m.power.thermal = SERIOUS; break;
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
                  .learnable = true, .managed = true, .last = 100, .started = 95, .peakCPU = .8};
  nj = 1;
  collect();
  assert(nj == 0 && pattern(43) && pattern(43)->runs == 1);
  collect();
  uint64_t t = completion_second();
  assert(completed_minute(t, 0) == 1);
  assert(completed_minute(t + 61, 2) == 2);
  assert(completed_minute(t + 61, 3) == 5);
  assert(completed_minute(t + 120, 1) == 6);
  assert(completed_minute(t + 121, 0) == 1);
  assert(completed_minute(t + 181, 0) == 0);
  puts("PASS rolling exit count expires at 60 seconds without double counting");
  procs = NULL;
  count = pidmap[pid] = 0;
  puts("PASS learning retained for a worker that exits between snapshot and inspection");
}

static void test_compression(void) {
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 100;
  double start = 0;
  for (int i = 0; i < 3; i++, now++)
    assert(cold_pages(&start, 1, 0, 15000, 100) == 0);
  assert(cold_pages(&start, 1, 0, 15000, 100) == 14900);
  assert(cold_pages(&start, 1, .02, 15000, 100) == 0 && start == 0);
  assert(cold_pages(&start, 1, 0, 15000, 0) == 0 && start == 0);
  assert(cold_pages(&start, 1, 0, 100, 120) == 0 && start == 0);
  assert(cold_pages(&start, 4, 0, 15000, 100) == 0 && start == 0);
  Meter m = {.pressure = 2, .cache = 8000, .budget = 35000, .cpu = .18, .load = 5,
             .swap = .3, .lag = 3, .compressed = 19000, .uncompressed = 35000};
  Job probe = {0};
  account_cold(m, 14900);
  double credit = coldCredit;
  assert(credit > 6500 && credit < 7000);
  assert(fabs(compression_credit(m, 60000) - 16000) < .001);
  lastAdmission = 0;
  /* The old calculation blocked even a worker with no incremental charge. */
  assert(delay_for(m, 39000, 0, 0, 1, false) == MEMORY);
  assert(capacity(m, 39000, 0, 0, 1, false, &probe) == READY);
  assert(capacity(m, 39000, 2400, 0, 1, false, &probe) == READY);
  assert(capacity(m, 39000, 3000, 0, 1, false, &probe) == MEMORY);
  for (int i = 0; i < 12; i++) {
    Meter v = m;
    switch (i) {
    case 0: v.pressure = 4; break;
    case 1: v.swap = cfg.lowSwap; break;
    case 2: v.lag = cfg.goodLag; break;
    case 3: v.load = cfg.lowLoad; break;
    case 4: v.cache = cfg.cache - 1; break;
    case 5: v.power.thermal = SERIOUS; break;
    case 6: v.power.lidSleep = true; break;
    case 7: v.cpu = .96; break;
    case 8: v.level = 1; break;
    case 9: v.uncompressed = v.compressed; break;
    case 10: v.pressure = 0; break;
    case 11: v.compressed = 0; break;
    }
    assert(compression_credit(v, 14900) == 0);
  }
  Job held = {.held = true}, fresh = {0};
  lastAdmission = now;
  assert(pace_waiter(&held, m, READY) == PACE);
  assert(pace_waiter(&fresh, m, READY) == READY);
  assert(pace_waiter(&held, m, MEMORY) == MEMORY);
  assert(pace_waiter(&held, m, FIFO) == FIFO);
  lastAdmission = now - .21;
  assert(pace_waiter(&held, m, READY) == READY);
  Meter full = m;
  full.cpu = 1;
  assert(pace_waiter(&held, full, READY) == PACE);
  lastAdmission = now - OBSERVE;
  assert(pace_waiter(&held, full, READY) == READY);
  puts("PASS queued starts recheck capacity between jobs and slow down at saturation");

  Meter fair = m;
  fair.power.thermal = FAIR;
  fair.pressure = 1;
  fair.cache = 12584;
  double until = 0;
  apply_power(&fair, &until);
  double savings = compression_credit(fair, 14900);
  assert(savings == credit);
  lastAdmission = now - 2;
  assert(capacity(fair, 38260, 2408, 0, 1, false, &probe) == PACE);
  lastAdmission = now - 4;
  assert(capacity(fair, 38260, 2408, 0, 1, false, &probe) == READY);
  fair.cache = cfg.cache + 2407;
  assert(capacity(fair, 38260, 2408, 0, 1, false, &probe) == MEMORY);
  fair.cpu = .72;
  assert(compression_credit(fair, 14900) == savings);
  fair.pressure = 2;
  assert(compression_credit(fair, 14900) == 0);
  fair.pressure = 1;
  fair.cpu = .18;
  fair.swap = cfg.lowSwap / 2;
  assert(compression_credit(fair, 14900) == 0);
  lastAdmission = 0;
  puts("PASS fair temperature keeps the full reserve, low paging and a four-second gap for large jobs");

  Meter mild = m;
  mild.ram = ramMiB;
  mild.wired = 7300;
  mild.cache = 5300;
  setlevel(&mild);
  assert(mild.cause == CACHE && mild.level > 0 && mild.budget < m.budget);
  account_cold(mild, 22000);
  double adjusted = coldCredit;
  assert(adjusted > 9000);
  assert(capacity(mild, 41600, 1700, 0, 1, false, &probe) == READY);
  assert(capacity(mild, 40000, 3000, 0, 1, false, &probe) == MEMORY);
  mild.swap = cfg.lowSwap / 2;
  setlevel(&mild);
  assert(compression_credit(mild, 22000) == 0);
  mild.swap = 0;
  mild.cache = cfg.cache / 2 - 1;
  setlevel(&mild);
  assert(compression_credit(mild, 22000) == 0);
  puts("PASS cold footprint accounting, activity resets, forecast limits and pressure gates");

  /* Exercise the real FIFO scheduler and browser replies with a sleeping
     parent whose footprint exceeds the budget. No live workers are signaled. */
  int fd[2][2];
  struct proc_bsdinfo b;
  assert(info(getpid(), &b));
  for (int i = 0; i < 2; i++) {
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, fd[i]));
    assert(!fcntl(fd[i][0], F_SETFL, O_NONBLOCK));
    assert(!fcntl(fd[i][1], F_SETFL, O_NONBLOCK));
    launches[i] = (Job){.pid = getpid(), .birth = birthof(&b), .launch = true,
                        .stream = fd[i][0], .queued = now};
  }
  nLaunches = 2;
  jobs[0] = (Job){.guarded = true, .priority = true, .material = true,
                  .active = true, .mem = 39000};
  nj = 1;
  unsigned char message;
  schedule(m);
  assert(nWaiting == 2 && line[0]->delay == MEMORY && line[1]->delay == FIFO);
  assert(read(fd[0][1], &message, 1) == 1 && message == MEMORY);
  assert(read(fd[1][1], &message, 1) == 1 && message == FIFO);
  jobs[0].cold = 14900;
  now += 4;
  schedule(m);
  assert(read(fd[0][1], &message, 1) == 1 && message == READY);
  assert(nWaiting == 1 && line[0]->stream == fd[1][0]);
  assert(read(fd[1][1], &message, 1) == 1 && message == PACE);
  now += 2;
  schedule(m);
  assert(nWaiting == 1 && read(fd[1][1], &message, 1) == 1 && message == PACE);
  now += 2;
  schedule(m);
  assert(nWaiting == 0 && read(fd[1][1], &message, 1) == 1 && message == READY);
  close(fd[0][1]);
  close(fd[1][1]);
  nj = nLaunches = 0;
  puts("PASS FIFO launches recover one at a time while a sleeping parent remains alive");
}

static void test_paused_memory(void) {
  now = 500;
  lastAdmission = now - .25;
  Meter m = {.ram = ramMiB, .pressure = 1, .cache = 14000, .budget = 36000, .cpu = .41,
             .lag = 3.2, .swap = 2.6, .load = 20, .compressed = 16000, .uncompressed = 32000,
             .power.thermal = FAIR};
  double until = 0;
  apply_power(&m, &until);
  Job small = {.held = true, .mem = 12, .estimateMem = 512};
  Job large = {.held = true, .mem = 12500, .cold = 12400};
  account_cold(m, large.cold + 7600);
  assert(coldCredit == 10000 && wake_cost(&large, m) == 6200);
  assert(capacity(m, 42000, 500, 0, 1, false, &small) == READY && small.spacing == .2);
  assert(capacity(m, 42000, 0, 0, 1, false, &large) == MEMORY);
  assert(capacity(m, 39000, 0, 0, 1, false, &large) == PACE && large.spacing == 4);
  assert(capacity(m, 39000, 1000, 0, 1, false, &large) == MEMORY);
  account_cold(m, 40000);
  assert(coldCredit == 16000 && wake_cost(&large, m) == 2200);
  large.pending = true;
  assert(held_cold(&large) == 0);
  large.pending = false;
  account_cold(m, large.cold + 7600);
  for (int i = 0; i < 10; i++) {
    Meter v = m;
    switch (i) {
    case 0: v.pressure = 2; break;
    case 1: v.swap = cfg.lowSwap / 2; break;
    case 2: v.lag = cfg.goodLag; break;
    case 3: v.load = cfg.lowLoad; break;
    case 4: v.cache = cfg.cache - 1; break;
    case 5: v.power.thermal = SERIOUS; break;
    case 6: v.power.lidSleep = true; break;
    case 7: v.cpu = .95; break;
    case 8: v.level = .1; break;
    case 9: v.pressure = 0; break;
    }
    assert(small_spacing(v, 4) == 4);
  }
  Meter busy = m;
  busy.cpu = .8;
  assert(capacity(busy, 42000, 500, 0, 1, false, &small) == PACE);
  assert(small.spacing > .2 && small.spacing < OBSERVE);
  observeUntil = lastAdmission + OBSERVE;
  assert(capacity(m, 42000, 500, 0, 1, false, &small) == PACE);
  observeUntil = 0;
  puts("PASS paused memory, capped savings, full wake costs and adaptive spacing guards");

  /* Use synthetic expired identities and a private journal. No process is
     stopped or signaled. A release must retire its savings in this scan. */
  int cwd = open(".", O_RDONLY);
  char dir[] = "/tmp/devq-sandbox-paused-XXXXXX";
  assert(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
  jobs[0] = small;
  jobs[1] = large;
  jobs[2] = (Job){.held = true, .mem = 7700, .cold = 7600};
  jobs[3] = (Job){.active = true, .guarded = true, .material = true,
                  .priority = true, .mem = 21788};
  nj = 4;
  for (int i = 0; i < 3; i++) {
    Job *j = &jobs[i];
    j->pid = getpid();
    j->ticket = i + 1;
    j->eligible = j->material = j->priority = true;
    j->queued = now - 10;
    j->predictionRevision = learnedRuns;
  }
  schedule(m);
  assert(jobs[0].active && nWaiting == 2 && line[0] == jobs + 1 && line[0]->delay == MEMORY);
  assert(coldCredit == 10000 && jobs[2].delay == FIFO);
  jobs[3].mem -= 4000;
  now += 4;
  schedule(m);
  assert(jobs[1].active && !jobs[1].cold && coldCredit == 3800);
  assert(nWaiting == 1 && line[0] == jobs + 2 && line[0]->delay == MEMORY);
  assert(unlink("held") == 0 && fchdir(cwd) == 0 && rmdir(dir) == 0);
  close(cwd);
  nj = nWaiting = 0;
  puts("PASS FIFO scheduler retires credit on resume before evaluating the next worker");
}

static void test_recovery(void) {
  cfg = defaults(15, 49152);
  Meter m = {.ram = 49152, .wired = 7200, .cache = 12500, .pressure = 1, .cpu = .45,
             .lag = 3, .load = 14, .swap = 2 * cfg.lowSwap, .power.thermal = FAIR};
  setlevel(&m);
  double reduced = m.budget;
  assert(m.level > 0 && m.cause == SWAP);
  m.swapIn = m.swap;
  setlevel(&m);
  assert(m.level == 0 && m.budget > reduced);
  for (int i = 0; i < 10; i++) {
    Meter v = m;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.swapIn = v.swap / 2; break;
    case 2: v.lag = cfg.goodLag; break;
    case 3: v.load = cfg.lowLoad; break;
    case 4: v.cache = cfg.cache - 1; break;
    case 5: v.power.thermal = SERIOUS; break;
    case 6: v.power.lidSleep = true; break;
    case 7: v.cpu = .95; break;
    case 8: v.pressure = 2; break;
    case 9: v.swapIn = v.swap * .7; break;
    }
    assert(paging_cost(v) == v.swap);
  }
  m.swap = m.swapIn = cfg.highSwap;
  setlevel(&m);
  assert(m.level == 1 && m.cause == SWAP);
  m.swap = m.swapIn = cfg.lowSwap;
  m.cpu = .8;
  setlevel(&m);
  double until = 0;
  apply_power(&m, &until);
  now = 900;
  lastAdmission = now - 10;
  assert(fabs(small_spacing(m, OBSERVE) - .525) < .001);
  Job medium = {.held = true, .learned = true, .estimateMem = 2000};
  assert(worker_spacing(&medium, m, true) == OBSERVE / 2);
  assert(worker_spacing(&medium, m, false) == OBSERVE);
  medium.learned = false;
  assert(worker_spacing(&medium, m, true) == OBSERVE);
  m.manual = true;
  assert(small_spacing(m, OBSERVE) == OBSERVE);
  puts("PASS net swap reads ease pacing, writes and full I/O ceiling retain protection");

  m.manual = false;
  m.cpu = .41;
  m.swap = m.swapIn = 0;
  Job head = {.delay = MEMORY, .held = true, .learned = true, .last = now, .mem = 28,
              .estimateMem = 283};
  assert(!probe_ready(&head, m, false));
  now += 4;
  head.last = now;
  assert(probe_ready(&head, m, false));
  for (int i = 0; i < 19; i++) {
    Meter v = m;
    Job j = head;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.swap = cfg.lowSwap / 2; break;
    case 2: v.lag = cfg.goodLag; break;
    case 3: v.load = cfg.lowLoad; break;
    case 4: v.cache = cfg.cache + 2 * j.estimateMem - 1; break;
    case 5: v.power.thermal = SERIOUS; break;
    case 6: v.power.lidSleep = true; break;
    case 7: v.cpu = .65; break;
    case 8: v.pressure = 2; break;
    case 9: v.level = .01; break;
    case 10: j.learned = false; break;
    case 11: j.seeded = true; break;
    case 12: j.launch = true; break;
    case 13: j.mem = ramMiB / 64 + 1; break;
    case 14: j.estimateMem = ramMiB / 64 + 1; break;
    case 15: j.delay = FIFO; break;
    case 16: j.last = now - .2; break;
    case 17: j.mem = 0; break;
    case 18: break; /* Another probe is still running. */
    }
    assert(!probe_ready(&j, v, i == 18) && !j.probeSince);
    assert(!probe_ready(&j, m, false));
  }
  lastAdmission = now - 1;
  assert(!probe_ready(&head, m, false));
  puts("PASS over-budget probe requires a stable measured FIFO head and spare cache");
}

static void test_stalled_queue(void) {
  ramMiB = 49152;
  cfg = defaults(15, ramMiB);
  now = 900;
  lastAdmission = now - 10;
  Meter m = {.ram = ramMiB, .cpu = .178, .cache = 12000, .lag = 3.1, .swap = 12.8,
             .swapIn = 7.6, .usedSwap = 26800, .budget = 35738, .load = 6.9, .pressure = 1};
  Job head = {.delay = MEMORY, .held = true, .mem = 159, .peakMem = 159, .queued = now - 480,
              .eligible = true, .material = true, .last = now};
  assert(!probe_ready(&head, m, false));
  now += 4;
  head.last = now;
  assert(probe_ready(&head, m, false));
  Job started = head;
  started.held = false;
  started.active = started.probe = true;
  started.admitted = now;
  assert(reserve(&started) == ramMiB / 64);
  for (int i = 0; i < 13; i++) {
    Meter v = m;
    Job j = head;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.pressure = 2; break;
    case 2: v.power.thermal = FAIR; break;
    case 3: v.cache = cfg.cache + ramMiB / 32 - 1; break;
    case 4: v.swap = v.swapIn = cfg.highSwap; break;
    case 5: j.peakMem = ramMiB / 128 + 1; break;
    case 6: j.observing = true; break;
    case 7: j.launch = true; break;
    case 8: j.seeded = true; break;
    case 9: j.peakMem = 0; break;
    case 10: j.queued = now; break;
    case 11: j.last -= .2; break;
    case 12: j.delay = FIFO; break;
    }
    assert(!probe_ready(&j, v, false) && !j.probeSince);
  }
  assert(!probe_ready(&head, m, true));
  puts("PASS unfamiliar small FIFO head requires a fresh sample, extra reserve and a healthy window");

  assert(parent_allowance(m, 26000, 2500) == ramMiB / 16);
  assert(parent_allowance(m, 2600, 2500) == 100);
  assert(parent_allowance(m, 2000, 2500) == 0);
  m.cache = cfg.cache + 4400;
  assert(parent_allowance(m, 26000, 2500) == 2200);
  m.usedSwap = 1900;
  assert(parent_allowance(m, 26000, 2500) == 1900);
  /* A larger observed worker must fit the budget after the allowance.
     It cannot use the small-worker exception if the parent wakes up. */
  Meter warm = m;
  warm.power.thermal = FAIR;
  warm.cache = 12151;
  warm.usedSwap = 29398;
  warm.budget = 36025;
  Job larger = head;
  larger.mem = larger.peakMem = 426;
  parentCredit = parent_allowance(warm, 26000, 0);
  account_cold(warm, 26000);
  assert(capacity(warm, 38406, 0, 0, 1, false, &larger) == READY);
  assert(larger.spacing >= OBSERVE / 2);
  parentCredit = 0;
  account_cold(warm, 0);
  assert(capacity(warm, 38406, 0, 0, 1, false, &larger) == MEMORY);
  larger.probeSince = now - 10;
  assert(!probe_ready(&larger, warm, false));
  for (int i = 0; i < 10; i++) {
    Meter v = m;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.pressure = 2; break;
    case 2: v.power.thermal = SERIOUS; break;
    case 3: v.power.lidSleep = true; break;
    case 4: v.usedSwap = 0; break;
    case 5: v.swap = cfg.lowSwap; break;
    case 6: v.cache = cfg.cache; break;
    case 7: v.lag = cfg.goodLag; break;
    case 8: v.load = cfg.lowLoad; break;
    case 9: v.cpu = .65; break;
    }
    assert(parent_allowance(v, 26000, 2500) == 0);
  }
  /* Exercise schedule and release against expired synthetic identities. */
  int cwd = open(".", O_RDONLY);
  char dir[] = "/tmp/devq-sandbox-recovery-XXXXXX";
  assert(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
  jobs[0] = (Job){.guarded = true, .priority = true, .material = true, .active = true,
                  .mem = 37000, .cold = 26000, .last = now};
  head.pid = getpid();
  head.priority = true;
  head.predictionRevision = learnedRuns;
  head.ticket = 1;
  jobs[1] = head;
  nj = 2;
  schedule(m);
  assert(!parentCredit && jobs[1].held && jobs[1].delay == MEMORY);
  jobs[0].waitingChild = true;
  schedule(m);
  assert(parentCredit == 1900 && jobs[1].active && !jobs[1].probe);
  jobs[0].waitingChild = false;
  schedule(m);
  assert(!parentCredit && !coldCredit);
  puts("PASS only quiet parents of waiting workers receive bounded, reversible headroom");

  head.learned = true;
  head.estimateMem = 180;
  jobs[1] = jobs[2] = head;
  jobs[2].ticket = 2;
  nj = 3;
  double begin = now + 1;
  for (int i = 0; i <= 20; i++) {
    now = begin + i * .2;
    jobs[1].last = jobs[2].last = now;
    schedule(m);
    if (i < 20)
      assert(jobs[1].held && jobs[2].held);
  }
  assert(jobs[1].probe && jobs[2].held && jobs[2].delay == PACE);
  assert(nextProbe > now && nextProbe < now + 1);
  now += .2;
  jobs[2].last = now;
  schedule(m);
  assert(jobs[2].held && !jobs[2].probeSince);
  jobs[1] = jobs[2];
  nj = 2;
  for (int i = 0; i <= 4; i++) {
    now = begin + 4.4 + i * .2;
    jobs[1].last = now;
    schedule(m);
    if (i < 4)
      assert(jobs[1].held);
  }
  assert(jobs[1].probe && nextProbe > now);
  m.pressure = 2;
  now += .2;
  schedule(m);
  assert(nextProbe == 0);
  assert(unlink("held") == 0 && fchdir(cwd) == 0 && rmdir(dir) == 0);
  close(cwd);
  nj = nWaiting = 0;
  puts("PASS consecutive learned probes reuse healthy scans only after exit and reset on pressure");
}

static void test_backfill(void) {
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 100;
  lastAdmission = 80;
  Meter m = {.cpu = .19, .ram = ramMiB, .pressure = 1, .cache = 10900, .lag = 3,
             .swap = .4, .load = 4, .budget = 36400};
  Job head = {.delay = MEMORY, .held = true, .seeded = true, .mem = 53,
              .estimateMem = 23552, .queued = 50};
  double extra = reserve(&head) - head.mem;
  assert(!stalled(&head, m));
  now += 4;
  assert(stalled(&head, m));
  double spare = m.budget - 17160;
  assert(spare < extra && spare + hint_margin(&head, m, extra) >= extra);
  assert(reserve(&head) == 23552);
  Meter tight = m;
  tight.cache = cfg.cache + 100;
  assert(hint_margin(&head, tight, extra) == 100);
  head.learned = true;
  assert(hint_margin(&head, m, extra) == 0);
  head.learned = false;
  head.launch = true;
  assert(hint_margin(&head, m, extra) == 0);
  head.launch = false;
  for (int i = 0; i < 10; i++) {
    Meter other = m;
    Job j = head;
    switch (i) {
    case 0: other.power.thermal = SERIOUS; break;
    case 1: other.power.lidSleep = true; break;
    case 2: other.pressure = 4; break;
    case 3: other.swap = cfg.lowSwap; break;
    case 4: other.lag = cfg.goodLag; break;
    case 5: other.load = cfg.lowLoad; break;
    case 6: other.cache = cfg.cache - 1; break;
    case 7: other.cpu = 1; break;
    case 8: other.level = 1; break;
    case 9: j.delay = PACE; break;
    }
    assert(!stalled(&j, other) && j.blockedSince == 0);
    j.delay = MEMORY;
    assert(!stalled(&j, m));
  }
  Meter mild = m;
  mild.pressure = 2;
  mild.power.thermal = FAIR;
  assert(stalled(&head, mild) && hint_margin(&head, mild, extra) == 0);
  mild.cpu = .7;
  assert(!stalled(&head, mild));
  nextTicket = 25;
  assert(fill_room(&head, 2000, 0, 5000) == 1000);
  nextTicket++;
  assert(head.fillThrough == 25);
  assert(fill_room(&head, 3500, 900, 5000) == 100);
  assert(fill_room(&head, 3500, 1000, 5000) == 0);
  assert(fill_room(&head, 4100, 900, 5000) == 0);
  assert(head.fillThrough == 25);
  assert(fill_room(&head, 3000, 0, 5000) == 1500 && head.fillThrough == 26);
  lastAdmission = now;
  assert(fill_room(&head, 1500, 0, 5000) == 0);
  puts("PASS oversized hints, stable pressure gates, bounded backfill and head reservation");
}

static void test_coverage(void) {
  char *reader[] = {"git", "-C", "/tmp", "--no-pager", "log", "--all"};
  char *transfer[] = {"git", "-c", "x=y", "fetch", "--no-tags"};
  char *hook[] = {"git", "commit"};
  char *alias[] = {"git", "custom"};
  char *writer[] = {"git", "log", "--output=report"};
  assert(git_mode(COUNT(reader), reader) == GIT_READER);
  assert(git_mode(COUNT(transfer), transfer) == GIT_BEFORE_EXEC);
  assert(git_mode(COUNT(hook), hook) == GIT_SKIP && git_mode(COUNT(alias), alias) == GIT_SKIP);
  assert(git_mode(COUNT(writer), writer) == GIT_BEFORE_EXEC);
  char *run[] = {"bun", "test", "--isolate"};
  char *watch[] = {"bun", "test", "--watch"};
  assert(test_command("bun.native", COUNT(run), run));
  assert(!test_command("bun", COUNT(watch), watch) && !test_command("agent", COUNT(run), run));
  Meter m = {.cpu = .98, .system = .35};
  Shares s = split_cpu(m, .33, .18);
  assert(fabs(s.unknown - .12) < 1e-6 && s.jobs == .33 && s.system == .35 && s.other == .18);
  s = split_cpu(m, .95, .30);
  assert(s.unknown == 0 && fabs(s.jobs + s.other + s.system - .98) < 1e-6);
  assert(fabs(s.jobs / s.other - .95 / .30) < 1e-6);
  s = split_cpu(m, 0, 0);
  assert(s.jobs == 0 && s.other == 0 && fabs(s.unknown - .63) < 1e-6);
  puts("PASS Git admission modes, detached tests and bounded user/system CPU attribution");
}

static void test_automation(void) {
  Automation a = {0};
  automation_option(&a, "--remote-debugging-port=9222");
  assert(!automated_root(a, false));
  automation_option(&a, "--headless=new");
  assert(automated_root(a, false) && !automated_root(a, true));
  automation_option(&a, "--remote-debugging-pipe");
  assert(automated_root(a, true));
  automation_option(&a, "--type=gpu-process");
  assert(!automated_root(a, true) && !automated_root(a, false));
  a = (Automation){0};
  automation_option(&a, "-headless");
  automation_option(&a, "-juggler-pipe");
  assert(automated_root(a, true));
  automation_option(&a, "-contentproc");
  assert(!automated_root(a, false));
  a = (Automation){0};
  automation_option(&a, "--");
  automation_option(&a, "--headless");
  automation_option(&a, "--remote-debugging-pipe");
  assert(!automated_root(a, false));
  puts("PASS detached automation requires headless and a control pipe, excluding browser helpers");
}
static void test_warning_spacing(void) {
  ramMiB = 49152;
  cores = 15;
  cfg = defaults(cores, ramMiB);
  Meter m = {.pressure = 2, .budget = 33178, .cache = 13120, .cpu = .24, .load = 7.9,
             .swap = .1, .lag = 3.3, .uncompressed = 40000, .compressed = 20000};
  Job j = {.held = true, .mem = 56, .estimateMem = 573, .position = 1};
  now = 100;
  observeUntil = spareSample = warningSince = parentCredit = 0;
  account_cold(m, 28000);
  for (int i = 0; i <= 6; i++) {
    now += .25;
    lastAdmission = now - .5;
    track_headroom(m, 34, false);
    assert(capacity(m, 41400, 517, 1, 1, false, &j) == (i == 6 ? READY : PACE));
    assert(j.spacing == (i == 6 ? .4 : 4));
  }
  assert(capacity(m, 48000, 517, 1, 1, false, &j) == MEMORY);
  assert(capacity(m, 46000, 517, 1, 1, false, &j) == PACE);
  lastAdmission = now;
  assert(capacity(m, 41400, 517, 1, 1, false, &j) == PACE);
  lastAdmission = now - .5;
  for (int i = 0; i < 17; i++) {
    Meter v = m;
    Job worker = j;
    warningSince = now - 2;
    spareSample = now - .25;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.swap = cfg.lowSwap / 10; break;
    case 2: v.lag = cfg.goodLag; break;
    case 3: v.power.thermal = SERIOUS; break;
    case 4: v.power.lidSleep = true; break;
    case 5: v.cpu = .72; break;
    case 6: v.cache = cfg.cache + 100; break;
    case 7: v.level = .1; break;
    case 8: v.load = cfg.lowLoad; break;
    case 9: worker.estimateMem = ramMiB / 16; break;
    case 10: worker.launch = true; break;
    case 11: worker.pending = true; break;
    case 12: spareSample = now - 2; break;
    case 13: worker.held = false; break;
    case 14: worker.probe = true; break;
    }
    track_headroom(v, i == 15 ? 1 : 34, i == 16);
    assert(capacity(v, 41400, reserve(&worker) - worker.mem, 1, 1, false, &worker) != READY);
  }
  puts("PASS warning pressure allows paced small starts with sustained budget and cache headroom");
}

static void test_dependency_progress(void) {
  ramMiB = 49152;
  cores = 15;
  cfg = defaults(cores, ramMiB);
  Meter m = {.ram = ramMiB, .pressure = 2, .cpu = .16, .lag = 3.1, .load = 6,
             .cache = 7500, .budget = 33900, .usedSwap = 25500, .swap = .7,
             .uncompressed = 40000, .compressed = 21000};
  now = 600;
  Job parent = {.pid = 8, .birth = 1, .guarded = true, .material = true, .active = true,
                .mem = 4400, .cold = 4300, .waitingChild = true, .last = now};
  Job child = {.pid = 98, .ppid = 8, .birth = 2, .held = true, .mem = 150, .peakMem = 150,
               .eligible = true, .material = true, .queued = now - 420, .last = now};
  parentCredit = 0;
  assert(dependency_fits(&child, &parent, m, 42700, 43000, 19000));
  Meter fair = m;
  fair.power.thermal = FAIR;
  fair.cache = cfg.cache + ramMiB / 64;
  assert(dependency_fits(&child, &parent, fair, 42700, 43000, 19000));
  fair.cache--;
  assert(!dependency_fits(&child, &parent, fair, 42700, 43000, 19000));
  parentCredit = 1000;
  account_cold(m, 40000);
  assert(coldCredit == 20000 && dependency_savings(m, 10000) == 5750);
  fair = m;
  fair.usedSwap = 1000;
  assert(!dependency_fits(&child, &parent, fair, 33900, 43000, 19000));
  parentCredit = 0;
  for (int i = 0; i < 21; i++) {
    Meter v = m;
    Job p = parent, j = child;
    switch (i) {
    case 0: v.manual = true; break;
    case 1: v.pressure = 4; break;
    case 2: v.power.thermal = SERIOUS; break;
    case 3: v.power.lidSleep = true; break;
    case 4: v.swap = cfg.lowSwap / 10; break;
    case 5: v.cache = cfg.cache / 2; break;
    case 6: v.lag = cfg.goodLag; break;
    case 7: v.cpu = .65; break;
    case 8: v.load = cfg.lowLoad; break;
    case 9: v.usedSwap = 200; break;
    case 10: p.waitingChild = false; break;
    case 11: p.cold = 0; break;
    case 12: p.birth = j.birth; break;
    case 13: p.pid++; break;
    case 14: j.last--; break;
    case 15: j.pending = true; break;
    case 16: j.sessionLeader = true; break;
    case 17: j.estimateMem = 5000; break;
    case 18: j.guarded = true; break;
    case 19: j.launch = true; break;
    case 20: v.level = 1; v.cause = COOLING; break;
    }
    assert(!dependency_fits(&j, &p, v, 42700, 43000, 19000));
  }
  assert(!dependency_fits(&child, &parent, m, 42700, 25000, 19000));
  Meter tight = m;
  tight.cache = 5100;
  setlevel(&tight);
  assert(tight.cause == CACHE && tight.level > 0);
  Job warm = child;
  warm.peakMem = warm.mem = 4000;
  warm.resident = 3300;
  assert(dependency_fits(&warm, &parent, tight, 49000, 43000, 19000));
  warm.resident = 0;
  assert(!dependency_fits(&warm, &parent, tight, 49000, 43000, 19000));
  puts("PASS dependency recovery accounts for warm pages, holds every protection and avoids double credit");

  // Exercise real scheduling with extinct synthetic lifetimes, never signal a live worker.
  int cwd = open(".", O_RDONLY);
  char dir[] = "/tmp/devq-sandbox-chain-XXXXXX";
  assert(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
  lastAdmission = now - 20;
  unsigned long before = probes;
  for (int i = 0; i < 9; i++) {
    jobs[i] = parent;
    jobs[i].pid = 100 + i;
    jobs[i].priority = true;
  }
  jobs[9] = (Job){.guarded = true, .priority = true, .active = true, .material = true,
                  .mem = 21000};
  for (int i = 10; i <= 12; i++) {
    jobs[i] = child;
    jobs[i].pid = getpid();
    jobs[i].ticket = i - 9;
    jobs[i].priority = true;
    jobs[i].ppid = i == 10 ? 1 : 100 + i - 11;
    jobs[i].predictionRevision = learnedRuns;
  }
  jobs[10].estimateMem = 4854;
  nj = 13;
  for (int step = 0; step <= 21; step++) {
    now = 600 + .2 * step;
    for (int k = 0; k < nj; k++) jobs[k].last = now;
    schedule(m);
    if (step < 20) assert(nWaiting == 3);
  }
  assert(nWaiting == 2 && jobs[10].held && jobs[11].probe && jobs[11].active && jobs[12].held);
  assert(probes == before + 1 && line[0] == jobs + 10);
  for (int step = 0; step < 50; step++) {
    now += .2;
    for (int k = 0; k < nj; k++) jobs[k].last = now;
    schedule(m);
    assert(nWaiting == 2 && jobs[12].held);
  }
  jobs[11] = jobs[12];
  jobs[12].ppid = 100;
  jobs[12].ticket = 4;
  for (int step = 0; step < 23; step++) {
    now += .2;
    for (int k = 0; k < nj; k++) jobs[k].last = now;
    schedule(m);
  }
  assert(probes == before + 2 && jobs[11].held && jobs[12].active && jobs[12].probe);
  assert(jobs[10].held && line[0] == jobs + 10 && line[1] == jobs + 11);
  assert(unlink("held") == 0 && fchdir(cwd) == 0 && rmdir(dir) == 0);
  close(cwd);
  nj = nWaiting = 0;
  puts("PASS stalled queue drains a single parent chain, keeps the original head and serializes starts");
}

static void test_browser_forecast(void) {
  /* Replay of the busy Mac: one idle 79 MiB helper, one mature 10 GiB
     browser and two that had just started. Their plain mean was 2.7 GiB. */
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 5000;
  nPatterns = 0;
  double sizes[] = {337, 293, 10077, 79};
  nBrowsers = 4;
  for (int i = 0; i < 4; i++)
    browsers[i] = (BrowserTree){.pid = 100 + i, .birth = i + 1, .key = i == 2 ? 7 : 0,
                                .mem = sizes[i], .peakMem = sizes[i], .started = now - 10};
  assert(browser_forecast(0) > 9000 && browser_forecast(99) > 9000);
  assert(browser_forecast(7) == 10077);
  browsers[2].peakMem = 40000;
  assert(browser_forecast(7) == ramMiB / 4);
  nBrowsers = 0;
  assert(browser_forecast(0) == ramMiB / 64);
  BrowserTree t = {.key = 7, .mem = 300, .peakMem = 9800, .expect = 9000, .started = now - 60};
  assert(browser_charge(&t) == 9000);
  t.mem = 9800;
  assert(browser_charge(&t) == 9800);
  t.mem = 300;
  t.started = now - BROWSER_RAMP - 60;
  assert(browser_charge(&t) > 3000 && browser_charge(&t) < 3500);
  finish_browser(&t);
  assert(pattern(7)->mem == 9800 && browser_forecast(7) == 9800);
  BrowserTree failed = {.key = 7, .peakMem = 40, .started = now - 3};
  finish_browser(&failed);
  assert(pattern(7)->mem == 9800 && pattern(7)->runs == 1);
  failed.key = 0;
  finish_browser(&failed);
  assert(nPatterns == 1);
  char *a[] = {"node", "--max-old-space-size=6000", "/x/one/film.mjs", "report1.json"};
  char *b[] = {"node", "/y/two/film.mjs", "report2.json"};
  char *c[] = {"node", "/y/two/cook.mjs"};
  char *inlined[] = {"zsh", "-c", "private command"};
  assert(launcher_shape("node", 4, a) && launcher_shape("node", 4, a) == launcher_shape("node", 3, b));
  assert(launcher_shape("node", 2, c) != launcher_shape("node", 3, b));
  assert(!launcher_shape("zsh", 3, inlined) && !launcher_shape("node", 1, a));
  puts("PASS browser forecasts follow launcher history and ignore small idle or starting trees");

  /* A grant is charged until its browser appears, then moves to that tree. */
  struct proc_bsdinfo self;
  assert(info(getpid(), &self));
  Job request = {.launch = true, .ppid = getpid(), .key = 7, .estimateMem = 9800};
  grant_browser(&request);
  expire_grants();
  assert(nGrants == 1 && grants[0].mem == 9800);
  uint64_t wall = clock_gettime_nsec_np(CLOCK_REALTIME) / 1000;
  BrowserTree stranger = {.pid = 200, .parent = 1, .birth = wall};
  track_browser(&stranger, 0);
  assert(nGrants == 1 && !stranger.expect);
  BrowserTree opened = {.pid = 201, .parent = getpid(), .birth = wall, .mem = 120};
  track_browser(&opened, 0);
  assert(!nGrants && opened.key == 7 && opened.expect == 9800 && browser_charge(&opened) == 9800);
  priorBrowsers[0] = opened;
  BrowserTree next = {.pid = 201, .parent = 1, .birth = wall, .mem = 4000};
  now += 5;
  track_browser(&next, 1);
  assert(next.key == 7 && next.expect == 9800 && next.started == opened.started);
  grant_browser(&request);
  now += BROWSER_START;
  expire_grants();
  assert(!nGrants);
  grant_browser(&request);
  grants[0].birth++;
  expire_grants();
  assert(!nGrants);
  nPatterns = 0;
  puts("PASS browser reservations survive startup, reparenting and growth, then expire safely");
}

static void test_bypass(void) {
  /* Replay five minutes with three releases: saturated CPU, 14 GB of free
     cache and a charge 3 GB above budget held every small job in place. */
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 9000;
  lastAdmission = now - 60;
  Meter m = {.ram = ramMiB, .cpu = 1, .cache = 14000, .lag = 2.9, .swap = 2, .load = 37,
             .usedSwap = 13900, .budget = 33900, .pressure = 1};
  Job head = {.delay = MEMORY, .held = true, .mem = 849, .peakMem = 849};
  assert(!bypass_window(&head, m, false));
  now += 3.9;
  assert(!bypass_window(&head, m, false));
  now += .2;
  assert(bypass_window(&head, m, false) && can_bypass(&head, m, 0, 0));
  assert(!stalled(&head, m));
  Job tiny = {.held = true, .learned = true, .mem = 2, .estimateMem = 3};
  assert(bypass_cost(&tiny) == 3);
  tiny.learned = false;
  assert(bypass_cost(&tiny) == ramMiB / 64);
  assert(can_bypass(&tiny, m, 0, 2) && !can_bypass(&tiny, m, 0, 3));
  assert(!can_bypass(&tiny, m, ramMiB / 16, 1));
  Job big = {.held = true, .learned = true, .mem = 9, .estimateMem = 2486};
  assert(!can_bypass(&big, m, 0, 0));
  Job browser = {.launch = true, .estimateMem = 400}, git = {.launch = true, .gitLaunch = true};
  assert(!can_bypass(&browser, m, 0, 0) && can_bypass(&git, m, 0, 0));
  for (int i = 0; i < 11; i++) {
    Meter v = m;
    Job j = head;
    switch (i) {
    case 9: v.pressure = 2; break;
    case 10: v.cpu = .6; break;
    case 0: v.pressure = 4; break;
    case 1: v.power.thermal = SERIOUS; break;
    case 2: v.power.lidSleep = true; break;
    case 3: v.lag = cfg.goodLag; break;
    case 4: v.swap = cfg.lowSwap; break;
    case 5: v.level = 1; break;
    case 6: j.delay = PACE; break;
    case 7: v.pace = 100; break;
    case 8: v.cache = cfg.cache + ramMiB / 32; break;
    }
    assert(!(bypass_window(&j, v, false) && can_bypass(&j, v, 0, 0)));
  }
  /* Drive the real scheduler with a browser at the front. No live process is
     signaled: each identity below has expired. */
  int cwd = open(".", O_RDONLY), fd[2];
  char dir[] = "/tmp/devq-sandbox-bypass-XXXXXX";
  assert(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
  struct proc_bsdinfo b;
  assert(info(getpid(), &b) && !socketpair(AF_UNIX, SOCK_STREAM, 0, fd));
  assert(!fcntl(fd[0], F_SETFL, O_NONBLOCK) && !fcntl(fd[1], F_SETFL, O_NONBLOCK));
  nBrowsers = 0;
  nPatterns = 0;
  browserMem = browserReserve = browserCPU = browserCold = 0;
  learn(7, 9800, 1, 100);
  launches[0] = (Job){.pid = getpid(), .birth = birthof(&b), .launch = true, .key = 7,
                      .stream = fd[0], .queued = now, .ticket = 1};
  nLaunches = 1;
  jobs[0] = (Job){.guarded = true, .priority = true, .material = true, .active = true,
                  .mem = 30000, .last = now};
  for (int i = 1; i <= 6; i++)
    jobs[i] = (Job){.pid = getpid(), .held = true, .eligible = true, .material = true,
                    .priority = true, .learned = true, .mem = 10, .estimateMem = 300,
                    .queued = now, .ticket = i + 1};
  nj = 7;
  nextTicket = 7;
  lastAdmission = now;
  for (int i = 0; i < 100; i++) {
    now += .2;
    for (int k = 1; k <= 6; k++) jobs[k].predictionRevision = learnedRuns;
    schedule(m);
  }
  assert(jobs[1].backfilled && jobs[2].backfilled && jobs[3].backfilled);
  assert(jobs[4].held && jobs[5].held && jobs[6].held);
  assert(line[0] == launches && launches[0].estimateMem == 9800 && launches[0].delay == MEMORY);
  // Letting the lanes finish now makes room. Start nothing else before the head.
  jobs[0].mem = m.budget - 9800 - 50;
  jobs[1].active = jobs[1].backfilled = false;
  jobs[1].material = false;
  now += 10;
  schedule(m);
  assert(jobs[4].held && nLaunches == 1 && launches[0].delay == MEMORY);
  jobs[2] = jobs[3] = jobs[1];
  for (int k = 1; k <= 3; k++) jobs[k].mem = 0;
  jobs[0].mem -= 500;
  now += 2;
  schedule(m);
  unsigned char message = MEMORY;
  while (read(fd[1], &message, 1) == 1) {}
  assert(message == READY && jobs[4].held);
  close(fd[1]);
  assert((unlink("held") == 0 || errno == ENOENT) && fchdir(cwd) == 0 && rmdir(dir) == 0);
  close(cwd);
  nj = nLaunches = nWaiting = nPatterns = nGrants = 0;
  puts("PASS small jobs pass a blocked browser on a saturated Mac without taking its place");
}

static bool heavy(const char *text) {
  char copy[512], *av[48];
  int n = 0;
  strlcpy(copy, text, sizeof(copy));
  for (char *p = strtok(copy, "\t"); p; p = strtok(NULL, "\t")) av[n++] = p;
  return heavy_command(n, av, 0);
}
static void test_commands(void) {
  const char *const yes[] = {
      "bun\ttest\t--timeout=60000\t./src/store", "/opt/bin/bun\trun\tcheck:types", "npm\ttest",
      "npm\t-w\tweb\trun\tbuild", "pnpm\t--filter\tweb\ttest", "yarn\tlint", "npx\t--yes\tvitest\trun",
      "pnpm\texec\ttsc\t-b", "cargo\t+nightly\ttest", "cargo\tclippy", "go\tbuild\t./...",
      "make\t-j8", "node\t--test", "node\tscripts/build.mjs", "python3\t-m\tpytest\t-q",
      "timeout\t600\tcargo\ttest", "env\tCI=1\tbun\ttest", "CI=1\tnpm\ttest", "xcodebuild\t-scheme\tA",
      "bash\t-lc\tcd app && FOO='a b' bun test ./src", "sh\tscripts/run-tests.sh", "uv\trun\tpytest",
      "sh\t-c\techo hi; (cargo build)", "sh\t-e\tcheck.sh", "cmake\t--build\tout", "turbo\trun\tbuild"};
  const char *const no[] = {
      "bun\ttest\t--watch", "bun\trun\tdev", "npm\tinstall", "npm\trun\tstart", "cargo\t--version",
      "vitest\t--ui", "node\tserver.js", "node\t-e\ttest", "python3\t/tmp/par.py", "git\tfetch",
      "sleep\t5", "./heron\tgate", "bash\t-c\techo done", "rg\ttest", "env", "sh", "cargo\trun",
      "bash\t-c\tls | cat", "cp\ttest\tbuild", "make\t--help", "timeout\t5", "CI=1"};
  for (size_t i = 0; i < COUNT(yes); i++)
    if (!heavy(yes[i])) { fprintf(stderr, "Missed: %s\n", yes[i]); abort(); }
  for (size_t i = 0; i < COUNT(no); i++)
    if (heavy(no[i])) { fprintf(stderr, "Unexpected: %s\n", no[i]); abort(); }
  char junk[9000];
  memset(junk, 'a', sizeof(junk));
  junk[sizeof(junk) - 1] = 0;
  char *big[] = {"sh", "-c", junk};
  assert(!heavy_command(3, big, 0));
  for (int i = 0; i < 4000; i += 2) junk[i] = " ;"[i % 4 == 0];
  junk[4000] = 0;
  assert(!heavy_command(3, big, 0));
  puts("PASS tests and builds are recognized before they start, sessions and other commands are not");
}
static void test_shown_reason(void) {
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 4000;
  lastAdmission = now - 100;
  coldTotal = coldCredit = parentCredit = 0;
  /* The queue head seen at load 60 with an 8 GiB job. */
  Meter m = {.load = 60, .cpu = 1, .pressure = 1, .ram = ramMiB, .wired = 5000, .cache = 13000, .lag = 3};
  setlevel(&m);
  assert(m.level > 0 && m.level < 1 && m.cause == LOAD);
  Job j = {.held = true, .estimateMem = 8000};
  j.delay = capacity(m, 16000, 8000, 1, 1, false, &j);
  assert(j.delay == MEMORY && shown_delay(&j) == LOAD);
  j.delay = capacity(m, 36000, 8000, 1, 1, false, &j);
  assert(j.delay == MEMORY && shown_delay(&j) == MEMORY);
  m.load = 10;
  setlevel(&m);
  j.delay = capacity(m, 36000, 8000, 1, 1, false, &j);
  assert(j.delay == MEMORY && shown_delay(&j) == MEMORY);
  j.delay = FIFO;
  assert(shown_delay(&j) == FIFO);
  puts("PASS a budget shrunk by load is reported as load, a real memory limit as memory");
}
static void test_command_grants(void) {
  struct proc_bsdinfo b;
  assert(info(getpid(), &b));
  now = 5000;
  nCommandGrants = nj = 0;
  Job request = {.pid = getpid(), .birth = birthof(&b), .launch = true, .runLaunch = true,
                 .key = 77, .estimateMem = 900, .estimateCPU = 2};
  grant_command(&request, true, false);
  assert(command_reserve() == 900);
  Job stranger = {.pid = 1, .ppid = 1}, worker = {.ppid = getpid(), .estimateMem = 300, .mem = 50, .material = true};
  claim_command(&stranger);
  assert(!stranger.granted && nCommandGrants == 1);
  claim_command(&worker);
  assert(worker.granted && worker.active && worker.managed && worker.backfilled);
  assert(worker.estimateMem == 900 && worker.commandKey == 77 && !nCommandGrants);
  /* A helper or a socket must not cancel the reservation. */
  worker.guarded = worker.priorityOnly = worker.wasParent = true;
  assert(reserve(&worker) == 900 && !strcmp(label(&worker), "running"));
  Job second = {.ppid = getpid()};
  claim_command(&second);
  assert(!second.granted);
  /* The next run asks for what this one used. */
  nPatterns = 0;
  worker.key = 5;
  worker.learnable = true;
  worker.started = now - 20;
  worker.last = now;
  worker.peakMem = 1200;
  worker.peakCPU = 3;
  finish(&worker);
  assert(pattern(77) && pattern(77)->mem == 1200 && pattern(5));
  grant_command(&request, false, false);
  now += COMMAND_START - 1;
  expire_command_grants();
  assert(nCommandGrants == 1);
  now += 2;
  expire_command_grants();
  assert(!nCommandGrants);
  grant_command(&request, false, false);
  commandGrants[0].birth++;
  expire_command_grants();
  assert(!nCommandGrants);
  /* A nested wrapper takes over the unused admission. */
  grant_command(&request, false, false);
  Job inner = {.pid = getpid(), .birth = birthof(&b), .ppid = getpid()};
  assert(nested_command(&inner) && nCommandGrants == 1);
  nCommandGrants = 0;
  assert(!nested_command(&inner));
  jobs[0] = (Job){.pid = getppid(), .testRunner = true, .active = true};
  nj = 1;
  inner.ppid = getpid();
  assert(nested_command(&inner));
  jobs[0].held = true;
  assert(!nested_command(&inner));
  nj = nPatterns = 0;
  puts("PASS one admission covers a command's first heavy worker, survives helpers and expires");
}

static void test_expedite(void) {
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 9000;
  Job old = {.ticket = 1}, late = {.ticket = 9, .expedited = true}, last = {.ticket = 10, .expedited = true};
  Job *order[] = {&old, &last, &late};
  qsort(order, 3, sizeof(*order), by_ticket);
  assert(order[0] == &late && order[1] == &last && order[2] == &old);
  /* Overloaded, with no budget left. */
  Meter m = {.load = 66, .cpu = 1, .pressure = 2, .ram = ramMiB, .cache = 6000, .level = 1, .cause = LOAD};
  Job j = {.held = true, .expedited = true, .estimateMem = 500, .mem = 40};
  assert(can_expedite(&j, m, 0) && expedite_cost(&j) == ramMiB / 64);
  assert(!can_expedite(&old, m, 0));
  assert(can_expedite(&j, m, ramMiB / 8 - ramMiB / 64) && !can_expedite(&j, m, ramMiB / 8));
  for (int i = 0; i < 7; i++) {
    Meter v = m;
    Job k = j;
    switch (i) {
    case 0: v.pressure = 4; break;
    case 1: v.power.thermal = SERIOUS; break;
    case 2: v.power.lidSleep = true; break;
    case 3: v.cause = COOLING; break;
    case 4: k.pending = true; break;
    case 5: k.estimateMem = ramMiB / 4; break;
    case 6: k.launch = true; break;
    }
    assert(!can_expedite(&k, v, 0));
  }
  j.launch = j.runLaunch = true;
  assert(can_expedite(&j, m, 0) && !expedited_wrapper(getpid()));
  puts("PASS expedited work leads the queue, passes load and budget, and keeps the hard limits");
}

static void test_blocked_capacity(void) {
  /* 16:46 on a 48 GiB Mac: a 12 GiB browser, room in the budget, too little free
     cache at fair heat. Nothing else started for more than two minutes. */
  cores = 15;
  ramMiB = 49152;
  cfg = defaults(cores, ramMiB);
  now = 20000;
  lastAdmission = now - 60;
  parentCredit = 0;
  Meter m = {.load = 28, .cpu = .5, .pressure = 1, .ram = ramMiB, .wired = 5600, .cache = 12348,
             .lag = 3, .power.thermal = FAIR, .compressed = 17000, .uncompressed = 35000};
  setlevel(&m);
  assert(m.level == 0);
  account_cold(m, 14800);
  Job head = {.launch = true, .position = 1, .key = 9, .estimateMem = 12288};
  double used = 19483 + coldCredit;
  head.delay = capacity(m, used, 12288, 1, 1, false, &head);
  assert(head.delay == MEMORY && used - coldCredit + 12288 < m.budget);
  double missing = cache_short(&head, m, used, 12288);
  assert(missing > 5000 && missing < 6500);
  assert(!bypass_window(&head, m, true));
  now += 5;
  assert(bypass_window(&head, m, true) && !bypass_window(&head, m, false));
  m.cache = 12288 + cfg.cache + 1;
  assert(!cache_short(&head, m, used, 12288) && capacity(m, used, 12288, 1, 1, false, &head) != MEMORY);
  m.cache = 12348;
  assert(!cache_short(&head, m, used + 20000, 12288)); // A real budget limit.
  m.power.thermal = NOMINAL;
  assert(!cache_short(&head, m, used, 12288));
  m.power.thermal = FAIR;

  /* A paused search that already grew holds 3.6 GiB of the budget. */
  Job big = {.held = true, .mem = 3608, .resident = 5, .queued = now - 60};
  assert(can_reclaim(&big, m, 0) && !can_reclaim(&big, m, 1));
  for (int i = 0; i < 9; i++) {
    Meter v = m;
    Job j = big;
    switch (i) {
    case 0: v.pressure = 2; break;
    case 1: v.power.thermal = SERIOUS; break;
    case 2: v.power.lidSleep = true; break;
    case 3: v.level = .1; break;
    case 4: v.cache = cfg.cache + 3000; break;
    case 5: j.mem = 700; break;
    case 6: j.estimateMem = 9000; break;
    case 7: j.launch = true; break;
    case 8: v.swap = cfg.lowSwap; break;
    }
    assert(!can_reclaim(&j, v, 0));
  }
  account_cold(m, 0);
  puts("PASS a cache limit on the first job lets small work pass, one large paused job finishes at a time");
}
static void test_places(void) {
  struct proc_bsdinfo b;
  assert(info(getpid(), &b));
  int cwd = open(".", O_RDONLY);
  char dir[] = "/tmp/devq-sandbox-places-XXXXXX";
  assert(cwd >= 0 && mkdtemp(dir) && chdir(dir) == 0);
  FILE *f = fopen("waiting", "w");
  double when = mono();
  fprintf(f, "v1 99 1 %.6f 2\n77 5 %.6f 1 9\n%d %llu %.6f 2 9\nbrowser 2\n", when, when - 50,
          getpid(), birthof(&b), when - 40);
  fclose(f);
  load_places();
  Job j = {.pid = getpid(), .birth = birthof(&b)}, other = {.pid = getpid(), .birth = 4};
  restore_place(&j);
  restore_place(&other);
  assert(nPlaces == 2 && nextTicket == 2 && j.ticket == 2 && fabs(j.queued - when + 40) < .01);
  assert(!other.ticket);
  f = fopen("waiting", "w");
  fputs("v1 99 1 garbage", f);
  fclose(f);
  load_places();
  assert(!nPlaces && unlink("waiting") == 0 && fchdir(cwd) == 0 && rmdir(dir) == 0);
  close(cwd);

  /* Later workers of an admitted command share its ticket. */
  nCommandGrants = nCommands = 0;
  Job wrapper = {.pid = getpid(), .birth = birthof(&b), .ticket = 3, .estimateMem = 100};
  grant_command(&wrapper, false, false);
  assert(command_ticket(getpid()) == 3 && command_ticket(1) == 0);
  Job first = {.ticket = 3, .birth = 1}, second = {.ticket = 3, .birth = 2}, newer = {.ticket = 4};
  Job *order[] = {&newer, &second, &first};
  qsort(order, 3, sizeof(*order), by_ticket);
  assert(order[0] == &first && order[1] == &second && order[2] == &newer);
  commands[0].birth++;
  expire_commands();
  assert(!nCommands && !command_ticket(getpid()));
  nCommandGrants = 0;
  puts("PASS restored queue places, one place per command and expiry");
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
  char *task[] = {"bun", "run", "preview", "--token", "one"};
  uint64_t preview = signature("bun", 5, task);
  task[4] = "two";
  assert(preview && signature("bun", 5, task) == preview);
  task[2] = "build";
  uint64_t buildKey = signature("bun", 5, task);
  assert(buildKey && buildKey != preview);
  task[2] = "lint";
  assert(signature("bun", 5, task) != buildKey);
  task[2] = "--silent";
  task[3] = "private-one";
  uint64_t opaque = signature("bun", 4, task);
  task[3] = "private-two";
  assert(opaque && signature("bun", 4, task) != opaque);
  char *prefixed[] = {"bun", "--bun", "run", "preview"};
  uint64_t before = signature("bun", 4, prefixed);
  prefixed[3] = "build";
  assert(before && signature("bun", 4, prefixed) != before);
  task[2] = "--token";
  assert(!signature("bun", 4, task) && !local_key(getpid(), 0));
  puts("PASS private task keys separate run selectors and ignore credential values");
  int cwd = open(".", O_RDONLY);
  uint64_t here = local_key(getpid(), signature("x", 4, one));
  assert(cwd >= 0 && here && here == local_key(getpid(), signature("x", 4, two)));
  assert(chdir("/tmp") == 0);
  uint64_t elsewhere = local_key(getpid(), signature("x", 4, one));
  assert(elsewhere && elsewhere != here && fchdir(cwd) == 0);
  close(cwd);
  assert(local_key(getpid(), signature("x", 4, one)) == here);
  puts("PASS same command in separate working directories gets independent forecasts");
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
  test_automation();
  test_coverage();
  test_protection();
  test_exit_after_snapshot();
  test_compression();
  test_paused_memory();
  test_recovery();
  test_backfill();
  test_stalled_queue();
  test_headroom();
  test_warning_spacing();
  test_dependency_progress();
  test_browser_forecast();
  test_bypass();
  test_commands();
  test_shown_reason();
  test_command_grants();
  test_expedite();
  test_blocked_capacity();
  test_places();
  puts("PASS observed ranges, session exclusions, private signatures, spike response, outlier "
       "decay, incomplete runs");
}
