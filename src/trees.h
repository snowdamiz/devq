/* Separate observation from control. Helpers under an automated browser
   contribute actual CPU and memory, never independent admission candidates. */
typedef struct {
  pid_t pid, parent;
  unsigned members;
  double mem, cpu;
  char name[96];
  uint64_t birth, key;
  double started, peakMem, peakCPU, expect;
} BrowserTree;
static BrowserTree browsers[MAXJ], priorBrowsers[MAXJ];
static int nBrowsers;
static double browserMem, browserCPU, browserCold;
/* Memory promised to browsers that are still starting or growing. */
static double browserReserve;

/* A browser takes a minute or more to reach its full size on a busy Mac.
   Hold its forecast through that ramp, then let actual use take over. */
#define BROWSER_RAMP 120.
#define BROWSER_START 30.
static double browser_charge(const BrowserTree *t) {
  double age = now - t->started;
  return fmax(t->mem, age < BROWSER_RAMP ? t->expect
                                         : t->expect * exp(-(age - BROWSER_RAMP) / 60));
}
/* Use this launcher's own history, including a run in progress. For an
   unfamiliar one weight current browsers by size, so idle or newly started
   helpers cannot hide a large one. A quarter of RAM bounds the forecast so
   a small Mac can still admit a browser that once grew beyond its budget. */
static double browser_forecast(uint64_t key) {
  const Pattern *r = pattern(key);
  double mem = r ? r->mem : 0, total = 0, weighted = 0;
  for (int i = 0; i < nBrowsers; i++) {
    double charge = browser_charge(browsers + i);
    if (key && browsers[i].key == key)
      mem = fmax(mem, browsers[i].peakMem);
    total += charge;
    weighted += charge * charge;
  }
  if (mem <= 0)
    mem = fmax(ramMiB / 64, total > 0 ? weighted / total : 0);
  return fmin(mem, ramMiB / 4);
}
/* An admitted launcher has not created its browser yet. Keep the promise
   until the browser appears, the launcher exits, or the start times out. */
typedef struct {
  pid_t parent;
  uint64_t birth, key;
  double at, mem;
} Grant;
static Grant grants[256];
static int nGrants;
static void grant_browser(const Job *j) {
  struct proc_bsdinfo b;
  if (nGrants < (int)COUNT(grants) && info(j->ppid, &b))
    grants[nGrants++] = (Grant){j->ppid, birthof(&b), j->key, now, j->estimateMem};
}
static void expire_grants(void) {
  int keep = 0;
  for (int i = 0; i < nGrants; i++) {
    struct proc_bsdinfo b;
    if (now - grants[i].at < BROWSER_START && info(grants[i].parent, &b) &&
        birthof(&b) == grants[i].birth)
      grants[keep++] = grants[i];
  }
  nGrants = keep;
}
/* Carry a live tree across scans. A new one takes over its launcher's
   oldest grant, or that launcher's history when it never asked. */
static void track_browser(BrowserTree *t, int prior) {
  for (int i = 0; i < prior; i++) {
    const BrowserTree *old = priorBrowsers + i;
    if (old->pid != t->pid || old->birth != t->birth)
      continue;
    t->key = old->key;
    t->started = old->started;
    t->peakMem = old->peakMem;
    t->peakCPU = old->peakCPU;
    t->expect = old->expect;
    return;
  }
  double age = (double)clock_gettime_nsec_np(CLOCK_REALTIME) / 1e9 - t->birth / 1e6;
  t->started = now - fmax(0, age);
  for (int i = 0; i < nGrants; i++) {
    if (grants[i].parent != t->parent || t->started < grants[i].at - 1)
      continue;
    t->key = grants[i].key;
    t->expect = grants[i].mem;
    memmove(grants + i, grants + i + 1, (size_t)(--nGrants - i) * sizeof(*grants));
    return;
  }
  t->key = launcher_key(t->parent);
  if (pattern(t->key))
    t->expect = browser_forecast(t->key);
}
/* A browser that failed at startup says nothing about a normal run. */
static void finish_browser(const BrowserTree *t) {
  double elapsed = now - t->started;
  if (dry || !t->key || t->peakMem <= 0)
    return;
  const Pattern *r = pattern(t->key);
  if (elapsed >= BROWSER_START || t->peakMem > (r ? r->mem : ramMiB / 64))
    learn(t->key, t->peakMem, t->peakCPU, fmin(86400, fmax(1, elapsed)));
}
static unsigned short treeOf[COUNT(pidmap)];

typedef struct {
  uint64_t start;
  double last, seconds, cpu, quietSince;
} UsageSample;
static UsageSample usage[COUNT(pidmap)];

/* A footprint can include pages that are compressed or swapped out. Only
   consider the nonresident portion after a full quiet measurement window.
   Activity, gaps, a new process or a missing resident reading reset it. */
static double cold_pages(double *since, double dt, double work, double footprint, double rss) {
  if (dt <= 0 || dt >= 2 || work < 0 || work >= .01 * dt || rss <= 0 || rss >= footprint) {
    *since = 0;
    return 0;
  }
  if (!*since)
    *since = now - dt;
  return now - *since >= 4 ? footprint - rss : 0;
}

/* Per-process deltas keep the work of a departing helper from cancelling
   the CPU time of its siblings, and prevent PID reuse from creating spikes. */
