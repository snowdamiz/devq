static const char *label(Job *j) {
  if (j->held)
    return "waiting";
  if (j->observing)
    return "observing";
  if (!j->material)
    return "light";
  if (j->guarded)
    return "accounted";
  if (j->priorityOnly)
    return "priority";
  return "running";
}
/* Split process user time from kernel time. The scheduler still uses full
   process CPU (including system calls) for cost and admission. */
typedef struct {
  double jobs, other, system, unknown;
} Shares;

static Shares split_cpu(Meter m, double jobs, double other) {
  double system = fmin(m.cpu, fmax(0, m.system));
  double user = m.cpu - system;
  double scale = jobs + other > user ? user / (jobs + other) : 1;
  return (Shares){jobs * scale, other * scale, system, fmax(0, user - jobs - other)};
}

typedef struct {
  pid_t pid;
  double cpu, mem;
} Other;

typedef struct {
  uint64_t birth, user, stamp;
} DisplaySample;
static DisplaySample displayed[COUNT(pidmap)];

/* Local resource accounting can include unclassified work. It only appears
   as a job after a Jev decision or actual DevQ admission in Apply mode. */
static bool display_job(const Job *j) {
  if (j->roleExcluded) return false;
  if (!jevApply || j->managed || j->held) return true;
  JevRole role = role_for(observed_key(j));
  return role.score >= 700 && (worker_role(role) || role.kind == 's' || role.kind == 'a');
}

/* Use the same reporting interval for tracked jobs and all other measurable
   processes, including those below the eight visible rows. Unobserved work
   (other accounts, exited processes, first samples) stays unassigned. */
static Shares activity(Meter m, Other top[8]) {
  static double last, jobsAvg, otherAvg;
  static uint64_t previous;
  uint64_t current = mach_absolute_time();
  double dt = now - last, jobTime = 0, otherTime = 0;
  bool valid = last && dt > 0 && dt < 15;
  for (unsigned i = 0; i < count; i++) {
    pid_t pid = procs[i].kp_proc.p_pid;
    if (pid <= 1 || (unsigned)pid >= COUNT(displayed) || procs[i].kp_proc.p_stat == SZOMB)
      continue;
#ifdef LAB
    if (!in_lab(pid))
      continue;
#endif
    struct rusage_info_v2 r = {0};
    if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) || !r.ri_proc_start_abstime)
      continue;
    DisplaySample *before = displayed + pid;
    uint64_t elapsed = 0;
    if (before->stamp == previous && before->birth == r.ri_proc_start_abstime &&
        before->user <= r.ri_user_time)
      elapsed = r.ri_user_time - before->user;
    else if (r.ri_proc_start_abstime >= previous)
      elapsed = r.ri_user_time;
    *before = (DisplaySample){r.ri_proc_start_abstime, r.ri_user_time, current};
    Job *job = find(jobs, nj, pid);
    if (treeOf[pid] || (job && display_job(job))) {
      jobTime += elapsed * tickSeconds;
      continue;
    }
    otherTime += elapsed * tickSeconds;
    Other entry = {.pid = pid};
    if (!measure_process(pid, r, &entry.cpu, &entry.mem, NULL) || entry.cpu < .1)
      continue;
    for (unsigned k = 0; k < 8; k++) {
      if (entry.cpu > top[k].cpu) {
        Other swap = top[k];
        top[k] = entry;
        entry = swap;
      }
    }
  }
  previous = current;
  last = now;
  if (valid) {
    double a = 1 - exp(-dt / 4);
    jobsAvg += a * (jobTime / (dt * cores) - jobsAvg);
    otherAvg += a * (otherTime / (dt * cores) - otherAvg);
  } else {
    jobsAvg = otherAvg = 0;
  }
  return split_cpu(m, jobsAvg, otherAvg);
}

static void other_activity(FILE *out, const Other top[8]) {
  for (unsigned k = 0; k < 8 && top[k].pid; k++) {
    char name[128] = {0};
    if (proc_name(top[k].pid, name, sizeof(name)) <= 0 || strpbrk(name, "\n\t\r\033"))
      continue;
    fprintf(out, "%5d  %-10s  %8.2f  %5.0f  %-7s %6dM  %s\n", top[k].pid, "other",
            top[k].cpu, top[k].mem, "outside", 0, name);
  }
}

