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
static bool recover(void) {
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
  if (!valid)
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
static bool valid_target(Job *j, struct proc_bsdinfo *b) {
  return !dry && !j->guarded && !protected_name(j->exe) && same(j, b) && b->pbi_status != SSTOP &&
         !(b->pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_CONTROLT | PROC_FLAG_INEXIT)) &&
         b->pbi_ppid == (unsigned)j->ppid && j->ppid > 1;
}
static bool can_park(Job *j) {
  struct proc_bsdinfo b;
  if (!j->eligible || j->priorityOnly || j->active || j->observing || !j->material ||
      j->wasParent || j->child || !valid_target(j, &b) || connected(j->pid))
    return false;
  int children[16];
  return proc_listchildpids(j->pid, children, sizeof(children)) == 0;
}
static bool park(Job *j) {
  if (!can_park(j) || !(j->instance = instance_tag(j->pid)))
    return false;
  j->held = true;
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
  if (j->priority || j->observing || !j->material || j->held)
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
  if (old) {
    *j = *old;
    old->seen = true;
    bool cancel =
        (p->kp_proc.p_siglist & (sigmask(SIGTERM) | sigmask(SIGINT) | sigmask(SIGHUP) |
                                  sigmask(SIGQUIT))) != 0;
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
        b->pbi_status == SSTOP || b->pbi_ppid <= 1)
      return false;
    enum Scope s = scope(pid);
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
    if (!identify(j, path, false))
      return false;
    predict(j);
    j->priorityOnly = s != BATCH;
    j->observing = !(j->learned || j->seeded);
  }
  struct rusage_info_v2 r = {0};
  if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) != 0) {
    if (old && j->held)
      return true;
    if (old && !old->held)
      old->seen = false; /* Check for exit even if it raced the final usage read. */
    return false;
  }
  if (!old) {
    j->learnable = fresh_worker(r.ri_proc_start_abstime, mach_absolute_time());
    j->guarded = !j->learnable;
    j->priorityOnly |= j->guarded;
    j->eligible = !j->priorityOnly;
  }
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  double dt = now - j->last;
  if (j->last > 0 && dt > 0 && dt < 2 && !j->held) {
    double util = fmin(cores, fmax(0, seconds - j->consumed) / dt);
    j->cpu += (1 - exp(-dt / .65)) * (util - j->cpu);
    j->peakCPU = fmax(j->peakCPU, j->cpu);
  }
  j->mem = r.ri_phys_footprint / MIB;
  j->cold = cold_pages(&j->quietSince, j->held ? 0 : dt, seconds - j->consumed, j->mem,
                       r.ri_resident_size / MIB);
  j->peakMem = fmax(j->peakMem, j->mem);
  j->consumed = seconds;
  j->last = now;
  if (now - j->started >= OBSERVE)
    j->observing = false;
  if (!j->observing) {
    j->material |= expensive(fmax(j->estimateMem, j->peakMem), fmax(j->estimateCPU, j->peakCPU));
    if (!j->material)
      j->eligible = false;
    if (j->material && !j->eligible && !j->active)
      j->priorityOnly = true;
  }
  return true;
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
    if (!old && (p->kp_eproc.e_ppid <= 1 || protected_name(p->kp_proc.p_comm)))
      continue;
    if (p->kp_proc.p_flag & (P_TRACED | P_CONTROLT))
      continue;
    struct proc_bsdinfo b;
    if (!info(pid, &b) ||
        (b.pbi_flags & (PROC_FLAG_CONTROLT | PROC_FLAG_TRACED | PROC_FLAG_INEXIT)))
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
  for (int i = 0; i < np; i++)
    if (!prev[i].seen) {
      Job *j = prev + i;
      if (j->held) {
        if (!release(j))
          jobs[nj++] = *j;
        dirty = true;
      } else if (j->active && j->learnable) {
        /* A worker can exit after the snapshot but before inspection.
           Only count a missed live entry if its original process is gone. */
        struct kinfo_proc *p = lookup(j->pid);
        if (!p || p->kp_proc.p_stat == SZOMB || process_state(j->pid, j->birth) == GONE)
          finish(j);
      }
    }
  if (dirty || journalDirty)
    journal();
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    j->child = false;
    if (!j->wasParent && child_present(j->pid)) {
      j->wasParent = true;
      j->guarded = true;
      j->eligible = false;
      j->priorityOnly = true;
    }
    pid_t pp = j->ppid;
    for (int depth = 0; depth < 48 && pp > 1; depth++) {
      Job *parent = find(jobs, nj, pp);
      if (parent && parent->material && !parent->priorityOnly) {
        j->child = true;
        break;
      }
      struct kinfo_proc *a = lookup(pp);
      if (!a)
        break;
      if (sponsor(a->kp_proc.p_comm))
        break;
      pp = a->kp_eproc.e_ppid;
    }
    if (!j->active && !j->held && j->material && connected(j->pid)) {
      j->guarded = true;
      j->priorityOnly = true;
      j->eligible = false;
      j->learnable = false;
    }
  }
  qsort(jobs, nj, sizeof(Job), cmp);
}
static double reserve(Job *j) {
  /* Only fresh workers under admission control can claim a predicted peak.
     Existing work and session-like processes are charged at actual usage. */
  if (j->guarded || j->priorityOnly || j->child)
    return j->mem;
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
  if (now - lastAdmission < m.pace)
    return PACE;
  bool first = empty && m.level == 0 && m.pressure == 1 && m.power.thermal == NOMINAL &&
               used < cfg.cache && used < m.budget;
  if (used + cost > m.budget && !first)
    return MEMORY;
  /* CPU forecasts only delay admission during contention, so productive
     saturation alone cannot close the queue. */
  if (!empty && m.level > 0 && m.cpu > .95 && cpu + demand > cores &&
      now - lastAdmission < m.pace + 4 * m.level * clamp((cpu + demand - cores) / cores))
    return CPU;
  return READY;
}
#include "launch.h"
/* Age can discount other jobs' speculative reservations only. Never waive
   a hard gate, the head's own forecast, or the cost of anything resident. */
