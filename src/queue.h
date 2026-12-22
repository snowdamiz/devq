/* A pathname is useful before stopping a worker. Once stopped, its file
   can disappear. Bind recovery to the process lifetime and executable UUID. */
static uint64_t instance_tag(pid_t pid) {
  struct rusage_info_v2 r = {0};
  if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) || !r.ri_proc_start_abstime)
    return 0;
  uint64_t identity[3] = {r.ri_proc_start_abstime, 0, 0};
  memcpy(identity + 1, r.ri_uuid, sizeof(r.ri_uuid));
  return tag(identity, sizeof(identity));
}
static bool journalDirty;
static bool journal(void) {
  if (dry)
    return true;
  journalDirty = true;
  FILE *f = fopen("held.new", "w");
  if (!f)
    return false;
  for (int i = 0; i < nj; i++)
    if (jobs[i].held)
      fprintf(f, "%d %llu %016llx %016llx\n", jobs[i].pid, jobs[i].birth, jobs[i].image,
              jobs[i].instance);
  int err = ferror(f);
  if (fclose(f) || err)
    return false;
  journalDirty = rename("held.new", "held") != 0;
  return !journalDirty;
}
enum HoldState { GONE, RUNNING, STOPPED, UNVERIFIED };
static enum HoldState process_state(pid_t pid, uint64_t birth) {
  struct proc_bsdinfo b;
  if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &b, sizeof(b)) != sizeof(b))
    return kill(pid, 0) && errno == ESRCH ? GONE : UNVERIFIED;
  if (birthof(&b) != birth || b.pbi_status == SZOMB)
    return GONE;
  if (b.pbi_uid != getuid() || b.pbi_ruid != getuid() || (b.pbi_flags & PROC_FLAG_TRACED))
    return UNVERIFIED;
  return b.pbi_status == SSTOP ? STOPPED : RUNNING;
}
static enum HoldState hold_state(const Job *j) {
  enum HoldState state = process_state(j->pid, j->birth);
  if (state != STOPPED)
    return state;
  struct proc_bsdinfo b;
  /* Only legacy records need a path match. Never fall back from a failed
     instance check to a weaker check. */
  if (j->instance)
    return instance_tag(j->pid) == j->instance ? STOPPED : UNVERIFIED;
  return same(j, &b) ? STOPPED : UNVERIFIED;
}
static bool resume_held(Job *j) {
  enum HoldState state = hold_state(j);
  if (state == STOPPED) {
    if (kill(j->pid, SIGCONT) && errno != ESRCH)
      return false;
    state = hold_state(j);
  }
  return state == RUNNING || state == GONE;
}
static bool release(Job *j) {
  if (!j->held || dry)
    return true;
  j->quietSince = j->cold = 0;
  if (!resume_held(j)) {
    j->pending = true;
    j->delay = RELEASE_PENDING;
    return false;
  }
  journalDirty = true;
  j->paused += now - j->queued;
  j->held = j->pending = false;
  released++;
  return true;
}
static bool read_journal(void) {
  FILE *f = fopen("held", "r");
  if (!f)
    return errno == ENOENT;
  char line[160], extra;
  bool valid = true;
  while (fgets(line, sizeof(line), f)) {
    Job j = {.held = true};
    int n = sscanf(line, "%d %llu %llx %llx %c", &j.pid, &j.birth, &j.image, &j.instance, &extra);
    if (n == 3)
      n = sscanf(line, "%d %llu %llx %c", &j.pid, &j.birth, &j.image, &extra) == 3 ? 3 : 0;
    if ((n != 3 && n != 4) || j.pid <= 1 || !j.birth || !j.image || nj == MAXJ ||
        !strchr(line, '\n')) {
      valid = false;
      break;
    }
    jobs[nj++] = j;
  }
  valid = valid && !ferror(f);
  fclose(f);
  return valid;
}
static bool recover(void) {
  if (!read_journal())
    return false;
  /* Leave unresolved workers on disk, even when another entry succeeded. */
  for (int i = 0; i < nj; i++)
    jobs[i].held = !resume_held(&jobs[i]);
  if (nj && !journal())
    return false;
  for (int i = 0; i < nj; i++)
    if (jobs[i].held)
      return false;
  nj = 0;
  return true;
}
#include "launch.h"
static bool terminal_target(const Job *j, struct proc_bsdinfo *b) {
  if (!j->terminalParent) return !(b->pbi_flags & PROC_FLAG_CONTROLT);
  char path[PROC_PIDPATHINFO_MAXSIZE];
  Job current = *j;
  bool wrapped, observe;
  return !j->terminalObserve && j->terminalDevice == b->e_tdev &&
         agent_terminal(b, &wrapped, &observe) == j->terminalParent &&
         !observe && wrapped == j->terminalWrapped &&
         j->key && proc_pidpath(j->pid, path, sizeof(path)) > 0 &&
         identify(&current, path, false) && !current.terminalObserve && !current.attachedIPC &&
         current.image == j->image && current.key == j->key;
}
/* Take over a worker the previous controller paused, without resuming it. */
static bool adopt_worker(Job *j) {
  struct proc_bsdinfo b;
  char path[PROC_PIDPATHINFO_MAXSIZE];
  uint64_t image = j->image;
  if (!j->instance || !same(j, &b) || proc_pidpath(j->pid, path, sizeof(path)) <= 0 ||
      strlen(base(path)) >= sizeof(j->exe) || (b.pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)))
    return false;
  j->ppid = (pid_t)b.pbi_ppid;
  if (b.pbi_flags & PROC_FLAG_CONTROLT) {
    j->terminalParent = agent_terminal(&b, &j->terminalWrapped, &j->terminalObserve);
    j->terminalDevice = b.e_tdev;
    if (!j->terminalParent)
      return false;
  }
  strlcpy(j->exe, base(path), sizeof(j->exe));
  if (!identify(j, path, false) || j->image != image || j->attachedIPC || j->terminalObserve ||
      (j->ppid <= 1 && !(j->detachedTest && (b.pbi_flags & PROC_FLAG_SLEADER))))
    return false;
  predict(j);
  j->eligible = j->material = true;
  j->expedited = expedited(j->ppid);
  j->delay = FIFO;
  restore_place(j);
  return true;
}
/* A crash or an upgrade must not start the whole backlog at once. Resume only
   what cannot be managed any more, and keep retrying what cannot be verified. */
