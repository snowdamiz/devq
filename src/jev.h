// Classification and OS control are separate. Every visible account
// process gets an observation before any queue eligibility checks.
typedef struct {
  uint64_t key;
  double last, first;
  char executable[256], parent[256], flags[6];
  LaunchFacts launch;
  char ancestor[256], child[256], activity[4];
} JevSample;
typedef struct {
  uint64_t key, birth, image;
  pid_t parent, helper;
  char comm[MAXCOMLEN + 1];
  double seen;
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
  jevContext = jevEnabled && !access("jev-context-v1", F_OK);
  jevApply = jevEnabled && !m.manual && !access("jev-apply-v4", F_OK);
  jevPublishing = jevEnabled && (!jevLastScan || now - jevLastScan >= 1);
  if (!jevEnabled) {
    if (jevLastScan) {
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
  if (!*name || strlen(name) >= 256 || strpbrk(name, "\\:\n\t\r\033")) name = "unknown";
  strlcpy(out, name, 256);
}

static uint64_t jev_key(const JevSample *sample, uint64_t image, uint64_t parent, uint64_t shape) {
  uint64_t atoms[] = {4, image, parent, shape, tag(sample->flags, 5)};
  if (!sample->activity[0]) return tag(atoms, sizeof(atoms));
  uint64_t extended[] = {2, tag(atoms, sizeof(atoms)), tag(&sample->launch, sizeof(sample->launch)),
                         tag(sample->ancestor, strlen(sample->ancestor)),
                         tag(sample->child, strlen(sample->child)), tag(sample->activity, 3)};
  return tag(extended, sizeof(extended));
}

// Group identical launches locally. No PID, full path or digest is
// part of a provider request. Keep short-lived observations across polls.
static bool remember(JevSample s) {
  for (int i = 0; i < sampleCount; i++) {
    if (samples[i].key == s.key) {
      samples[i].last = now;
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
  s.first = s.last = now;
  samples[sampleCount++] = s;
  return true;
}
// A long-lived launchd helper can share its basename with a compiler.
// Carry only the existing persistence bit. No arguments, location, age or
// local classification cross the inbox boundary.
static bool service_activity(JevSample *s, const char *path, pid_t parent, double age, bool context) {
  if (!context || parent != 1 || age < 60 || s->flags[0] != '0' || s->flags[1] != '0' ||
      strncmp(path, "/usr/libexec/", sizeof("/usr/libexec/") - 1))
    return false;
  strlcpy(s->activity, "100", sizeof(s->activity));
  return true;
}

static void jev_scan(void) {
  if (!jevEnabled) return;
  static pid_t children[COUNT(pidmap)];
  memset(children, 0, sizeof(children));
  for (unsigned i = 0; i < count; i++) {
    unsigned pp = procs[i].kp_eproc.e_ppid;
    if (pp < COUNT(children) && procs[i].kp_proc.p_stat != SZOMB)
      children[pp] = children[pp] ? -1 : procs[i].kp_proc.p_pid;
  }
  jevScanned = jevAnswered = jevWorkers = jevBrowsers = jevUncertain = jevOverflow = 0;
  time_t wall = time(NULL);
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
    if (jevPublishing || !id->key || id->birth != birth || id->parent != pp ||
        !EQ(id->comm, p->kp_proc.p_comm)) {
      char path[PROC_PIDPATHINFO_MAXSIZE] = "", parent[PROC_PIDPATHINFO_MAXSIZE] = "";
      bool havePath = proc_pidpath(pid, path, sizeof(path)) > 0;
      if (!havePath) path[0] = 0;
      if (pp <= 1 || !lookup(pp) || proc_pidpath(pp, parent, sizeof(parent)) <= 0) parent[0] = 0;
      JevSample sample = {0};
      basename_only(sample.executable, path);
      basename_only(sample.parent, parent);
      bool bundle = HAS(path, ".app/");
      sample.flags[0] = (p->kp_proc.p_flag & P_CONTROLT) ? '1' : '0';
      sample.flags[1] = bundle ? '1' : '0';
      sample.flags[2] = (unsigned)pid < COUNT(children) && children[pid] ? '1' : '0';
      sample.flags[3] = socket_state(pid, false) ? '1' : '0';
      sample.flags[4] = (p->kp_eproc.e_flag & EPROC_SLEADER) ? '1' : '0';
      // Keep different CLI tasks isolated even if the public names agree.
      // Opaque processes are still included with the available metadata.
      uint64_t shape = 0;
      bool cli = !bundle || (jevContext && HAS(path, ".app/Contents/Resources/"));
      if (havePath && cli && !system_path(path) && (jevContext || !protected_name(base(path)))) {
        Job local = {.pid = pid};
        bool complete = read_arguments(&local, path, false, &shape, jevContext ? &sample.launch : NULL);
        shape = complete && !bundle && !protected_name(base(path)) ? local_key(pid, shape) : 0;
      } else if (jevContext && pp > 1 && sample.flags[0] == '0' && !system_path(path) &&
                 HAS(path, ".app/Contents/MacOS/") && !HAS(path, ".app/Contents/Frameworks/")) {
        // App bundles skip the CLI parser. Give Jev the launch switches so
        // an automated instance cannot reuse the ordinary app's decision.
        Job local = {.pid = pid};
        if (read_arguments(&local, path, true, NULL, &sample.launch))
          strlcpy(sample.activity, "000", sizeof(sample.activity));
      }
      id->helper = 0;
      LaunchFacts *facts = &sample.launch;
      if (facts->launcher[0] || facts->script[0] || facts->task[0]) {
        char related[PROC_PIDPATHINFO_MAXSIZE];
        struct kinfo_proc *father = lookup(pp);
        pid_t gp = father ? father->kp_eproc.e_ppid : 0;
        if (gp > 1 && lookup(gp) && proc_pidpath(gp, related, sizeof(related)) > 0)
          basename_only(sample.ancestor, related);
        pid_t child = (unsigned)pid < COUNT(children) ? children[pid] : 0;
        if (child > 1 && proc_pidpath(child, related, sizeof(related)) > 0) {
          basename_only(sample.child, related);
          id->helper = child;
        }
        // Peak activity is stable for the life of a parent. Do not change
        // the admission key of a leaf as it ramps up or gets held.
        Job *prior = child ? find(jobs, nj, pid) : NULL;
        if (prior && (prior->birth != birth || prior->ppid != pp ||
                      prior->image != tag(path, strlen(path)))) prior = NULL;
        sample.activity[0] = facts->persistent ? '1' : '0';
        sample.activity[1] = prior && prior->peakCPU >= .5 ? '1' : '0';
        sample.activity[2] = prior && prior->peakMem >= ramMiB / 64 ? '1' : '0';
      } else if (start.tv_sec > 0) {
        service_activity(&sample, path, pp, difftime(wall, start.tv_sec), jevContext);
      }
      id->image = havePath ? tag(path, strlen(path)) : 0;
      sample.key = jev_key(&sample, id->image, tag(parent, strlen(parent)), shape);
      id->key = remember(sample) ? sample.key : 0;
      id->birth = birth;
      id->parent = pp;
      strlcpy(id->comm, p->kp_proc.p_comm, sizeof(id->comm));
    }
    id->seen = now;
    if (!id->key) { jevOverflow++; continue; }
    JevRole role = role_for(id->key);
    if (role.kind) {
      jevAnswered++;
      if (role.kind == 'u') jevUncertain++;
      if (worker_role(role)) jevWorkers++;
      if (role.kind == 'a') jevBrowsers++;
    }
  }
}

static void jev_publish(void) {
  if (!jevPublishing) return;
  FILE *f = fopen("jev-inbox-v4.new", "w");
  if (!f) return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample *s = samples + i;
    if (s->activity[0] && !jevContext) continue;
    fprintf(f, "%016llx\t%s\t%s\t%s\t%d", s->key, s->executable, s->parent,
            s->flags, s->first > booted + .1 && now - s->first < 4 && s->last == now);
    if (s->activity[0])
      fprintf(f, "\t%s\t%s\t%s\t%s\t%s\t%s\t%s", s->launch.launcher, s->launch.script,
              s->launch.task, s->launch.options, s->child, s->ancestor, s->activity);
    if (s->launch.package[0]) fprintf(f, "\t%s", s->launch.package);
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
