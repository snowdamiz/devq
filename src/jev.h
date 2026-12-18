// Classification and OS control are separate. Every visible account
// process gets an observation before any queue eligibility checks.
typedef struct {
  uint64_t key;
  double last, first, publishAfter;
  uint64_t owner, shape;
  bool published;
  char executable[256], parent[256], flags[6];
  LaunchFacts launch;
  char ancestor[256], child[512], activity[7];
} JevSample;
typedef struct {
  uint64_t key, birth, image;
  pid_t parent, helper;
  char comm[MAXCOMLEN + 1];
  double seen, measured, cpuTime, settleAt;
  double firstSeen, answeredAt, developmentAt;
  uint64_t shape;
  bool busy, large;
} JevIdentity;
static JevIdentity jevIds[COUNT(pidmap)];
typedef struct {
  uint64_t key;
  long long until;
  char kind;
  int score;
} JevRole;
static JevSample samples[MAXP];
static JevRole roles[MAXP];
static int sampleCount, roleCount, jevScanned, jevAnswered, jevWorkers, jevBrowsers, jevUncertain, jevOverflow;
static unsigned long jevQueued, jevExcluded, jevEligible, jevTimeouts;
static ino_t roleFile;
static bool jevEnabled, jevApply, jevPublishing, jevContext;
static double jevLastScan;