static bool adopt(bool check) {
  int keep = 0, resumed = 0;
  load_places();
  if (!read_journal())
    return false;
  for (int i = 0; i < nj; i++) {
    Job j = jobs[i];
    enum HoldState state = hold_state(&j);
    if (state == GONE || state == RUNNING)
      continue;
    j.queued = j.started = mono();
    if (state != STOPPED || !adopt_worker(&j)) {
      resumed++;
      if (check || resume_held(&j))
        continue;
      j.pending = true;
    }
    jobs[keep++] = j;
  }
  bool any = nj > 0;
  nj = keep;
  if (any || nPlaces)
    fprintf(stderr, "DevQ %s %d paused workers and %d queue places. Not adopted: %d\n",
            check ? "can keep" : "kept", keep, nPlaces, resumed);
  if (check)
    return true;
  queued = (unsigned long)keep;
  /* Give waiting commands a moment to reconnect in their old order. */
  if (nPlaces)
    lastAdmission = mono() + 1;
  return !any || journal();
}
static bool valid_target(Job *j, struct proc_bsdinfo *b) {
  return !dry && (!j->guarded || (j->granted && j->active)) &&
         !protected_name(j->exe) && same(j, b) && b->pbi_status != SSTOP &&
         !(b->pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)) && terminal_target(j, b) &&
         b->pbi_ppid == (unsigned)j->ppid &&
         (j->ppid > 1 || (j->detachedTest && j->ppid == 1 && (b->pbi_flags & PROC_FLAG_SLEADER)));
}
static bool can_park(Job *j) {
  struct proc_bsdinfo b;
  if (!j->eligible || j->priorityOnly || j->active || j->observing || !j->material ||
      j->wasParent || !valid_target(j, &b) || connected(j->pid))
    return false;
  /* Recheck mode immediately before a stop. The same image can exec
     again with interactive arguments without changing its PID or birth. */
  if (!j->terminalParent) {
    Job current = *j;
    char path[PROC_PIDPATHINFO_MAXSIZE];
    if (!j->key || proc_pidpath(j->pid, path, sizeof(path)) <= 0 || !identify(&current, path, false) ||
        current.attachedIPC || current.key != j->key || current.detachedTest != j->detachedTest ||
        current.gitReader != j->gitReader)
      return false;
  }
  int children[16];
  return proc_listchildpids(j->pid, children, sizeof(children)) == 0;
}
static bool park(Job *j) {
  if (!can_park(j) || !(j->instance = instance_tag(j->pid)))
    return false;
  j->held = true;
  j->quietSince = j->cold = 0;
  j->queued = now;
  if (!journal() || !can_park(j) || instance_tag(j->pid) != j->instance ||
      kill(j->pid, SIGSTOP)) {
    j->held = false;
    journal();
    return false;
  }
  queued++;
  return true;
}
static void priority(Job *j) {
  if (j->priority || j->expedited || j->observing || !j->material || j->held)
    return;
  struct proc_bsdinfo b;
  if (!valid_target(j, &b))
    return;
  if (b.pbi_nice >= cfg.nice || setpriority(PRIO_PROCESS, j->pid, cfg.nice) == 0)
    j->priority = true;
}
static bool child_present(pid_t p) {
  for (unsigned i = 0; i < count; i++)
    if (procs[i].kp_eproc.e_ppid == p)
      return true;
  return false;
}
static uint64_t firstScan, previousScan;
static bool fresh_worker(uint64_t start, uint64_t current) {
  /* A worker may be between fork and exec during a scan. Keep the normal
     one-second discovery window and extend it across a delayed scan. */
  return start > firstScan && start <= current &&
         (start > previousScan || (current - start) * tickSeconds < 1);
}
static bool inspect(Job *j, struct proc_bsdinfo *b, struct kinfo_proc *p, Job *old) {
  pid_t pid = (pid_t)b->pbi_pid;
  char path[PROC_PIDPATHINFO_MAXSIZE];
  if (proc_pidpath(pid, path, sizeof(path)) <= 0)
    return false;
  const char *name = base(path);
  if (protected_name(name) || system_path(path) || strlen(name) >= sizeof(j->exe))
    return false;
#ifndef LAB
  if (HAS(path, "/devq-sandbox-"))
    return false;
#else
  if (!HAS(path, "/devq-sandbox-"))
    return false;
#endif
  bool app = HAS(path, ".app/Contents/MacOS/") || HAS(path, ".app/Contents/Frameworks/");
  if (old && (old->birth != birthof(b) || old->image != tag(path, strlen(path))))
    old = NULL;
  if (b->pbi_flags & PROC_FLAG_CONTROLT) {
    j->terminalParent = agent_terminal(b, &j->terminalWrapped, &j->terminalObserve);
    j->terminalDevice = b->e_tdev;
    if (!j->terminalParent) return false;
  }
  if (old && (old->terminalParent != j->terminalParent ||
              old->terminalDevice != j->terminalDevice ||
              old->terminalWrapped != j->terminalWrapped ||
              (j->terminalObserve && !old->terminalObserve))) return false;
  bool orphan = b->pbi_ppid == 1;
  bool session = (b->pbi_flags & PROC_FLAG_SLEADER) != 0;
  if (old) {
    *j = *old;
    old->seen = true;
    bool cancel =
        (p->kp_proc.p_siglist & (sigmask(SIGTERM) | sigmask(SIGINT) | sigmask(SIGHUP) |
                                  sigmask(SIGQUIT))) != 0;
    /* A batch launcher can exit between discovery and the first sample.
       Only the same identified, independent test session can keep its ticket. */
    if (orphan && session && j->detachedTest)
      j->ppid = 1;
    if (j->held && (j->pending || j->ppid != (pid_t)b->pbi_ppid || b->pbi_status != SSTOP ||
                    cancel)) {
      if (!release(j))
        return true;
      journalDirty = true;
      j->held = false;
      j->active = true;
      j->admitted = now;
      j->learnable = false;
    }
    if (j->ppid != (pid_t)b->pbi_ppid) {
      j->eligible = false;
      j->guarded = true;
      j->priorityOnly = true;
    }
    j->ppid = b->pbi_ppid;
  } else {
    if (app || HAS(path, "/claude/versions/") || HAS(path, "/desktop-resources/") ||
        b->pbi_status == SSTOP || !b->pbi_ppid || (orphan && (!session || !test_image(name))))
      return false;
    enum Scope s = (orphan || j->terminalParent) ? BATCH : scope(pid);
#ifdef LAB
    if (p->kp_eproc.e_ppid == getppid())
      s = BATCH;
#endif
    if (s == IGNORE)
      return false;
    j->pid = pid;
    j->ppid = (pid_t)b->pbi_ppid;
    j->birth = birthof(b);
    j->started = now;
    if (strpbrk(name, "\n\t\r\033"))
      return false;
    strlcpy(j->exe, name, sizeof(j->exe));
    if (!identify(j, path, false) || (orphan && !j->detachedTest))
      return false;
    if (EQ(name, "git")) {
      struct kinfo_proc *parent = lookup(j->ppid);
      /* Wrapped Git has already waited before exec. Never park it twice. */
      j->guarded = !j->gitReader || inside_git(j->ppid) || !parent ||
                   IS(parent->kp_proc.p_comm, "devqd", "devqd-lab");
    }
    predict(j);
    j->priorityOnly = s != BATCH;
    j->observing = !(j->learned || j->seeded);
  }
  j->sessionLeader = session;
  struct rusage_info_v2 r = {0};
  if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) != 0) {
    if (old && j->held) {
      j->quietSince = j->cold = 0;
      return true;
    }
    if (old && !old->held)
      old->seen = false; /* Check for exit even if it raced the final usage read. */
    return false;
  }
  if (!old) {
    j->learnable = !j->attachedIPC && fresh_worker(r.ri_proc_start_abstime, mach_absolute_time());
    j->guarded |= !j->learnable || j->terminalObserve;
    j->priorityOnly |= j->guarded;
    j->eligible = !j->priorityOnly;
    j->expedited = expedited(j->ppid);
  }
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  double dt = now - j->last;
  if (dt <= 0 || dt >= 2)
    j->probeSince = 0;
  if (j->last > 0 && dt > 0 && dt < 2 && !j->held) {
    double util = fmin(cores, fmax(0, seconds - j->consumed) / dt);
    j->cpu += (1 - exp(-dt / .65)) * (util - j->cpu);
    j->peakCPU = fmax(j->peakCPU, j->cpu);
  }
  j->mem = r.ri_phys_footprint / MIB;
  j->resident = r.ri_resident_size / MIB;
  j->cold = cold_pages(&j->quietSince, dt, seconds - j->consumed, j->mem,
                       r.ri_resident_size / MIB);
  j->peakMem = fmax(j->peakMem, j->mem);
  j->consumed = seconds;
  j->last = now;
  if (j->seeded || j->learned || now - j->started >= OBSERVE) j->observing = false;
  if (!j->observing) {
    j->material |= expensive(fmax(j->estimateMem, j->peakMem), fmax(j->estimateCPU, j->peakCPU));
    if (!j->material)
      j->eligible = false;
    if (j->material && !j->eligible && !j->active)
      j->priorityOnly = true;
  }
  return true;
}
/* One bin per second, including sleep. Count observed exits, never grants. */
static struct {
  uint64_t second;
  unsigned count;
} completions[60];
static uint64_t completion_second(void) {
  return clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / 1000000000;
}
static unsigned completed_minute(uint64_t second, unsigned add) {
  size_t slot = second % COUNT(completions);
  if (completions[slot].second != second) {
    completions[slot].second = second;
    completions[slot].count = 0;
  }
  completions[slot].count += add;
  unsigned total = 0;
  for (size_t i = 0; i < COUNT(completions); i++)
    if (second - completions[i].second < COUNT(completions))
      total += completions[i].count;
  return total;
}
static void collect(void) {
  collect_browsers();
  np = nj;
  memcpy(prev, jobs, nj * sizeof(Job));
  nj = 0;
  int reserved = 0;
  for (int i = 0; i < np; i++)
    reserved += prev[i].held;
  for (unsigned k = 0; k < count && nj < MAXJ; k++) {
    struct kinfo_proc *p = &procs[k];
    pid_t pid = p->kp_proc.p_pid;
    if (pid <= 1 || pid == getpid() || p->kp_proc.p_stat == SZOMB)
      continue;
#ifdef LAB
    if (!in_lab(pid))
      continue;
#endif
    if ((unsigned)pid < COUNT(treeOf) && treeOf[pid])
      continue;
    Job *old = find(prev, np, pid);
    if (nj + reserved >= MAXJ && (!old || !old->held))
      continue;
    if (!old && (protected_name(p->kp_proc.p_comm) ||
                 (p->kp_eproc.e_ppid <= 1 && !test_image(p->kp_proc.p_comm))))
      continue;
    bool terminal = p->kp_proc.p_flag & P_CONTROLT;
    if (p->kp_proc.p_flag & P_TRACED) continue;
    if (terminal) {
      struct kinfo_proc *leader = lookup(p->kp_eproc.e_pgid);
      if (!leader || !(leader->kp_eproc.e_flag & EPROC_SLEADER)) continue;
      struct kinfo_proc *agent = lookup(leader->kp_eproc.e_ppid);
      // Reject human terminals before looking at any shell arguments.
      char path[PROC_PIDPATHINFO_MAXSIZE];
      if (!agent || (agent->kp_proc.p_flag & (P_CONTROLT | P_TRACED)) ||
          proc_pidpath(agent->kp_proc.p_pid, path, sizeof(path)) <= 0 || !sponsor(base(path)))
        continue;
    }
    struct proc_bsdinfo b;
    if (!info(pid, &b) ||
        terminal != !!(b.pbi_flags & PROC_FLAG_CONTROLT) ||
        (b.pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)))
      continue;
    if (b.pbi_status == SSTOP && (!old || !old->held))
      continue;
    Job j = {0};
    if (inspect(&j, &b, p, old)) {
      if (old && old->held && old->seen)
        reserved--;
      else if (nj + reserved >= MAXJ)
        continue;
      jobs[nj++] = j;
    }
  }
  bool dirty = false;
  unsigned exits = 0;
  for (int i = 0; i < np; i++)
    if (!prev[i].seen) {
      Job *j = prev + i;
      if (j->held) {
        if (!release(j))
          jobs[nj++] = *j;
        dirty = true;
      } else if (j->active && (j->learnable || j->managed)) {
        /* A worker can exit after the snapshot but before inspection.
           Only count a missed live entry if its original process is gone. */
        struct kinfo_proc *p = lookup(j->pid);
        if (!p || p->kp_proc.p_stat == SZOMB || process_state(j->pid, j->birth) == GONE) {
          exits += j->managed;
          finish(j);
        }
      }
    }
  if (exits)
    completed_minute(completion_second(), exits);
  if (dirty || journalDirty)
    journal();
  // A hinted parent and child can both qualify in their first scan. Mark
  // every parent first so a child seen first cannot bypass admission.
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    j->waitingChild = false;
    if (!j->wasParent && child_present(j->pid)) {
      j->wasParent = true;
      j->guarded = true;
      j->eligible = false;
      j->priorityOnly = true;
    }
  }
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    pid_t pp = j->ppid;
    for (int depth = 0; depth < 48 && pp > 1; depth++) {
      Job *parent = find(jobs, nj, pp);
      /* A running test owns its children's wall-clock deadlines. Queue the
         runner, never freeze its attached helpers while its clock advances.
         Independent sessions and nested test suites keep their own tickets. */
      if (parent && parent->testRunner && !j->testRunner && !j->sessionLeader) {
        j->guarded = j->priorityOnly = true;
        j->eligible = j->learnable = false;
      }
      if (parent && j->held && !j->pending && j->last == now)
        parent->waitingChild = true;
      struct kinfo_proc *a = lookup(pp);
      if (!a)
        break;
      if (sponsor(a->kp_proc.p_comm))
        break;
      pp = a->kp_eproc.e_ppid;
    }
    if (nCommandGrants && !j->active && !j->held && j->material && !j->ticket)
      claim_command(j);
    if (!j->active && !j->held && j->material && connected(j->pid)) {
      j->guarded = true;
      j->priorityOnly = true;
      j->eligible = false;
      j->learnable = false;
    }
  }
  qsort(jobs, nj, sizeof(Job), cmp);
}
static double reserve(const Job *j) {
  /* Only fresh workers under admission control can claim a predicted peak.
     Existing work and session-like processes are charged at actual usage. */
  if ((j->guarded || j->priorityOnly) && !j->granted)
    return j->mem;
  if (j->probe && !j->learned && now - j->admitted < 4)
    return fmax(j->mem, ramMiB / 64);
  if (!j->active || now - j->admitted < 4)
    return fmax(j->mem, j->estimateMem);
  /* Keep a decaying reservation while a previously fast-growing job ramps. */
  return fmax(j->mem,
              j->estimateMem * exp(-(now - j->admitted - 4) /
                                   fmax(4, pattern(j->key) ? pattern(j->key)->seconds : 60)));
}
static enum Delay delay_for(Meter m, double used, double cost, double cpu, double demand,
                            bool empty) {
  if (m.level >= 1)
    return m.cause;
  bool first = empty && m.level == 0 && m.pressure == 1 && m.power.thermal == NOMINAL &&
               used < cfg.cache && used < m.budget;
  if (used + cost > m.budget && !first)
    return MEMORY;
  if (now - lastAdmission < m.pace)
    return PACE;
  /* CPU forecasts only delay admission during contention, so productive
     saturation alone cannot close the queue. */
  if (!empty && m.level > 0 && m.cpu > .95 && cpu + demand > cores &&
      now - lastAdmission < m.pace + 4 * m.level * clamp((cpu + demand - cores) / cores))
    return CPU;
  return READY;
}
/* A command waiting to start has the same rights as a paused worker. */
static bool can_wait_as_worker(const Job *j) {
  return (j->held && !j->launch) || (j->runLaunch && j->position);
}
/* Age can discount other jobs' speculative reservations only. Never waive
   a hard gate, the head's own forecast, or the cost of anything resident. */