static const char *prediction(Job *j) {
  if (j->launch)
    return "launch";
  return j->learned ? "learned" : j->seeded ? "hint" : "sample";
}
static const char *const thermalNames[] = {"nominal", "fair", "serious", "critical"};
static const char *protection(Meter m) {
  if (m.cause == HEAT)
    return "heat";
  if (m.cause == LID)
    return "lid";
  return m.cause == COOLING ? "cooling" : "none";
}
// Combine a structured command with its sole attached, observed helper
// for presentation. Scheduling and resource accounting remain per PID.
static void group_helpers(int *links) {
  for (int i = 0; i < nj; i++) links[i] = 0;
  if (!jevApply || !jevContext) return;
  for (int i = 0; i < nj; i++) {
    Job *parent = jobs + i;
    if (!parent->wasParent || !parent->guarded || parent->held || parent->roleExcluded) continue;
    uint64_t key = observed_key(parent);
    if (!key || !jevIds[parent->pid].helper) continue;
    Job *child = find(jobs, nj, jevIds[parent->pid].helper);
    if (!child || child->ppid != parent->pid || child->sessionLeader || child->wasParent ||
        child->roleExcluded || child->held || child->managed || child->eligible ||
        (!parent->material && !child->material)) continue;
    JevRole a = role_for(key), b = role_for(observed_key(child));
    if (!worker_role(a) || !worker_role(b) || a.score < 700 || b.score < 700) continue;
    links[i] = (int)(child - jobs) + 1;
    links[child - jobs] = -1;
  }
}
static void status(FILE *out, Meter m) {
  int links[MAXJ];
  group_helpers(links);
  time_t t = time(NULL);
  char when[64];
  strftime(when, sizeof(when), "%F %T %Z", localtime(&t));
  int waiting = nWaiting, active = 0, bg = 0, guard = 0, watch = 0, light = 0;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (links[i] < 0 || j->held || !display_job(j))
      continue;
    if (links[i] > 0)
      guard++;
    else if (j->observing)
      watch++;
    else if (!j->material)
      light++;
    else if (j->guarded)
      guard++;
    else if (j->priorityOnly)
      bg++;
    else
      active++;
  }
  double charged = browserMem;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (!j->roleExcluded) charged += j->active && j->material ? reserve(j) : j->mem;
  }
  Other top[8] = {0};
  Shares share = activity(m, top);
  if (dry) {
    fputs("Preview", out);
  } else {
    struct proc_bsdinfo owner;
    if (!info(getpid(), &owner))
      return;
    fprintf(out, "DevQ 2  [%d %llu %.6f]", getpid(), birthof(&owner), now);
  }
  fprintf(out, "  %s   %.0f CPUs, %.1f GiB RAM\n", when, cores, m.ram / 1024);
  fprintf(out,
          "CPU %.1f%%   Load %.2f   Swap I/O %.1f MiB/s   Swap used %.1f GiB   Wake delay %.1f ms  "
          " Swap reads %.1f MiB/s   Swap writes %.1f MiB/s   VM pressure %d\n",
          m.cpu * 100, m.load, m.swap, m.usedSwap / 1024, m.lag, m.swapIn,
          m.swap - m.swapIn, m.pressure);
  bool memory = waiting && line[0]->delay == MEMORY;
  bool pacedHead = waiting && line[0]->delay == PACE;
  double spacing = m.pace;
  if (pacedHead) {
    Job *head = line[0];
    spacing = head->spacing;
    if (head->launch && now - lastLaunch < launch_gap(head, m))
      spacing = fmax(spacing, launch_gap(head, m));
    else
      spacing = fmax(spacing, backlog_spacing(m));
  }
  fprintf(out, "Admission %s   Estimated budget %.1f GiB   Spacing %.2fs"
               "   Thermal %s   Protection %s\n",
          (m.level >= 1 || memory) ? "waiting" : spacing > 0 ? "paced" : waiting ? "waiting" : "open",
          m.budget / 1024, spacing, thermalNames[m.power.thermal], protection(m));
  fprintf(out,
          "Managed %d   Waiting %d   Priority only %d   Queued since start %lu   Released %lu   "
          "Safety releases %lu   Backfilled %lu   Adjusted hints %lu   Probes %lu   "
          "Jev mode %s   Jev scanned %d   Jev answered %d   Jev workers %d   Jev browsers %d   Jev uncertain %d   "
          "Jev overflow %d   Jev queued %lu   Jev protected %lu   Jev eligible %lu   "
          "Jev timeouts %lu   Completed/min %u\n",
          active, waiting, bg, queued, released, expired, backfilled, adjustedHints, probes,
          jevApply ? "apply" : jevEnabled ? "observe" : "off", jevScanned, jevAnswered, jevWorkers, jevBrowsers,
          jevUncertain, jevOverflow, jevQueued, jevExcluded, jevEligible, jevTimeouts,
          completed_minute(completion_second(), 0));
  fprintf(out,
          "Observing %d   Light %d   Accounted %d   Patterns %d   New observations %u   Optional "
          "hints %d   Jobs %.1f%%   Other %.1f%%   System %.1f%%   Unassigned %.1f%%"
          "   Charged %.1f GiB   Compression estimate %.1f GiB   Idle parent allowance %.1f GiB\n",
          watch, light, guard + nBrowsers, nPatterns, learnedRuns, nHints,
          100 * share.jobs, 100 * share.other, 100 * share.system, 100 * share.unknown,
          (charged - coldCredit) / 1024, (coldCredit - parentCredit) / 1024, parentCredit / 1024);
  fprintf(out, "  PID  State       CPU cores    MiB  Prediction        Executable\n");
  for (int i = 0; i < nBrowsers; i++) {
    BrowserTree *b = browsers + i;
    fprintf(out, "%5d  %-10s  %8.2f  %5.0f  %-7s %6dM  %s  [%u %s, parent %d]\n",
            b->pid, "accounted", b->cpu, b->mem, "tree", 0, b->name, b->members,
            b->members == 1 ? "process" : "processes", b->parent);
  }
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (links[i] > 0) {
      Job *child = jobs + links[i] - 1;
      fprintf(out, "%5d  %-10s  %8.2f  %5.0f  %-7s %6dM  %s  [2 processes, PID %d]\n",
              j->pid, "accounted", j->cpu + child->cpu, j->mem + child->mem, "family", 0, j->exe, j->pid);
      continue;
    }
    if (links[i] < 0 || j->held || !display_job(j) || (!dry && !j->material && !j->observing))
      continue;
    fprintf(out, "%5d  %-10s  %8.2f  %5.0f  %-7s %6.0fM  %s", j->pid, label(j),
            j->cpu, j->mem, prediction(j), j->estimateMem, j->exe);
    fputc('\n', out);
  }
  for (int i = 0; i < nWaiting; i++) {
    Job *j = line[i];
    fprintf(out, "%5d  waiting         0.00  %5.0f  %-7s %6.0fM  %s  #%d  %.1fs  %s\n",
            j->pid, j->mem, prediction(j),
            j->estimateMem, j->exe, j->position, now - j->queued, reasons[j->delay]);
  }
  other_activity(out, top);
}
/* Aggregate only. One bounded log plus its previous segment. No command text. */
static void record_metrics(Meter m) {
  static uint32_t previous[CPU_STATE_MAX];
  static double then = 0;
  static host_t host;
  if (!host)
    host = mach_host_self();
  host_cpu_load_info_data_t data;
  mach_msg_type_number_t length = HOST_CPU_LOAD_INFO_COUNT;
  if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&data, &length) != KERN_SUCCESS)
    return;
  double sum = 0, idle = 0, system = 0;
  for (int i = 0; i < CPU_STATE_MAX; i++) {
    uint32_t change = (uint32_t)data.cpu_ticks[i] - previous[i];
    previous[i] = (uint32_t)data.cpu_ticks[i];
    sum += change;
    if (i == CPU_STATE_IDLE)
      idle = change;
    if (i == CPU_STATE_SYSTEM)
      system = change;
  }
  double elapsed = now - then;
  bool ready = then > 0 && elapsed < 15 && sum > 0;
  then = now;
  if (!ready || access("no-history", F_OK) == 0)
    return;
  int active = 0, waiting = nWaiting;
  double oldest = waiting ? now - line[0]->queued : 0, used = browserMem;
  double head = waiting ? reserve(line[0]) - line[0]->mem + wake_cost(line[0], m) : 0;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->held)
      used += j->mem;
    else if (j->material && !j->priorityOnly) {
      active++;
      used += reserve(j);
    } else
      used += j->mem;
  }
  struct stat st;
  /* Keep the previous schema readable. Start a fresh segment once on upgrade. */
  static bool checked;
  if (stat("history.csv", &st) == 0 && st.st_size) {
    bool rotate = st.st_size >= 2097152;
    if (!checked) {
      char header[512];
      FILE *old = fopen("history.csv", "r");
      if (!old)
        return;
      rotate |= !fgets(header, sizeof(header), old) || !strstr(header, ",thermal,lid_sleep,cooling");
      fclose(old);
    }
    if (rotate && rename("history.csv", "history.previous.csv"))
      return;
  }
  checked = true;
  FILE *f = fopen("history.csv", "a");
  if (!f)
    return;
  if (!fstat(fileno(f), &st) && !st.st_size)
    fputs("time,controller,interval,cpu,system,load,swap_io,swap_mib,wake_ms,pressure,active,"
          "waiting,oldest_s,queued,released,safety,admitted,budget_mib,charged_mib,head_mib,cache_"
          "mib,stress,thermal,lid_sleep,cooling\n",
          f);
  fprintf(f,
          "%lld,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.0f,%.2f,%d,%d,%d,%.1f,%lu,%lu,%lu,%lu,%.0f,%.0f,%.0f,"
          "%.0f,%.3f,%d,%d,%d\n",
          (long long)time(NULL), getpid(), elapsed, 100 * (sum - idle) / sum, 100 * system / sum,
          m.load, m.swap, m.usedSwap, m.lag, m.pressure, active, waiting, oldest, queued, released,
          expired, admitted, m.budget, used - coldCredit, head, m.cache, m.level, m.power.thermal,
          m.power.lidSleep, m.cause == COOLING);
  fclose(f);
}