static int role_order(const void *a, const void *b) {
  uint64_t x = ((const JevRole *)a)->key, y = ((const JevRole *)b)->key;
  return (x > y) - (x < y);
}
static void read_roles(void) {
  struct stat st;
  if (lstat("jev-roles-v4", &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
      st.st_size > MAXP * 64) {
    roleCount = roleFile = 0;
    return;
  }
  if (st.st_ino == roleFile)
    return;
  roleCount = 0;
  roleFile = 0;
  FILE *f = fopen("jev-roles-v4", "r");
  if (!f)
    return;
  char line[80], extra;
  long long t = time(NULL);
  while (roleCount < MAXP && fgets(line, sizeof(line), f)) {
    JevRole h;
    if (strspn(line, "0123456789abcdef") == 16 && line[16] == ' ' && strchr(line, '\n') &&
        sscanf(line, "%16llx %c %4d %lld %c", &h.key, &h.kind, &h.score, &h.until, &extra) == 4 &&
        h.key && h.score >= 0 && h.score <= 1000 && strchr("bawispou", h.kind) && h.until > t && h.until <= t + 30 * 86400)
      roles[roleCount++] = h;
  }
  if (ferror(f))
    roleCount = 0;
  else
    roleFile = st.st_ino;
  fclose(f);
  qsort(roles, roleCount, sizeof(*roles), role_order);
}
static JevRole role_for(uint64_t key) {
  JevRole query = {.key = key};
  const JevRole *r = bsearch(&query, roles, roleCount, sizeof(*roles), role_order);
  return r && r->until > time(NULL) ? *r : (JevRole){0};
}
static bool worker_role(JevRole role) {
  return role.kind == 'b' || role.kind == 'w';
}
static bool role_allows(enum Scope launch, JevRole role) {
  if (!worker_role(role) || role.score > 1000) return false;
  switch (launch) {
  case BATCH: return role.score >= 750;
  case INDIRECT: return role.score >= 900;
  case REVIEW: return role.score >= 950;
  default: return false;
  }
}
static void jev_refresh(Meter m) {
  jevEnabled = !access("jev-enabled-v4", F_OK);
  bool expanded = jevEnabled && !access("jev-context-v1", F_OK);
  if (jevEnabled && expanded != jevContext) {
    sampleCount = 0;
    jevLastScan = 0;
    memset(jevIds, 0, sizeof(jevIds));
  }
  jevContext = expanded;
  jevApply = jevEnabled && !m.manual && !access("jev-apply-v4", F_OK);
  jevPublishing = jevEnabled && (!jevLastScan || now - jevLastScan >= 1);
  if (!jevEnabled) {
    if (jevLastScan) {
      unlink("jev-live-v1");
      unlink("jev-inbox-v4");
      memset(jevIds, 0, sizeof(jevIds));
    }
    jevLastScan = 0;
    sampleCount = roleCount = roleFile = 0;
    jevScanned = jevAnswered = jevWorkers = jevBrowsers = jevUncertain = jevOverflow = 0;
  } else {
    read_roles();
    if (jevPublishing) {
      jevLastScan = now;
      for (int i = sampleCount - 1; i >= 0; i--)
        if (now - samples[i].last > 5)
          samples[i] = samples[--sampleCount];
    }
  }
}

static void basename_only(char out[256], const char *path) {
  const char *name = base(path);
  if (!*name || strlen(name) >= 256 || strpbrk(name, "|\\:\n\t\r\033")) name = "unknown";
  strlcpy(out, name, 256);
}

static uint64_t jev_key(const JevSample *sample, uint64_t image, uint64_t parent, uint64_t shape) {
  uint64_t atoms[] = {5, image, parent, shape, tag(sample->flags, 5),
                      tag(sample->executable, strlen(sample->executable)),
                      tag(sample->parent, strlen(sample->parent)),
                      tag(sample->ancestor, strlen(sample->ancestor)),
                      tag(sample->child, strlen(sample->child)),
                      tag(sample->activity, strlen(sample->activity)),
                      tag(sample->launch.words, strlen(sample->launch.words)),
                      tag(sample->launch.package, strlen(sample->launch.package))};
  return tag(atoms, sizeof(atoms));
}

// Group identical launches locally. No PID, full path or digest is
// part of a provider request. Keep short-lived observations across polls.
static bool remember(JevSample *s) {
  for (int i = 0; i < sampleCount; i++) {
    if (samples[i].key == s->key) {
      samples[i].last = now;
      if (samples[i].owner != s->owner) samples[i].owner = 0;
      if (samples[i].publishAfter > s->publishAfter)
        samples[i].publishAfter = s->publishAfter;
      return true;
    }
  }
  if (sampleCount == MAXP) {
    // Prefer live processes over departed observations during a burst.
    int oldest = 0;
    for (int i = 1; i < sampleCount; i++)
      if (samples[i].last < samples[oldest].last) oldest = i;
    if (samples[oldest].last == now) return false;
    samples[oldest] = samples[--sampleCount];
  }
  s->first = s->last = now;
  samples[sampleCount++] = *s;
  return true;
}
// Observe independently of the queue's job table, including apps and
// services. Keep activity stable when a worker sleeps or is paused.
static void jev_activity(JevIdentity *id, pid_t pid, uint64_t birth, uint64_t image, pid_t pp) {
  if (id->birth != birth || id->image != image || id->parent != pp) {
    id->measured = 0;
    id->busy = id->large = false;
  }
  struct rusage_info_v2 r;
  if (proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r)) return;
  double seconds = (r.ri_user_time + r.ri_system_time) * tickSeconds;
  if (id->measured && now > id->measured)
    id->busy |= seconds - id->cpuTime >= .5 * (now - id->measured);
  id->large |= r.ri_phys_footprint / MIB >= ramMiB / 64;
  id->measured = now;
  id->cpuTime = seconds;
}

// Keep the latest startup snapshot for this exact launch. If it exits,
// the original snapshot still gets published. Do not replace a different
// command, a shared observation or evidence already offered to Jev.
static void coalesce_launch(uint64_t oldKey, uint64_t newKey, uint64_t owner, uint64_t shape) {
  if (!oldKey || oldKey == newKey || !owner) return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample *old = samples + i;
    if (old->key == oldKey && !old->published && old->owner == owner && old->shape == shape) {
      *old = samples[--sampleCount];
      return;
    }
  }
}