static bool can_review(const Job *j, Meter m, double resident, double extra) {
  return can_wait_as_worker(j) && j->delay == MEMORY && now - j->queued >= cfg.wait &&
         m.power.thermal < SERIOUS && !m.power.lidSleep &&
         m.level == 0 && m.pressure == 1 && m.cache >= cfg.cache && m.swap < cfg.lowSwap &&
         m.lag < cfg.goodLag && m.load < cfg.lowLoad && resident + extra <= m.budget;
}
static bool stale_reservations(const Job *j, Meter m, double resident, double extra) {
  return now - lastAdmission >= 4 && can_review(j, m, resident, extra);
}
/* Estimate the cost of quiet nonresident pages using system-wide savings.
   Keep forecasts and resident pages fully charged. */
static double coldTotal, coldCredit, parentCredit;
static double compression_credit(Meter m, double cold) {
  /* A small cache shortfall already reduces the budget in setlevel.
     Keep that reduction and the pacing instead of counting it twice. */
  bool cacheOnly = m.pressure == 2 && m.cause == CACHE && m.level < 1 &&
                   m.cache >= cfg.cache / 2 && m.swap < cfg.lowSwap / 2;
  /* Fair temperature still requires little paging and the entire reserve.
     Pace starts as CPU rises instead of losing all savings at 65%. */
  bool cool = m.power.thermal == NOMINAL ||
              (m.power.thermal == FAIR && (m.pressure == 1 || m.cpu < .65) &&
               paging_cost(m) < cfg.lowSwap / 2 && m.cache >= cfg.cache);
  if (m.uncompressed <= m.compressed || m.compressed <= 0 || cold <= 0 ||
      (m.pressure != 1 && m.pressure != 2) ||
      (!cacheOnly && (m.level != 0 || m.cache < cfg.cache)) ||
      !cool || m.power.lidSleep || paging_cost(m) >= cfg.lowSwap ||
      m.lag >= cfg.goodLag || m.load >= cfg.lowLoad || m.cpu >= .95)
    return 0;
  return fmin(cold, m.uncompressed) * (1 - m.compressed / m.uncompressed);
}
static bool recovering(Meter m) {
  return !m.manual && m.level == 0 && m.pressure == 1 && m.budget > 0 &&
         m.power.thermal < SERIOUS && !m.power.lidSleep && m.cpu < .65 &&
         m.cache > cfg.cache && paging_cost(m) < cfg.lowSwap / 2 &&
         m.lag < cfg.goodLag && m.load < cfg.lowLoad;
}
/* Swap usage is system-wide, not proof that any particular page is out.
   Lend at most half the cache surplus against quiet, nonresident parent
   pages. Subtract ALL compression savings first to avoid counting twice. */
