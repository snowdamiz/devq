/* The signature is local to the account. Never persist the command, directory,
   source file names, arguments, executable name, or the environment. */
static unsigned char salt[32];
static Pattern patterns[MAXP];
static int nPatterns;
static bool changed;
static unsigned learnedRuns;
static struct {
  char name[96];
  double mib, cpu;
} hints[64];
static int nHints;

static uint64_t tag(const void *text, size_t len) {
  unsigned char digest[32];
  uint64_t v;
  CCHmac(kCCHmacAlgSHA256, salt, sizeof(salt), text, len, digest);
  memcpy(&v, digest, sizeof(v));
  return v ? v : 1;
}
/* A task after "run" is part of the workload identity. It may be a private
   package script, so only mix its keyed digest into the local signature.
   Unknown option layouts cannot safely identify a task by position. */
static bool task_switch(const char *arg) {
  return IS(arg, "--silent", "--bun", "--no-env-file", "--if-present");
}
// These runtimes accept both direct subcommands and "run <task>".
// This describes argument layout only. No role is inferred from the name.
static bool task_runtime(const char *exe) { return IS(exe, "bun", "bun.native", "deno"); }
static int run_index(const char *exe, int ac, char **av) {
  if (!task_runtime(exe)) return 0;
  int i = 1;
  while (i < ac && task_switch(av[i])) i++;
  return i < ac && EQ(av[i], "run") ? i : 0;
}
static const char *run_task(int verb, int ac, char **av) {
  int i = verb + 1;
  while (i < ac && task_switch(av[i])) i++;
  if (i < ac && EQ(av[i], "--")) i++;
  return i < ac && *av[i] && av[i][0] != '-' ? av[i] : NULL;
}
static uint64_t signature(const char *exe, int ac, char **av) {
  /* Only structural tokens. Drop values, IDs, numbers, paths and anything
     following a flag that may be a secret. Hash the result before returning. */
  char shape[768] = {0};
  int verb = run_index(exe, ac, av);
  if (verb) {
    const char *task = run_task(verb, ac, av);
    if (!task) return 0;
    // Separate these keys from the old "run" bucket. Flags and arguments
    // after the task do not participate in the task digest.
    snprintf(shape, sizeof(shape), "task-v2|%s|%016llx", exe, tag(task, strlen(task)));
  } else {
    strlcpy(shape, exe, sizeof(shape));
  }
  for (int i = 1; i < ac && i <= 10; i++) {
    const char *s = av[i];
    if (IS(s, "--", "-c", "-e", "--eval", "--token", "--password", "--secret"))
      break;
    if (*s == '-') {
      char flag[48];
      size_t len = strcspn(s, "=");
      if (len < sizeof(flag)) {
        memcpy(flag, s, len);
        flag[len] = 0;
        strlcat(shape, "|", sizeof(shape));
        strlcat(shape, flag, sizeof(shape));
      }
      continue;
    }
    s = base(s);
    if (!*s || strlen(s) > 72 || (!strchr(s, '.') && i > 1) || isdigit((unsigned char)*s))
      continue;
    if (strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") != strlen(s))
      continue;
    strlcat(shape, "/", sizeof(shape));
    strlcat(shape, s, sizeof(shape));
  }
  uint64_t key = tag(shape, strlen(shape));
  memset_s(shape, sizeof(shape), 0, sizeof(shape));
  return key;
}
/* Bind the shape to the directory at discovery, including across renames.
   Missing metadata must never turn into a shared, account-wide prediction. */
static uint64_t local_key(pid_t pid, uint64_t shape) {
  if (!shape) return 0;
  struct proc_vnodepathinfo info;
  if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &info, sizeof(info)) != sizeof(info))
    return 0;
  const struct vinfo_stat *dir = &info.pvi_cdir.vip_vi.vi_stat;
  if (!dir->vst_ino)
    return 0;
  uint64_t scope[] = {shape, dir->vst_dev, dir->vst_ino};
  return tag(scope, sizeof(scope));
}
static Pattern *pattern(uint64_t key) {
  if (!key) return NULL;
  for (int i = 0; i < nPatterns; i++)
    if (patterns[i].key == key)
      return patterns + i;
  return NULL;
}
static void load_rules(void) {
  nHints = 0;
  FILE *f = fopen("profiles", "r");
  if (!f)
    return;
  char line[256], name[96];
  double mem, cpu;
  while (nHints < (int)COUNT(hints) && fgets(line, sizeof(line), f)) {
    if (line[0] == '#' || sscanf(line, "%95s %lf %lf", name, &mem, &cpu) != 3)
      continue;
    if (!(mem >= 0 && mem < 1e7 && cpu >= 0 && cpu < 1024))
      continue;
    strlcpy(hints[nHints].name, name, sizeof(hints[nHints].name));
    hints[nHints].mib = mem;
    hints[nHints++].cpu = cpu;
  }
  fclose(f);
}
static bool load_learning(void) {
  FILE *f = fopen("key", "rb");
  if (f) {
    bool ok = fread(salt, 1, sizeof(salt), f) == sizeof(salt);
    fclose(f);
    if (!ok)
      return false;
  } else {
    if (errno != ENOENT)
      return false;
    arc4random_buf(salt, sizeof(salt));
    if (!dry) {
      f = fopen("key.new", "wb");
      if (!f)
        return false;
      bool ok = fwrite(salt, 1, sizeof(salt), f) == sizeof(salt);
      if (fclose(f) || !ok || rename("key.new", "key"))
        return false;
    }
  }
  load_rules();
  nPatterns = 0;
  f = fopen("patterns", "r");
  if (!f)
    return errno == ENOENT;
  char line[256];
  long long t = time(NULL);
  Pattern r;
  while (nPatterns < MAXP && fgets(line, sizeof(line), f)) {
    if (sscanf(line, "%llx %u %lf %lf %lf %lld", &r.key, &r.runs, &r.mem, &r.cpu, &r.seconds,
               &r.last) != 6)
      continue;
    if (r.key && r.runs && r.cpu >= 0 && r.cpu <= 1024 && r.mem >= 0 && r.mem < 1e7 &&
        r.seconds > 0 && r.seconds <= 86400 && r.last >= t - 30 * 86400 && r.last <= t + 60)
      patterns[nPatterns++] = r;
  }
  fclose(f);
  return true;
}
static void save_learning(void) {
  if (dry || !changed)
    return;
  FILE *f = fopen("patterns.new", "w");
  if (!f)
    return;
  for (int i = 0; i < nPatterns; i++) {
    Pattern r = patterns[i];
    fprintf(f, "%016llx %u %.3f %.4f %.3f %lld\n", r.key, r.runs, r.mem, r.cpu, r.seconds, r.last);
  }
  int err = ferror(f);
  if (!fclose(f) && !err && !rename("patterns.new", "patterns"))
    changed = false;
}
static bool expensive(double mem, double cpu) { return mem >= ramMiB / 64.0 || cpu >= .5; }
static void predict(Job *j) {
  j->predictionRevision = learnedRuns;
  Pattern *r = pattern(j->key);
  if (r) {
    j->seeded = false;
    j->estimateMem = r->mem;
    j->estimateCPU = r->cpu;
    j->learned = true;
    return;
  }
  for (int i = 0; i < nHints; i++)
    if (EQ(hints[i].name, j->exe)) {
      j->seeded = true;
      j->estimateMem = hints[i].mib;
      j->estimateCPU = hints[i].cpu;
      return;
    }
}
/* React to new peaks immediately, age past outliers over lighter runs. */
static void learn(uint64_t key, double mem, double cpu, double elapsed) {
  Pattern *r = pattern(key);
  if (!r) {
    if (nPatterns < MAXP)
      r = &patterns[nPatterns++];
    else {
      r = patterns;
      for (int i = 1; i < MAXP; i++)
        if (patterns[i].last < r->last)
          r = &patterns[i];
    }
    *r = (Pattern){.key = key};
  }
  r->mem = fmax(mem, .8 * r->mem + .2 * mem);
  r->cpu = fmax(cpu, .8 * r->cpu + .2 * cpu);
  r->seconds = r->runs ? .7 * r->seconds + .3 * elapsed : elapsed;
  r->runs++;
  r->last = time(NULL);
  learnedRuns++;
  changed = true;
}
static void finish(Job *j) {
  if (dry || !j->learnable || j->held || !j->key || !j->last ||
      j->last - j->started - j->paused < OBSERVE || !j->active)
    return;
  double elapsed = j->last - j->started - j->paused;
  if (elapsed > 3600 || (!j->granted && (j->wasParent || j->guarded)))
    return;
  /* Remember what the wrapped command needed, including a small one, so its
     next run asks for the right amount before it starts. */
  if (j->commandKey)
    learn(j->commandKey, j->peakMem, j->peakCPU, elapsed);
  if (j->sharedKey)
    learn(j->sharedKey, j->peakMem, j->peakCPU, elapsed);
  if (!pattern(j->key) && !expensive(j->peakMem, j->peakCPU))
    return;
  learn(j->key, j->peakMem, j->peakCPU, elapsed);
}