// A stable, bounded set of child names. Only a single verified child
// can be used for local family accounting, regardless of this list.
static void jev_children(JevSample *sample, pid_t first, const pid_t *next) {
  char names[6][256], path[PROC_PIDPATHINFO_MAXSIZE];
  int n = 0;
  for (pid_t child = first; child > 1 && n < (int)COUNT(names); child = next[child]) {
    struct kinfo_proc *p = lookup(child);
    basename_only(names[n], proc_pidpath(child, path, sizeof(path)) > 0 ? path :
                            p ? p->kp_proc.p_comm : "");
    int i = 0;
    while (i < n && !EQ(names[n], names[i])) i++;
    if (i == n) n++;
  }
  for (int i = 0; i < n; i++) {
    int k = i;
    for (int j = i + 1; j < n; j++)
      if (strcmp(names[j], names[k]) < 0) k = j;
    if (strlen(sample->child) + !!i + strlen(names[k]) >= sizeof(sample->child)) break;
    if (i) strlcat(sample->child, "|", sizeof(sample->child));
    strlcat(sample->child, names[k], sizeof(sample->child));
    if (i != k) strlcpy(names[k], names[i], sizeof(names[k]));
  }
}

static void jev_scan(void) {
  if (!jevEnabled) return;
  static pid_t children[COUNT(pidmap)], next[COUNT(pidmap)];
  memset(children, 0, sizeof(children));
  for (unsigned i = 0; i < count; i++) {
    unsigned pp = procs[i].kp_eproc.e_ppid;
    unsigned child = procs[i].kp_proc.p_pid;
    if (pp < COUNT(children) && child < COUNT(next) && procs[i].kp_proc.p_stat != SZOMB) {
      next[child] = children[pp];
      children[pp] = child;
    }
  }
  jevScanned = jevAnswered = jevWorkers = jevBrowsers = jevUncertain = jevOverflow = 0;
  time_t wall = time(NULL);
  bool fullScan = jevPublishing;
  for (unsigned i = 0; i < count; i++) {
    struct kinfo_proc *p = procs + i;
    pid_t pid = p->kp_proc.p_pid, pp = p->kp_eproc.e_ppid;
    if (pid <= 0 || p->kp_proc.p_stat == SZOMB) continue;
#ifdef LAB
    if (pid == getpid() || !in_lab(pid)) continue;
#endif
    jevScanned++;
    struct timeval start = p->kp_proc.p_starttime;
    uint64_t birth = start.tv_sec * 1000000ULL + start.tv_usec;
    JevIdentity scratch = {0}, *id = (unsigned)pid < COUNT(jevIds) ? &jevIds[pid] : &scratch;
    bool changed = !id->key || id->birth != birth || id->parent != pp ||
                   !EQ(id->comm, p->kp_proc.p_comm);
    bool settling = id->settleAt && now >= id->settleAt;
    if (fullScan || changed || settling) {
      char path[PROC_PIDPATHINFO_MAXSIZE] = "", parent[PROC_PIDPATHINFO_MAXSIZE] = "";
      bool havePath = proc_pidpath(pid, path, sizeof(path)) > 0;
      if (!havePath) path[0] = 0;
      if (pp < 1 || (pp != 1 && !lookup(pp)) || proc_pidpath(pp, parent, sizeof(parent)) <= 0) parent[0] = 0;
      JevSample sample = {0};
      basename_only(sample.executable, havePath ? path : p->kp_proc.p_comm);
      basename_only(sample.parent, !*parent && lookup(pp) ? lookup(pp)->kp_proc.p_comm : parent);
      bool bundle = HAS(path, ".app/");
      sample.flags[0] = (p->kp_proc.p_flag & P_CONTROLT) ? '1' : '0';
      sample.flags[1] = bundle ? '1' : '0';
      sample.flags[2] = (unsigned)pid < COUNT(children) && children[pid] ? '1' : '0';
      sample.flags[3] = socket_state(pid, false) ? '1' : '0';
      sample.flags[4] = (p->kp_eproc.e_flag & EPROC_SLEADER) ? '1' : '0';
      uint64_t image = havePath ? tag(path, strlen(path)) : 0;
      id->helper = 0;
      Job local = {.pid = pid};
      LaunchFacts *facts = &sample.launch;
      bool complete = read_arguments(&local, path, false, facts);
      uint64_t digest = tag(facts->words, strlen(facts->words));
      uint64_t shape = local_key(pid, digest);
      if (!shape) shape = digest;
      if (jevContext) {
        struct kinfo_proc *father = lookup(pp);
        pid_t gp = father ? father->kp_eproc.e_ppid : 0;
        char related[PROC_PIDPATHINFO_MAXSIZE];
        if (gp > 1 && lookup(gp))
          basename_only(sample.ancestor, proc_pidpath(gp, related, sizeof(related)) > 0 ?
                        related : lookup(gp)->kp_proc.p_comm);
        pid_t child = (unsigned)pid < COUNT(children) ? children[pid] : 0;
        if (child > 1) {
          jev_children(&sample, child, next);
          if (!next[child] && proc_pidpath(child, related, sizeof(related)) > 0) id->helper = child;
        }
        jev_activity(id, pid, birth, image, pp);
        sample.activity[0] = start.tv_sec > 0 && difftime(wall, start.tv_sec) >= 60 ? '1' : '0';
        sample.activity[1] = id->busy ? '1' : '0';
        sample.activity[2] = id->large ? '1' : '0';
        sample.activity[3] = pp == 1 ? '1' : '0';
        sample.activity[4] = !strncmp(path, "/System/", 8) || !strncmp(path, "/usr/", 5) ? '1' : '0';
        sample.activity[5] = !complete || facts->incomplete ? '1' : '0';
      } else {
        // Older connections consented only to names and structural bits.
        memset(facts, 0, sizeof(*facts));
      }
      uint64_t parentImage = tag(parent, strlen(parent));
      sample.key = jev_key(&sample, image, parentImage, shape);
      uint64_t identity[] = {(uint64_t)pid, birth, image, parentImage, (uint64_t)pp};
      sample.owner = tag(identity, sizeof(identity));
      sample.shape = shape;
      if (changed || image != id->image || id->shape != shape) {
        id->firstSeen = now;
        id->answeredAt = id->developmentAt = 0;
        // Wait for one usable CPU delta and initial children. Existing
        // processes and exact cache hits need no startup delay.
        id->settleAt = now > booted + .1 && !role_for(sample.key).kind ? now + .35 : 0;
      } else if (id->settleAt) {
        coalesce_launch(id->key, sample.key, sample.owner, shape);
        if (settling) id->settleAt = 0;
      }
      sample.publishAfter = id->settleAt;
      id->shape = shape;
      id->image = image;
      id->key = remember(&sample) ? sample.key : 0;
      id->birth = birth;
      id->parent = pp;
      strlcpy(id->comm, p->kp_proc.p_comm, sizeof(id->comm));
    }
    id->seen = now;
    if (!id->key) { jevOverflow++; continue; }
    JevRole role = role_for(id->key);
    if (role.kind) {
      if (!id->answeredAt) id->answeredAt = now;
      if (!id->developmentAt && (worker_role(role) || role.kind == 'a') && role.score >= 700)
        id->developmentAt = now;
      jevAnswered++;
      if (role.kind == 'u') jevUncertain++;
      if (worker_role(role)) jevWorkers++;
      if (role.kind == 'a') jevBrowsers++;
    }
  }
}