static double parent_allowance(Meter m, double parents, double savings) {
  if (parents <= savings || m.usedSwap <= 0 || !recovering(m))
    return 0;
  return fmin(fmin(parents - savings, m.usedSwap),
              fmin(ramMiB / 16, (m.cache - cfg.cache) / 2));
}
static void account_cold(Meter m, double cold) {
  coldTotal = fmax(0, cold);
  coldCredit = compression_credit(m, coldTotal) + parentCredit;
}
static double held_cold(const Job *j) {
  return j->held && !j->pending ? j->cold : 0;
}
/* Remove this worker from the pool before testing its full reservation.
   At the system cap, other sleepers can still use the remaining savings. */
static double wake_cost(const Job *j, Meter m) {
  double cold = held_cold(j);
  return cold > 0 ? coldCredit - (compression_credit(m, coldTotal - cold) + parentCredit) : 0;
}
static double observation_spacing(Meter m) {
  return (m.pressure == 2 || m.power.thermal == FAIR) ? 4 : OBSERVE;
}
/* Shorten the gap only for small queued workers with measured headroom.
   Give a large start or a cooperative launcher time to change the readings. */
static double observeUntil;
static bool small_waiter(Job *j) {
  return can_wait_as_worker(j) && reserve(j) <= ramMiB / 32;
}
static double small_spacing(Meter m, double gap) {
  if (gap <= .2 || m.level != 0 || m.pressure != 1 || m.power.thermal >= SERIOUS ||
      m.power.lidSleep || m.cache < cfg.cache || paging_cost(m) >= cfg.lowSwap / 2 ||
      m.lag >= cfg.goodLag || m.load >= cfg.lowLoad || m.cpu >= .95)
    return gap;
  double ramp = clamp((m.cpu - .65) / .30);
  if (!m.manual && m.power.thermal == FAIR)
    ramp *= ramp;
  double adaptive = .2 + (OBSERVE - .2) * ramp;
  return fmin(gap, fmax(adaptive, observeUntil - lastAdmission));
}
/* A learned mid-sized worker that fits without compression can use some
   of the same ramp. Keep the full window for a launch or a large forecast. */
