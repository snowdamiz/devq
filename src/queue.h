/* Only a tracked process can be released. Revalidate owner, creation time,
   and a digest of the executable path before any control operation. */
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
      fprintf(f, "%d %llu %016llx\n", jobs[i].pid, jobs[i].birth, jobs[i].image);
  int err = ferror(f);
  if (fclose(f) || err)
    return false;
  journalDirty = rename("held.new", "held") != 0;
  return !journalDirty;
}
static bool release(Job *j) {
  if (!j->held || dry)
    return true;
  struct proc_bsdinfo b;
  if (same(j, &b) && !(b.pbi_flags & PROC_FLAG_TRACED) && kill(j->pid, SIGCONT) && errno != ESRCH)
    return false;
  journalDirty = true;
  j->paused += now - j->queued;
  j->held = false;
  released++;
  return true;
}
static void recover(void) {
  FILE *f = fopen("held", "r");
  if (!f)
    return;
  Job j = {0};
  while (fscanf(f, "%d %llu %llx", &j.pid, &j.birth, &j.image) == 3) {
    struct proc_bsdinfo b;
    if (same(&j, &b) && b.pbi_status == SSTOP && !(b.pbi_flags & PROC_FLAG_TRACED))
      kill(j.pid, SIGCONT);
  }
  fclose(f);
  unlink("held");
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
  if (!can_park(j))
    return false;
  j->held = true;
  j->queued = now;
  if (!journal() || !can_park(j) || kill(j->pid, SIGSTOP)) {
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
static bool inspect(Job *j, struct proc_bsdinfo *b, struct kinfo_proc *p, uint64_t wall, Job *old) {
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
        (p->kp_proc.p_siglist & (sigmask(SIGTERM) | sigmask(SIGINT) | sigmask(SIGHUP))) != 0;
    if (j->held && (j->ppid != (pid_t)b->pbi_ppid || b->pbi_status != SSTOP || cancel)) {
      if (b->pbi_status == SSTOP && !release(j))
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
    if (!identify(j, path))
      return false;
    predict(j);
    j->priorityOnly = s != BATCH;
    j->eligible = s == BATCH && wall >= j->birth && wall - j->birth < 1000000 && now - booted > .5;
    j->learnable = wall >= j->birth && wall - j->birth < 1000000 && now - booted > .5;
    j->guarded = !j->learnable;
    if (j->guarded)
      j->priorityOnly = true;
    j->observing = !(j->learned || j->seeded);
  }
  struct rusage_info_v2 r = {0};
  if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r) != 0) {
    if (old && j->held)
      return true;
    return false;
  }
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  double dt = now - j->last;
  if (j->last > 0 && dt > 0 && dt < 2 && !j->held) {
    double util = fmin(cores, fmax(0, seconds - j->consumed) / dt);
    j->cpu += (1 - exp(-dt / .65)) * (util - j->cpu);
    j->peakCPU = fmax(j->peakCPU, j->cpu);
  }
  j->mem = r.ri_phys_footprint / MIB;
  j->peakMem = fmax(j->peakMem, j->mem);
  j->consumed = seconds;
  j->last = now;
  if (now - j->started >= OBSERVE)
    j->observing = false;
  if (!j->observing) {
    j->material |= expensive(fmax(j->estimateMem, j->peakMem), fmax(j->estimateCPU, j->peakCPU));
    if (!j->material || (!j->held && !j->active && now - j->started > OBSERVE + .6))
      j->eligible = false;
    if (j->material && !j->eligible && !j->active)
      j->priorityOnly = true;
  }
  return true;
}
static void collect(void) {
  np = nj;
  memcpy(prev, jobs, nj * sizeof(Job));
  nj = 0;
  struct timeval tv;
  gettimeofday(&tv, NULL);
  uint64_t wall = (uint64_t)tv.tv_sec * 1000000 + tv.tv_usec;
  for (unsigned k = 0; k < count && nj < MAXJ; k++) {
    struct kinfo_proc *p = &procs[k];
    pid_t pid = p->kp_proc.p_pid;
    if (pid <= 1 || pid == getpid() || p->kp_proc.p_stat == SZOMB)
      continue;
#ifdef LAB
    /* Tests may launch a command through a wrapper and nested shell.
       Keep discovery inside the test harness's tree and sandbox. */
    pid_t ancestor = p->kp_eproc.e_ppid;
    for (int depth = 0; ancestor > 1 && ancestor != getppid() && depth < 8; depth++) {
      struct kinfo_proc *parent = lookup(ancestor);
      if (!parent)
        break;
      ancestor = parent->kp_eproc.e_ppid;
    }
    if (ancestor != getppid())
      continue;
#endif
    Job *old = find(prev, np, pid);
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
    if (inspect(&j, &b, p, wall, old))
      jobs[nj++] = j;
  }
  bool dirty = false;
  for (int i = 0; i < np; i++)
    if (!prev[i].seen) {
      Job *j = prev + i;
      if (j->held) {
        release(j);
        dirty = true;
      } else if (!lookup(j->pid) || lookup(j->pid)->kp_proc.p_stat == SZOMB)
        finish(j);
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
  if (used + cost > m.budget && !(empty && m.level == 0 && used < cfg.cache))
    return MEMORY;
  /* CPU forecasts only delay admission during contention, so productive
     saturation alone cannot close the queue. */
  if (!empty && m.level > 0 && m.cpu > .95 && cpu + demand > cores &&
      now - lastAdmission < m.pace + 4 * m.level * clamp((cpu + demand - cores) / cores))
    return CPU;
  return READY;
}
static void schedule(Meter m) {
  bool blocked = false, dirty = false;
  double used = 0, cpu = 0;
  int n = 0;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->observing || !j->material) {
      used += j->mem;
      cpu += j->cpu;
      continue;
    }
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
  /* A waiting job still occupies memory. Charge its current footprint
     now and only its incremental peak when deciding whether it fits. */
  for (int i = 0; i < nj; i++)
    if (jobs[i].held)
      used += jobs[i].mem;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->active || !j->material || j->observing)
      continue;
    double extra = reserve(j) - (j->held ? j->mem : 0);
    bool safety = j->held && now - j->queued >= cfg.wait && now - lastAdmission >= 4;
    j->delay =
        blocked ? FIFO : delay_for(m, used, extra, cpu, fmax(j->cpu, j->estimateCPU), n == 0);
    if (j->delay != READY && !safety) {
      if (j->held || park(j)) {
        blocked = true;
        continue;
      }
      /* If target checks changed during admission, never lower its priority. */
      j->guarded = true;
      j->priorityOnly = true;
    }
    if (j->held) {
      if (!release(j))
        continue;
      dirty = true;
    }
    if (safety)
      expired++;
    j->active = true;
    j->admitted = lastAdmission = now;
    admitted++;
    n++;
    used += extra;
    cpu += fmax(j->cpu, j->estimateCPU);
    priority(j);
  }
  int position = 0;
  for (int i = 0; i < nj; i++)
    if (jobs[i].held) {
      jobs[i].position = ++position;
      if (jobs[i].delay == READY)
        jobs[i].delay = RELEASE_PENDING;
    }
  if (dirty || journalDirty)
    journal();
}