// Private snapshot for local audits. PID and birth identify the same
// process across scans. Only elapsed times and role codes are exposed.
// This file is never read by the provider client or the scheduler.
static void jev_live(void) {
  if (access("jev-measure", F_OK) != 0) {
    unlink("jev-live-v1");
    return;
  }
  FILE *out = fopen("jev-live-v1.new", "w");
  if (!out) return;
  for (unsigned i = 0; i < count; i++) {
    pid_t pid = procs[i].kp_proc.p_pid;
    if ((unsigned)pid >= COUNT(jevIds)) continue;
    JevIdentity *id = jevIds + pid;
    if (!id->key || id->seen != now) continue;
    JevRole role = role_for(id->key);
    fprintf(out, "%d %llu %c %.3f %.3f %.3f\n", pid, id->birth, role.kind ?: '-',
            now - id->firstSeen, id->answeredAt ? id->answeredAt - id->firstSeen : -1.,
            id->developmentAt ? id->developmentAt - id->firstSeen : -1.);
  }
  bool ok = !ferror(out);
  if (!fclose(out) && ok) rename("jev-live-v1.new", "jev-live-v1");
}

static void jev_publish(void) {
  if (!jevEnabled) return;
  if (!jevPublishing) {
    for (int i = 0; i < sampleCount; i++) {
      if (!samples[i].published && samples[i].publishAfter <= now) {
        jevPublishing = true;
        break;
      }
    }
  }
  if (!jevPublishing) return;
  jev_live();
  FILE *f = fopen("jev-inbox-v4.new", "w");
  if (!f) return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample *s = samples + i;
    if (s->publishAfter > now || (s->activity[0] && !jevContext)) continue;
    s->published = true;
    fprintf(f, "%016llx\t%s\t%s\t%s\t%d", s->key, s->executable, s->parent,
            s->flags, s->first > booted + .1 && now - s->first < 4 && now - s->last < 1.1);
    if (s->activity[0])
      fprintf(f, "\targv1\t%s\t%s\t%s\t%s\t%s", s->launch.words, s->launch.package,
              s->activity, s->child, s->ancestor);
    fputc('\n', f);
  }
  bool ok = !ferror(f);
  if (!fclose(f) && ok)
    rename("jev-inbox-v4.new", "jev-inbox-v4");
}