static double worker_spacing(Job *j, Meter m, bool fits) {
  if (small_waiter(j))
    return small_spacing(m, m.pace);
  if (fits && m.power.thermal == FAIR && !m.manual && j->held && j->learned &&
      !j->launch && reserve(j) <= ramMiB / 16 && m.cache >= cfg.cache + reserve(j))
    return fmax(OBSERVE / 2, small_spacing(m, m.pace));
  return m.pace;
}
/* A persistent backlog with idle cores at fair heat can spend less time
   observing each start. Require a continuous window of healthy samples.
   A large start, a probe or a gap in measurement restarts the window. */
static double spareSince, spareSample, warningSince;
static bool warning_headroom(Meter m) {
  return m.pressure == 2 && !m.manual && m.level == 0 && !m.power.lidSleep &&
         m.power.thermal < SERIOUS && m.cpu < .75 && m.lag < cfg.goodLag &&
         m.load < cfg.lowLoad && m.swap < cfg.lowSwap / 10 &&
         m.cache >= cfg.cache + ramMiB / 32;
}
static void track_headroom(Meter m, int waiting, bool probing) {
  if (waiting < 2 || probing || !warning_headroom(m))
    warningSince = 0;
  else if (!warningSince || now <= spareSample || now - spareSample >= OBSERVE / 2)
    warningSince = now;
  if (waiting < 2 || probing || m.manual || m.power.thermal != FAIR ||
      m.power.lidSleep || m.level != 0 || m.pressure != 1 || m.cpu >= .75 ||
      m.cache < cfg.cache || m.swap >= cfg.lowSwap / 2 ||
      m.lag >= cfg.goodLag || m.load >= cfg.lowLoad) {
    spareSince = 0;
  } else if (!spareSince || now <= spareSample || now - spareSample >= OBSERVE / 2) {
    spareSince = now;
  }
  spareSample = now;
}
static bool can_accelerate(Job *j, Meter m, double charge) {
  return spareSince && spareSample == now && now - spareSince >= OBSERVE &&
         (j->held || (j->launch && j->position)) && !j->pending &&
         charge <= m.budget * .75 && reserve(j) <= ramMiB / 16 &&
         m.cache >= cfg.cache + 2 * reserve(j);
}
static enum Delay capacity(Meter m, double used, double cost, double cpu, double demand,
                           bool empty, Job *j) {
  double restore = wake_cost(j, m);
  double credit = coldCredit - restore;
  bool fits = used + cost <= m.budget;
  if (!fits && credit > 0 && used - credit + cost <= m.budget &&
      (m.power.thermal != FAIR || cost + restore + cfg.cache <= m.cache) &&
      (m.pressure != 2 || cost + restore + cfg.cache / 2 <= m.cache)) {
    used -= credit;
    m.pace = fmax(m.pace, observation_spacing(m));
  }
  bool accelerate = fits && can_accelerate(j, m, used + cost);
  m.pace = worker_spacing(j, m, fits);
  if (accelerate) {
    double ramp = clamp((m.cpu - .45) / .30);
    m.pace = fmin(m.pace, .4 + (OBSERVE - .4) * ramp);
  }
  // A warning can persist after paging stops. Shorten only the gap for
  // already queued small workers. Preserve room for two more starts both
  // in the discounted budget and above the full cache reserve.
  if (warningSince && spareSample == now && now - warningSince >= OBSERVE &&
      warning_headroom(m) && small_waiter(j) && !j->pending && !j->probe) {
    double margin = 2 * fmax(ramMiB / 64, reserve(j));
    if (used + cost + margin <= m.budget && m.cache >= cfg.cache + margin) {
      double ramp = clamp((m.cpu - .45) / .30);
      m.pace = fmin(m.pace, fmax(observeUntil - lastAdmission, .4 + 3.6 * ramp));
    }
  }
  if (parentCredit > 0 && used + cost <= m.budget && used + cost + parentCredit > m.budget &&
      !fits)
    m.pace = fmax(m.pace, OBSERVE / 2);
  j->spacing = m.pace;
  j->squeeze = m.level > 0 && m.level < 1 && used + cost <= m.budget / (1 - m.level) ? m.cause : READY;
  return delay_for(m, used, cost, cpu, demand, empty);
}
/* Recheck the Mac between releases instead of draining a backlog from a
   single snapshot. Near saturation give a resumed job time to ramp up. */
static double backlog_spacing(Meter m) {
  return m.cpu >= .95 ? OBSERVE : .2;
}
static double launch_gap(const Job *j, Meter m) {
  /* Load averages lag a burst of tests. Keep fresh readings between starts. */
  if (j->runLaunch && m.cpu < .65)
    return .4;
  return m.power.thermal == FAIR && j->position && j->spacing > 0
             ? fmin(OBSERVE, j->spacing) : OBSERVE;
}
static enum Delay pace_waiter(const Job *j, Meter m, enum Delay delay) {
  if (delay != READY)
    return delay;
  if (j->launch && now - lastLaunch < launch_gap(j, m))
    return PACE;
  if ((j->held || j->position) && now - lastAdmission < backlog_spacing(m))
    return PACE;
  return READY;
}
/* A healthy, continuous memory stall is different from a hold for pressure,
   heat or pacing. Give the head the first chance on every scan. */
static bool stalled(Job *head, Meter m) {
  bool cautious = m.pressure == 2;
  if (head->delay != MEMORY || m.level != 0 || (m.pressure != 1 && m.pressure != 2) ||
      m.power.thermal >= SERIOUS || m.power.lidSleep || m.cpu >= (cautious ? .65 : .95) ||
      m.cache < cfg.cache || paging_cost(m) >= cfg.lowSwap / 2 ||
      m.lag >= cfg.goodLag || m.load >= cfg.lowLoad) {
    head->blockedSince = 0;
    return false;
  }
  if (!head->blockedSince)
    head->blockedSince = now;
  return now - head->blockedSince >= 4;
}
/* Only consecutive small learned probes can share the healthy window.
   A full-size start spends four seconds of pacing. Smaller starts spend
   proportionally less, always leaving several fresh scans between them. */
static double nextProbe, lastScan;
static void update_recovery(Meter m) {
  if (now <= lastScan || now - lastScan >= 2 || !recovering(m) ||
      m.cache < cfg.cache + 2 * (ramMiB / 64))
    nextProbe = 0;
  lastScan = now;
}
/* A sampled FIFO head has already run through discovery. Require a small
   measured peak, nominal heat and room for the entire probe ceiling. */