static bool measure_process(pid_t pid, struct rusage_info_v2 r, double *cpu, double *mem,
                            double *cold) {
  if ((unsigned)pid >= COUNT(usage) || !r.ri_proc_start_abstime)
    return false;
  UsageSample *s = usage + pid;
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  double dt = now - s->last;
  if (s->start != r.ri_proc_start_abstime || dt <= 0 || dt > 7 || seconds < s->seconds)
    s->cpu = 0;
  else
    s->cpu += (1 - exp(-dt / .65)) * (fmin(cores, (seconds - s->seconds) / dt) - s->cpu);
  if (cold)
    *cold = cold_pages(&s->quietSince, s->start == r.ri_proc_start_abstime ? dt : 0,
                       seconds - s->seconds, r.ri_phys_footprint / MIB, r.ri_resident_size / MIB);
  else
    s->quietSince = 0;
  s->seconds = seconds;
  s->start = r.ri_proc_start_abstime;
  s->last = now;
  *cpu = s->cpu;
  *mem = r.ri_phys_footprint / MIB;
  return true;
}

/* Count a verified automation tree once, even after its launcher exits.
   This path never changes priority and never sends process signals. */
static void collect_browsers(void) {
  int prior = nBrowsers;
  memcpy(priorBrowsers, browsers, (size_t)prior * sizeof(*browsers));
  expire_grants();
  nBrowsers = 0;
  browserReserve = 0;
  browserMem = browserCPU = browserCold = 0;
  memset(treeOf, 0, sizeof(treeOf));
  for (unsigned i = 0; i < count && nBrowsers < MAXJ; i++) {
    struct kinfo_proc *p = procs + i;
    pid_t pid = p->kp_proc.p_pid, parent = p->kp_eproc.e_ppid;
    if (pid <= 1 || (unsigned)pid >= COUNT(treeOf) || parent < 1 ||
        p->kp_proc.p_stat == SZOMB || (p->kp_proc.p_flag & (P_TRACED | P_CONTROLT)) ||
        protected_name(p->kp_proc.p_comm))
      continue;
    if (parent == 1 && !(p->kp_eproc.e_flag & EPROC_SLEADER))
      continue;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, path, sizeof(path)) <= 0 || system_path(path) ||
        HAS(path, ".app/Contents/Frameworks/") ||
        strpbrk(base(path), "\n\t\r\033"))
      continue;
#ifdef LAB
    if (!HAS(path, "/devq-sandbox-") || !in_lab(pid))
      continue;
#else
    if (HAS(path, "/devq-sandbox-"))
      continue;
#endif
    // An automated browser can detach from its launching terminal. Only
    // accept the direct verified agent parent for this accounting path.
    if (parent != 1 && scope(pid) != BATCH) {
      struct proc_bsdinfo launcher;
      bool wrapped, observe;
      if (!info(parent, &launcher) || (launcher.pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)) ||
          !agent_terminal(&launcher, &wrapped, &observe)) continue;
    }
    Job candidate = {.pid = pid, .ppid = parent};
    if (!identify(&candidate, path, true))
      continue;
    BrowserTree *tree = &browsers[nBrowsers++];
    *tree = (BrowserTree){.pid = pid, .parent = parent};
    strlcpy(tree->name, base(path), sizeof(tree->name));
    tree->birth = p->kp_proc.p_starttime.tv_sec * 1000000ULL + p->kp_proc.p_starttime.tv_usec;
    track_browser(tree, prior);
    treeOf[pid] = (unsigned short)nBrowsers;
  }
  for (int i = 0; i < prior; i++) {
    bool live = false;
    for (int k = 0; k < nBrowsers && !live; k++)
      live = browsers[k].pid == priorBrowsers[i].pid && browsers[k].birth == priorBrowsers[i].birth;
    if (!live)
      finish_browser(priorBrowsers + i);
  }
  for (int i = 0; i < nGrants; i++)
    browserReserve += grants[i].mem;
  if (!nBrowsers)
    return;
  /* Resolve against this scan only. A nested browser owns its own subtree.
     A detached or reparented helper loses its old association immediately. */
  for (unsigned i = 0; i < count; i++) {
    pid_t pid = procs[i].kp_proc.p_pid;
    if (pid <= 1 || (unsigned)pid >= COUNT(treeOf) || procs[i].kp_proc.p_stat == SZOMB)
      continue;
    pid_t parent = pid;
    for (int depth = 0; parent > 1 && depth < 96; depth++) {
      struct kinfo_proc *p = lookup(parent);
      if (!p)
        break;
      if (treeOf[parent]) {
        treeOf[pid] = treeOf[parent];
        break;
      }
      parent = p->kp_eproc.e_ppid;
    }
    if (!treeOf[pid])
      continue;
    double cpu, mem, cold;
    struct rusage_info_v2 r = {0};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) ||
        !measure_process(pid, r, &cpu, &mem, &cold))
      continue;
    browserCold += cold;
    BrowserTree *tree = browsers + treeOf[pid] - 1;
    tree->members++;
    tree->cpu += cpu;
    tree->mem += mem;
    browserCPU += cpu;
    browserMem += mem;
  }
  for (int i = 0; i < nBrowsers; i++) {
    BrowserTree *t = browsers + i;
    t->peakMem = fmax(t->peakMem, t->mem);
    t->peakCPU = fmax(t->peakCPU, t->cpu);
    browserReserve += browser_charge(t) - t->mem;
  }
}