static bool stale_reservations(const Job *j, Meter m, double resident, double extra) {
  return j->held && !j->launch && j->delay == MEMORY && now - j->queued >= cfg.wait &&
         now - lastAdmission >= 4 && m.power.thermal == NOMINAL && !m.power.lidSleep &&
         m.level == 0 && m.pressure == 1 && m.cache >= cfg.cache && m.swap < cfg.lowSwap &&
         m.lag < cfg.goodLag && m.load < cfg.lowLoad && resident + extra <= m.budget;
}
/* Sleeping parents can wait on queued children. Estimate their physical
   cost using the system compression ratio, capped by actual savings across
   the Mac. Never subtract a reservation, a waiter's pages or a hot task.
   Only use this estimate with spare CPU and stable resource readings. */
static double coldCredit;
static double compression_credit(Meter m, double cold) {
  /* A small cache shortfall already reduces the budget in setlevel.
     Keep that reduction and the pacing instead of counting it twice. */
  bool cacheOnly = m.pressure == 2 && m.cause == CACHE && m.level < 1 &&
                   m.cache >= cfg.cache / 2 && m.swap < cfg.lowSwap / 2;
  /* Fair temperature paces starts. Only use the estimate there with
     low CPU demand, little paging and room for the entire reserve. */
  bool cool = m.power.thermal == NOMINAL ||
              (m.power.thermal == FAIR && m.cpu < .65 && m.swap < cfg.lowSwap / 2 &&
               m.cache >= cfg.cache);
  if (m.uncompressed <= m.compressed || m.compressed <= 0 || cold <= 0 ||
      (m.pressure != 1 && m.pressure != 2) ||
      (!cacheOnly && (m.level != 0 || m.cache < cfg.cache)) ||
      !cool || m.power.lidSleep || m.swap >= cfg.lowSwap ||
      m.lag >= cfg.goodLag || m.load >= cfg.lowLoad || m.cpu >= .95)
    return 0;
  return fmin(cold, m.uncompressed) * (1 - m.compressed / m.uncompressed);
}
static double observation_spacing(Meter m) {
  return (m.pressure == 2 || m.power.thermal == FAIR) ? 4 : OBSERVE;
}
static enum Delay capacity(Meter m, double used, double cost, double cpu, double demand,
                           bool empty, double credit) {
  enum Delay delay = delay_for(m, used, cost, cpu, demand, empty);
  if (delay != MEMORY || credit <= 0 || used - credit + cost > m.budget ||
      (m.power.thermal == FAIR && cost + cfg.cache > m.cache) ||
      (m.pressure == 2 && cost + cfg.cache / 2 > m.cache))
    return delay;
  /* Admit only the FIFO head, then observe the actual cost before another
     start. Use the full smoothing window under a VM warning or fair heat. */
  return now - lastAdmission < observation_spacing(m) ? PACE : READY;
}
/* Recheck the Mac between releases instead of draining a backlog from a
   single snapshot. Near saturation give a resumed job time to ramp up. */
