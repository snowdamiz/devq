/* Separate observation from control. Helpers under an automated browser
   contribute actual CPU and memory, never independent admission candidates. */
typedef struct {
  pid_t pid, parent;
  unsigned members;
  double mem, cpu;
  char name[96];
} BrowserTree;
static BrowserTree browsers[MAXJ];
static int nBrowsers;
static double browserMem, browserCPU, browserCold;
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

/* Allow any automated app bundle. Also recognize non-bundled browser
   engines, but require automation arguments for both kinds of launch. */
static bool browser_candidate(const char *name) {
  return strcasestr(name, "chrome") || strcasestr(name, "chromium") ||
         strcasestr(name, "firefox") || strcasestr(name, "brave") ||
         strcasestr(name, "edge") || strcasestr(name, "headless") ||
         strcasestr(name, "webkit");
}

static void collect_browsers(void) {
  nBrowsers = 0;
  browserMem = browserCPU = browserCold = 0;
  memset(treeOf, 0, sizeof(treeOf));
  for (unsigned i = 0; i < count && nBrowsers < MAXJ; i++) {
    struct kinfo_proc *p = procs + i;
    pid_t pid = p->kp_proc.p_pid, parent = p->kp_eproc.e_ppid;
    if (pid <= 1 || (unsigned)pid >= COUNT(treeOf) || parent <= 1 ||
        p->kp_proc.p_stat == SZOMB || (p->kp_proc.p_flag & (P_TRACED | P_CONTROLT)) ||
        protected_name(p->kp_proc.p_comm))
      continue;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (proc_pidpath(pid, path, sizeof(path)) <= 0 || system_path(path) ||
        HAS(path, ".app/Contents/Frameworks/") ||
        (!HAS(path, ".app/Contents/MacOS/") && !browser_candidate(base(path))) ||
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
    if (scope(pid) != BATCH) {
      struct proc_bsdinfo launcher;
      bool wrapped, observe;
      if (!info(parent, &launcher) || (launcher.pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)) ||
          !agent_terminal(&launcher, &wrapped, &observe)) continue;
    }
    Job candidate = {.pid = pid};
    if (!identify(&candidate, path, true))
      continue;
    BrowserTree *tree = &browsers[nBrowsers++];
    *tree = (BrowserTree){.pid = pid, .parent = parent};
    strlcpy(tree->name, base(path), sizeof(tree->name));
    treeOf[pid] = (unsigned short)nBrowsers;
  }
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
}