static bool probe_ready(Job *j, Meter m, bool running) {
  double limit = ramMiB / 64;
  bool sampled = !j->learned && !j->observing && j->material && j->eligible &&
                 j->estimateMem == 0 && j->peakMem >= j->mem && j->peakMem <= limit / 2 &&
                 now - j->queued >= OBSERVE && m.power.thermal == NOMINAL;
  bool command = j->runLaunch && j->position && m.power.thermal == NOMINAL &&
                 reserve(j) <= limit && now - j->queued >= OBSERVE;
  sampled |= command;
  if (j->delay != MEMORY || (!j->held && !command) || j->seeded || (j->launch && !command) ||
      j->pending || j->guarded || j->priorityOnly ||
      (!command && (j->last != now || j->mem <= 0)) ||
      (!sampled && (!j->learned || j->estimateMem <= 0 || reserve(j) > limit)) ||
      m.cache < cfg.cache + 2 * (sampled ? limit : reserve(j)) || running || !recovering(m)) {
    j->probeSince = 0;
    return false;
  }
  if (!j->probeSince)
    j->probeSince = now;
  if (j->learned && nextProbe > 0 && now >= nextProbe && now - j->probeSince >= OBSERVE / 2)
    return true;
  return now - fmax(j->probeSince, lastAdmission) >= 4;
}
/* An optional executable hint can greatly exceed a particular invocation's
   peak. Limit uncertainty to the smaller of real cache surplus and 20% of
   predicted growth. Keep the full reservation after this one start. */
static double hint_margin(const Job *head, Meter m, double extra) {
  if (!head->seeded || head->learned || !head->held || head->launch ||
      m.pressure != 1 || m.power.thermal != NOMINAL ||
      extra < m.budget / 2 || m.cpu >= .65 || m.swap >= cfg.lowSwap / 10 ||
      m.manual)
    return 0;
  return fmin(extra * .2, fmin(cfg.cache * .8, fmax(0, m.cache - cfg.cache)));
}
/* Freeze half the initially spare capacity for small workers. Later gains
   belong to the head. As soon as draining current backfills would suffice,
   stop replacing them, even if more small workers keep arriving. */
static double fill_room(Job *head, double spare, double running, double need) {
  if (spare <= 0 || spare + running >= need || now - lastAdmission < .2)
    return 0;
  /* Freeze the eligible tickets too. Reopen only after the whole group
     drains and the head has had a quiet window to claim the freed memory. */
  if (!head->fillLimit || (running == 0 && now - lastAdmission >= 4)) {
    head->fillLimit = spare / 2;
    head->fillThrough = nextTicket;
  }
  return fmin(ramMiB / 32, fmin(spare / 2, head->fillLimit - running));
}
/* A large or already over-budget head must not hold up work that costs
   almost nothing. Other recovery paths need spare CPU, which a busy Mac may
   not have for hours. Only when they cannot act, run a few small waiters
   beside the head at the normal pace while real memory is free. Any memory
   warning stops this. Their combined cost stays bounded, and no more start
   once letting them finish would make room for the head. */
static double bypass_cost(const Job *j) {
  double cost = fmax(0, fmax(reserve(j), j->peakMem) - j->resident);
  return j->learned ? cost : fmax(cost, ramMiB / 64);
}
/* A start that relies on compression savings also needs free cache at fair heat
   or under a warning. Return what is missing when only that holds the head. The
   budget then looks open, so the rules that protect the head's turn would
   otherwise stop everything else for as long as the cache takes to grow. */
static double cache_short(const Job *head, Meter m, double used, double extra) {
  double restore = wake_cost(head, m), credit = coldCredit - restore;
  double floor = m.power.thermal == FAIR ? cfg.cache : m.pressure == 2 ? cfg.cache / 2 : 0;
  if (head->delay != MEMORY || !floor || used + extra <= m.budget || used - credit + extra > m.budget)
    return 0;
  return fmax(0, extra + restore + floor - m.cache);
}
static bool bypass_window(Job *head, Meter m, bool cacheOnly) {
  if (head->delay != MEMORY || m.level >= 1) {
    head->stuckSince = 0;
    return false;
  }
  if (!head->stuckSince)
    head->stuckSince = now;
  bool saturated = cacheOnly || m.cpu >= .65 || m.load >= cfg.lowLoad;
  double gap = m.power.thermal == FAIR ? 4 : OBSERVE;
  return now - head->stuckSince >= 4 && now - lastAdmission >= fmax(gap, m.pace) &&
         saturated && m.pressure == 1 && m.power.thermal < SERIOUS &&
         !m.power.lidSleep && m.lag < cfg.goodLag && m.swap < cfg.lowSwap;
}
static bool can_bypass(const Job *j, Meter m, double running, int lanes) {
  double cost = bypass_cost(j);
  return !j->pending && (j->held || j->gitLaunch || j->runLaunch) && lanes < fmax(1, floor(cores / 4)) &&
         cost <= ramMiB / 32 && running + cost <= ramMiB / 16 &&
         m.cache >= cfg.cache + ramMiB / 32 + cost;
}
/* Pausing a worker does not free the memory it already has. That memory stays
   charged until the worker finishes, so a few large ones can hold the budget
   that everyone, including them, is waiting for. Let one at a time finish while
   the Mac has room to bring its pages back. */
static bool can_reclaim(const Job *j, Meter m, int running) {
  double back = fmax(0, j->mem - j->resident), gap = m.power.thermal == FAIR ? 4 : OBSERVE;
  return !running && !j->launch && !j->pending && j->mem >= ramMiB / 64 &&
         reserve(j) - j->mem <= ramMiB / 64 && m.level == 0 && m.pressure == 1 &&
         m.power.thermal < SERIOUS && !m.power.lidSleep && m.lag < cfg.goodLag &&
         m.swap < cfg.lowSwap && m.cache >= cfg.cache + back + ramMiB / 64 &&
         now - lastAdmission >= fmax(gap, m.pace);
}
/* A cold parent waiting on a stopped child cannot finish and return its
   footprint. Allow one dependency to make progress without raising the
   budget for unrelated work. Never spend compression savings twice. */
static bool dependency_window(Meter m) {
  bool cacheOnly = m.pressure == 2 && m.cause == CACHE && m.level < 1;
  bool cool = m.power.thermal == NOMINAL ||
              (m.power.thermal == FAIR && m.level == 0 && m.cache >= cfg.cache);
  return !m.manual && (m.level == 0 || cacheOnly) && (m.pressure == 1 || m.pressure == 2) &&
         cool && !m.power.lidSleep && m.cpu < .65 &&
         m.load < cfg.lowLoad && m.lag < cfg.goodLag && m.swap < cfg.lowSwap / 10 &&
         m.cache >= cfg.cache / 2 && m.usedSwap > 0 && m.budget > 0;
}
static bool quiet_parent(const Job *p) {
  return p && p->guarded && p->waitingChild && !p->held && p->last == now &&
         p->cold >= ramMiB / 64;
}
static bool dependency_fits(const Job *j, const Job *parent, Meter m,
                            double charged, double coldParents, double savings) {
  if (!dependency_window(m) || !j->held || !j->eligible || j->launch || j->pending ||
      j->guarded || j->priorityOnly || j->sessionLeader || j->wasParent ||
      j->last != now || now - j->queued < 4 || !quiet_parent(parent) ||
      parent->pid != j->ppid || parent->birth >= j->birth)
    return false;
  // Already-resident pages are charged in full. Count at most 75% of
  // the current footprint as warm, and reserve at least one small start.
  double existing = fmin(j->mem * .75, j->resident);
  double cost = fmax(ramMiB / 64, fmax(reserve(j), j->peakMem) - existing);
  double allowance = fmin(m.usedSwap - parentCredit, coldParents - savings);
  double floor = m.power.thermal == FAIR ? cfg.cache : cfg.cache / 2;
  bool fits = cost <= ramMiB / 16 && m.cache >= floor + cost;
  // A partially executed worker can be larger. Require the full cache
  // floor in that case. Never stretch a forecast for a new large launch.
  if (!fits && j->mem >= ramMiB / 16 && cost <= ramMiB / 8)
    fits = m.cache >= cfg.cache + cost;
  return fits && allowance > 0 && charged + cost <= m.budget + allowance;
}

