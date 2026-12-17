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
static double browserMem, browserCPU;
static unsigned short treeOf[COUNT(pidmap)];

typedef struct {
  uint64_t start;
  double last, seconds, cpu;
} UsageSample;
static UsageSample usage[COUNT(pidmap)];

/* Per-process deltas keep the work of a departing helper from cancelling
   the CPU time of its siblings, and prevent PID reuse from creating spikes. */
static bool measure_process(pid_t pid, double *cpu, double *mem) {
  struct rusage_info_v2 r = {0};
  if ((unsigned)pid >= COUNT(usage) ||
      proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) || !r.ri_proc_start_abstime)
    return false;
  UsageSample *s = usage + pid;
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  double dt = now - s->last;
  if (s->start != r.ri_proc_start_abstime || dt <= 0 || dt > 7 || seconds < s->seconds)
    s->cpu = 0;
  else
    s->cpu += (1 - exp(-dt / .65)) * (fmin(cores, (seconds - s->seconds) / dt) - s->cpu);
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
  browserMem = browserCPU = 0;
  memset(treeOf, 0, sizeof(treeOf));
  for (unsigned i = 0; i < count && nBrowsers < MAXJ; i++) {
    struct kinfo_proc *p = procs + i;
    pid_t pid = p->kp_proc.p_pid, parent = p->kp_eproc.e_ppid;
    if (pid <= 1 || (unsigned)pid >= COUNT(treeOf) || parent <= 1 ||
        p->kp_proc.p_stat == SZOMB || (p->kp_proc.p_flag & (P_TRACED | P_CONTROLT)) ||
        protected_name(p->kp_proc.p_comm) || scope(pid) != BATCH)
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
    double cpu, mem;
    if (!measure_process(pid, &cpu, &mem))
      continue;
    BrowserTree *tree = browsers + treeOf[pid] - 1;
    tree->members++;
    tree->cpu += cpu;
    tree->mem += mem;
    browserCPU += cpu;
    browserMem += mem;
  }
}