static uint64_t observed_key(const Job *j) {
  if ((unsigned)j->pid >= COUNT(jevIds)) return 0;
  const JevIdentity *id = jevIds + j->pid;
  return id->seen == now && id->birth == j->birth && id->parent == j->ppid &&
         id->image == j->image ? id->key : 0;
}
static bool valid_promotion(const Job *j) {
  if (!jevApply || !j->roleKey || observed_key(j) != j->roleKey) return false;
  if (j->launchScope != BATCH && scope(j->pid) != j->launchScope) return false;
  return role_allows(j->launchScope, role_for(j->roleKey));
}

// Unknown work can run during observation. An answer arriving after the
// window cannot freeze a running worker. Never wait for the network here.
static void jev_decide(Job *j) {
  if (j->held || j->rolePromoted || !jevApply) {
    if (!jevApply && j->rolePending) {
      j->rolePending = false;
      j->guarded = j->priorityOnly = true;
      j->eligible = false;
    }
    return;
  }
  uint64_t key = observed_key(j);
  JevRole role = role_for(key);
  // Existing and timed-out processes can be reattributed for display,
  // but a late answer can never grant them admission privileges.
  if (j->roleExcluded && j->roleKey != key && worker_role(role) && role.score >= 700 &&
      j->wasParent && key && jevIds[j->pid].helper) {
    j->roleExcluded = false;
    j->guarded = j->priorityOnly = true;
    j->eligible = j->learnable = false;
  }
  if (role.kind && strchr("ipo", role.kind) && role.score >= 700) {
    j->roleKey = key;
    j->roleExcluded = true;
    j->learnable = false;
  }
  if (!j->rolePending || j->active) return;
  bool fresh = now - j->started < 4;
  if (fresh && !j->guarded && !role.kind) return;
  j->rolePending = false;
  if (fresh && !j->guarded && j->key && j->completeArgs &&
      role_allows(j->launchScope, role)) {
    j->roleKey = key;
    j->rolePromoted = j->eligible = true;
    j->priorityOnly = false;
    jevEligible++;
  } else {
    j->guarded = j->priorityOnly = true;
    j->eligible = false;
    if (role.kind && strchr("sipo", role.kind) && role.score >= 700) {
      jevExcluded++;
    }
    if (!fresh && !role.kind) jevTimeouts++;
  }
}