// Remember one family by lifetime, never by name. A synchronous runner
// can launch several checks in succession before returning its memory.
static struct {
  pid_t pid;
  uint64_t birth;
  double until;
} family;
static double dependencySince, dependencySample;
static double dependency_savings(Meter m, double parents) {
  // Only subtract the maximum compression benefit of these parents.
  // Unrelated cold workers cannot use up a parent's entire allowance.
  return fmin(coldCredit, compression_credit(m, parents) + parentCredit);
}
static Job *dependency_candidate(Meter m, double charged, double parents,
                                 int count, bool idle) {
  if (!idle || count == 0 || line[0]->delay != MEMORY || parents <= dependency_savings(m, parents) ||
      !dependency_window(m) || now - lastAdmission < 4) {
    dependencySince = 0;
    return NULL;
  }
  if (!dependencySince || now <= dependencySample || now - dependencySample >= 2)
    dependencySince = now;
  dependencySample = now;
  if (now - dependencySince < 4) return NULL;

  Job *preferred = family.until > now ? find(jobs, nj, family.pid) : NULL;
  if (preferred && preferred->birth != family.birth) preferred = NULL;
  Job *first = NULL;
  for (int i = 0; i < count; i++) {
    Job *j = line[i];
    if (!j->held || j->launch) continue;
    Job *parent = find(jobs, nj, j->ppid);
    if (preferred && parent == preferred && now - j->queued < 4)
      return NULL; // Let a just-launched sibling establish a quiet window.
    if (!dependency_fits(j, parent, m, charged, parents, dependency_savings(m, parents))) continue;
    if (parent == preferred) return j;
    if (!first) first = j;
  }
  return first;
}
/* Urgent work, such as repairing DevQ itself, goes in front of every other job
   and does not wait for load, pacing or the memory budget. Critical memory
   pressure, heat and a closed lid still stop it. Only an eighth of RAM can pass
   this way at once. Beyond that, and for browsers, it waits first in line. */