static double backlog_spacing(Meter m) {
  return m.cpu >= .95 ? OBSERVE : .2;
}
static enum Delay pace_waiter(const Job *j, Meter m, enum Delay delay) {
  if (delay != READY)
    return delay;
  if (j->launch && now - lastLaunch < OBSERVE)
    return PACE;
  if ((j->held || j->position) && now - lastAdmission < backlog_spacing(m))
    return PACE;
  return READY;
}
static void schedule(Meter m) {
  bool blocked = false, dirty = false;
  double used = browserMem, resident = browserMem, cpu = browserCPU;
  double cold = browserCold;
  int n = nBrowsers;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    resident += j->mem;
    if (!j->held && (j->guarded || j->priorityOnly || j->child))
      cold += j->cold;
    if (j->observing || !j->material) {
      used += j->mem;
      cpu += j->cpu;
      continue;
    }
    if (j->pending)
      continue;
    if (j->priorityOnly || j->child || !j->eligible) {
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
      used += reserve(j);
      cpu += j->cpu;
      n++;
      priority(j);
    }
  }
  coldCredit = compression_credit(m, cold);
  /* One admission order across both types of work. The first eligible scan
     assigns a ticket. Workers discovered together are already in birth order.
     Observation time before joining never moves a worker ahead of a waiter. */
  if (!dry)
    accept_launches();
  int candidates = 0, nextLaunch = 0;
  for (int i = 0; i < nLaunches; i++) {
    Job *j = launches + i;
    j->estimateMem = nBrowsers ? browserMem / nBrowsers : ramMiB / 64;
    j->estimateCPU = nBrowsers ? browserCPU / nBrowsers : .5;
    line[candidates++] = j;
  }
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->held)
      used += j->mem;
    else if (j->active || !j->material || j->observing)
      continue;
    if (!j->ticket) {
      /* Interleave new arrivals within the scan by birth, preserving socket
         accept order and all tickets issued on previous scans. */
      while (nextLaunch < nLaunches && launches[nextLaunch].birth <= j->birth) {
        if (!launches[nextLaunch].ticket)
          launches[nextLaunch].ticket = ++nextTicket;
        nextLaunch++;
      }
      j->ticket = ++nextTicket;
    }
    line[candidates++] = j;
  }
  for (int i = nextLaunch; i < nLaunches; i++)
    if (!launches[i].ticket)
      launches[i].ticket = ++nextTicket;
  qsort(line, candidates, sizeof(*line), by_ticket);
  nWaiting = 0;
  for (int i = 0; i < candidates; i++) {
    Job *j = line[i];
    double extra = reserve(j) - (j->held ? j->mem : 0);
    double demand = fmax(j->cpu, j->estimateCPU);
    j->delay = j->pending ? RELEASE_PENDING
               : blocked  ? FIFO
                          : capacity(m, used, extra, cpu, demand, n == 0 && !j->launch, coldCredit);
    j->delay = pace_waiter(j, m, j->delay);
    bool safety = stale_reservations(j, m, resident, extra);
    if (safety)
      j->delay = READY;
    if (j->launch) {
      if (!notify_launch(j))
        continue;
      if (j->delay == READY) {
        lastLaunch = now;
        if (j->position)
          released++;
      } else if (!j->position)
        queued++;
    } else if (j->delay == READY && j->held) {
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
    j->active = true;
    j->admitted = lastAdmission = now;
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