static double expedite_cost(const Job *j) {
  return j->learned ? reserve(j) : fmax(reserve(j), ramMiB / 64);
}
static bool can_expedite(const Job *j, Meter m, double running) {
  return j->expedited && !j->pending && (!j->launch || j->runLaunch || j->gitLaunch) &&
         m.pressure < 4 && m.power.thermal < SERIOUS && !m.power.lidSleep &&
         m.cause != HEAT && m.cause != LID && m.cause != COOLING &&
         running + expedite_cost(j) <= ramMiB / 8;
}
static void schedule(Meter m) {
  update_recovery(m);
  bool blocked = false, dirty = false, runningProbe = false;
  bool busy = false;
  Job *dependency = NULL;
  double coldParents = 0;
  double runningFills = 0, room = 0, urgent = 0;
  bool bypass = false;
  int lanes = 0, reclaims = 0;
  uint64_t through = 0;
  expire_command_grants();
  expire_commands();
  double used = browserMem + browserReserve + command_reserve(), resident = used, cpu = browserCPU;
  double cold = browserCold, parents = 0;
  int n = nBrowsers + nCommandGrants;
  for (int i = 0; i < nCommandGrants; i++) {
    CommandGrant *g = commandGrants + i;
    cpu += g->cpu;
    runningProbe |= g->probe;
    if (g->expedited)
      urgent += g->mem;
    if (g->backfilled) {
      runningFills += g->mem;
      lanes++;
    }
  }
  busy |= nCommandGrants > 0;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    bool sleepingParent = j->waitingChild && j->guarded && !j->held &&
                          j->last == now && j->cold > 0;
    if (sleepingParent)
      parents += j->cold;
    if (quiet_parent(j))
      coldParents += j->cold;
    busy |= j->pending || (j->active && j->managed && !sleepingParent);
    runningProbe |= j->probe && !sleepingParent;
    resident += j->mem;
    if (!j->held && (j->guarded || j->priorityOnly))
      cold += j->cold;
    if (j->observing || !j->material) {
      used += j->mem;
      cpu += j->cpu;
      continue;
    }
    if (j->pending)
      continue;
    if ((j->priorityOnly || !j->eligible) && !j->granted) {
      if (j->held) {
        if (!release(j))
          continue;
        dirty = true;
      }
      if (!j->active) {
        j->active = true;
        j->admitted = now;
      }
    }
    if (j->active) {
      double charge = reserve(j);
      reclaims += j->reclaim;
      used += charge;
      if (j->backfilled) {
        runningFills += charge;
        lanes += !sleepingParent;
      }
      if (j->expedited)
        urgent += expedite_cost(j);
      if (j->adjusted || j->backfilled || j->probe || j->expedited)
        resident += charge - j->mem; /* Keep its reservation even for an aged waiter. */
      cpu += j->cpu;
      n++;
      priority(j);
    }
  }
  /* One admission order across both types of work. The first eligible scan
     assigns a ticket. Workers discovered together are already in birth order.
     Observation time before joining never moves a worker ahead of a waiter. */
  if (!dry)
    accept_launches();
  int candidates = 0, nextLaunch = 0;
  for (int i = 0; i < nLaunches; i++) {
    Job *j = launches + i;
    if (j->runLaunch) {
      if (j->predictionRevision != learnedRuns)
        predict(j);
      if (!j->learned && !j->seeded) {
        const Pattern *other = pattern(j->sharedKey);
        j->estimateMem = fmax(ramMiB / 64, other ? other->mem : 0);
        j->estimateCPU = fmax(1, other ? other->cpu : 0);
      }
      /* Leave a small Mac able to start a command that once grew too large. */
      j->estimateMem = fmin(j->estimateMem, ramMiB / 4);
      line[candidates++] = j;
      continue;
    }
    bool browser = !j->gitLaunch && nBrowsers;
    j->estimateMem = j->gitLaunch ? ramMiB / 64 : browser_forecast(j->key);
    j->estimateCPU = browser ? browserCPU / nBrowsers : .5;
    line[candidates++] = j;
  }
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->held) {
      used += j->mem;
      cold += held_cold(j);
    } else if (j->active || !j->material || j->observing)
      continue;
    if (!j->ticket) {
      /* Interleave new arrivals within the scan by birth, preserving socket
         accept order and all tickets issued on previous scans. */
      while (nextLaunch < nLaunches && launches[nextLaunch].birth <= j->birth) {
        if (!launches[nextLaunch].ticket)
          launches[nextLaunch].ticket = ++nextTicket;
        nextLaunch++;
      }
      j->ticket = command_ticket(j->ppid);
      if (!j->ticket)
        j->ticket = ++nextTicket;
    }
    line[candidates++] = j;
  }
  parentCredit = parent_allowance(m, parents, compression_credit(m, cold));
  account_cold(m, cold);
  for (int i = nextLaunch; i < nLaunches; i++)
    if (!launches[i].ticket)
      launches[i].ticket = ++nextTicket;
  qsort(line, candidates, sizeof(*line), by_ticket);
  track_headroom(m, candidates, runningProbe);
  nWaiting = 0;
  for (int i = 0; i < candidates; i++) {
    Job *j = line[i];
    /* A matching run may have finished while this worker was waiting. */
    if (j->held && j->predictionRevision != learnedRuns)
      predict(j);
    double extra = reserve(j) - (j->held ? j->mem : 0);
    double demand = fmax(j->cpu, j->estimateCPU);
    j->delay = j->pending ? RELEASE_PENDING
               : blocked  ? (nWaiting ? FIFO : PACE)
                          : capacity(m, used, extra, cpu, demand, n == 0 && (!j->launch || j->runLaunch), j);
    j->delay = pace_waiter(j, m, j->delay);
    bool safety = stale_reservations(j, m, resident, extra);
    if (safety)
      j->delay = READY;
    bool probe = probe_ready(j, m, runningProbe);
    if (probe)
      j->delay = READY;
    bool adjusted = false, fill = false;
    if (i == 0)
      dependency = dependency_candidate(m, used - coldCredit, coldParents, candidates,
                                        !dry && !busy && !runningProbe);
    if (!blocked && stalled(j, m)) {
      double spare = m.budget - (used - coldCredit);
      double margin = hint_margin(j, m, extra);
      double need = extra + wake_cost(j, m) - margin;
      if (margin > 0 && spare >= need && now - lastAdmission >= 4) {
        adjusted = true;
        j->delay = READY;
      } else if (!j->probeSince && now - lastAdmission >= small_spacing(m, observation_spacing(m))) {
        /* Under warning pressure or fair heat, include the cache floor
           even for starts that would fit without compression credit. */
        if (m.power.thermal == FAIR)
          spare = fmin(spare, m.cache - cfg.cache);
        else if (m.pressure == 2)
          spare = fmin(spare, m.cache - cfg.cache / 2);
        if (!can_review(j, m, resident, extra)) {
          room = fill_room(j, spare, runningFills, need);
          through = j->fillThrough;
        }
      }
    } else if (blocked && room > 0 && j->delay == FIFO && can_wait_as_worker(j) &&
               j->ticket <= through && reserve(j) <= room &&
               capacity(m, used, extra, cpu, demand, false, j) == READY) {
      fill = true;
      j->delay = READY;
      room = 0;
    }
    // Ordinary admission and funded backfills always get first choice.
    bool drain = dependency == j && (j->delay == MEMORY || j->delay == FIFO) &&
                 dependency_fits(j, find(jobs, nj, j->ppid), m, used - coldCredit,
                                 coldParents, dependency_savings(m, coldParents));
    if (drain) {
      probe = true;
      j->delay = READY;
    }
    if (!blocked && j->delay != READY) {
      double spare = m.budget - (used - coldCredit);
      double missing = cache_short(j, m, used, extra);
      bypass = bypass_window(j, m, missing > 0) &&
               (runningFills <= 0 ||
                (missing > 0 ? runningFills < missing
                             : spare + runningFills < extra + wake_cost(j, m)));
    }
    if (bypass && (j->delay == MEMORY || j->delay == FIFO) &&
        can_bypass(j, m, runningFills, lanes)) {
      fill = true;
      j->delay = READY;
    }
    bool reclaim = (j->delay == MEMORY || j->delay == FIFO) && can_reclaim(j, m, reclaims);
    if (reclaim) {
      j->reclaim = true;
      reclaims++;
      j->delay = READY;
    }
    if (j->delay != READY && can_expedite(j, m, urgent))
      j->delay = READY;
    if (j->delay == READY && j->expedited)
      urgent += expedite_cost(j);
    bool small = small_waiter(j);
    if (j->delay == READY) {
      dependency = NULL;
      bypass = false;
    }
    if (j->launch) {
      if (!notify_launch(j))
        continue;
      if (j->delay == READY) {
        lastLaunch = now;
        if (j->runLaunch)
          grant_command(j, fill, probe);
        else if (!j->gitLaunch)
          grant_browser(j);
        if (j->position)
          released++;
      } else if (!j->position)
        queued++;
    } else if (j->delay == READY && j->held) {
      account_cold(m, coldTotal - held_cold(j));
      if (release(j))
        dirty = true;
    } else if (j->delay != READY && !j->held && !park(j)) {
      /* A target which became unsafe to control must keep running. */
      j->guarded = true;
      j->priorityOnly = true;
    }
    if (j->held || (j->launch && j->delay != READY)) {
      line[nWaiting++] = j;
      j->position = nWaiting;
      blocked = true;
      continue;
    }
    if (safety) {
      expired++;
      blocked = true;
    }
    nextProbe = 0;
    if (probe) {
      j->probe = runningProbe = blocked = true;
      if (drain) {
        Job *parent = find(jobs, nj, j->ppid);
        // Do not renew a chain's preference indefinitely.
        if (family.pid != parent->pid || family.birth != parent->birth || now >= family.until) {
          family.pid = parent->pid;
          family.birth = parent->birth;
          family.until = now + 60;
        }
      } else if (j->learned)
        nextProbe = now + fmax(OBSERVE / 2, 4 * reserve(j) / (ramMiB / 64));
      probes++;
    }
    if (fill) {
      j->backfilled = true;
      backfilled++;
    }
    if (adjusted) {
      j->adjusted = true;
      adjustedHints++;
    }
    room = 0;
    if (probe || adjusted || safety || fill || reclaim || reserve(j) > ramMiB / 16)
      spareSince = 0;
    if (probe || adjusted || safety || fill || reclaim || !small)
      warningSince = 0;
    if (!small)
      observeUntil = now + OBSERVE;
    j->active = true;
    j->admitted = lastAdmission = now;
    j->managed = !dry && !j->launch && !j->guarded;
    admitted++;
    n++;
    used += extra;
    cpu += demand;
    if (!j->launch)
      priority(j);
  }
  if (dirty || journalDirty)
    journal();
}
