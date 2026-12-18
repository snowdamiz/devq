/* The menu owns credentials, HTTPS and deduplication. No network dependency
   in the scheduler. The private inbox overlaps polls to capture short jobs. */
typedef struct {
  uint64_t key;
  double last, mem, cpu;
  const char *tool, *verb;
  bool parent;
} JevSample;
typedef struct {
  uint64_t key;
  long long until;
  char kind;
} JevHint;
static JevSample samples[MAXJ];
static JevHint advice[MAXP];
static int sampleCount, adviceCount;
static ino_t adviceFile;
static unsigned long jevForecasts, jevDelays;

static const char *tool_label(const char *exe) {
  static const char *const tools[] = {
      "bun", "node", "deno", "tsgo", "tsc", "go", "cargo", "rustc", "javac", "java", "gradle",
      "swift", "swiftc", "swift-frontend", "xcodebuild", "clang", "clang++", "ld", "git", "cmake",
      "python", "python3", "pytest", "ruby", "rspec", "dotnet", "esbuild", "vite", "webpack",
      "eslint", "biome", "ffmpeg", "gcc", "g++", "zig", "docker", "wasm-opt"};
  if (EQ(exe, "bun.native"))
    return "bun";
  for (size_t i = 0; i < COUNT(tools); i++)
    if (EQ(exe, tools[i]))
      return tools[i];
  return "other";
}

static void observe_shape(uint64_t key, const char *tool, const char *verb, double mem, double cpu,
                          bool parent) {
  if (!key)
    return;
  int i = 0;
  while (i < sampleCount && samples[i].key != key)
    i++;
  if (i == MAXJ)
    return;
  JevSample *s = samples + i;
  if (i == sampleCount) {
    sampleCount++;
    *s = (JevSample){.key = key, .tool = tool, .verb = verb};
  }
  s->last = now;
  s->mem = fmax(s->mem, mem);
  s->cpu = fmax(s->cpu, cpu);
  s->parent |= parent;
}

static void publish_samples(void) {
  FILE *f = fopen("jev-inbox.new", "w");
  if (!f)
    return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample s = samples[i];
    fprintf(f, "%016llx %s %s %.0f %.0f %d\n", s.key, s.tool, s.verb ? s.verb : "unknown",
            ceil(s.mem / 32) * 32, ceil(s.cpu * 4) * 25, s.parent);
  }
  bool ok = !ferror(f);
  if (!fclose(f) && ok)
    rename("jev-inbox.new", "jev-inbox");
}

static int hint_order(const void *a, const void *b) {
  uint64_t x = ((const JevHint *)a)->key, y = ((const JevHint *)b)->key;
  return (x > y) - (x < y);
}
static void read_advice(void) {
  struct stat st;
  if (lstat("jev-hints", &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
      st.st_size > MAXP * 64) {
    adviceCount = adviceFile = 0;
    return;
  }
  if (st.st_ino == adviceFile)
    return;
  adviceCount = 0;
  FILE *f = fopen("jev-hints", "r");
  if (!f)
    return;
  char line[80], extra;
  long long t = time(NULL);
  while (adviceCount < MAXP && fgets(line, sizeof(line), f)) {
    JevHint h;
    if (sscanf(line, "%16llx %c %lld %c", &h.key, &h.kind, &h.until, &extra) == 3 &&
        h.key && (h.kind == 'm' || h.kind == 'c' || h.kind == 'M' || h.kind == 'C') &&
        h.until > t && h.until <= t + 30 * 86400)
      advice[adviceCount++] = h;
  }
  if (ferror(f))
    adviceCount = 0;
  else
    adviceFile = st.st_ino;
  fclose(f);
  qsort(advice, adviceCount, sizeof(*advice), hint_order);
}

/* Suggestions can only add a small reservation after normal observation.
   They cannot make a job parkable, skip a ticket or permanently block it. */
static char suggestion(const Job *j, long long t) {
  if (!adviceCount || !j->material || j->observing || j->seeded || !j->eligible ||
      j->guarded || j->priorityOnly || j->child || j->pending ||
      (!j->active && j->adviceSince > 0 && now - j->adviceSince >= 4) ||
      (j->active && now - j->admitted >= 4))
    return 0;
  JevHint key = {.key = j->jevKey};
  const JevHint *h = bsearch(&key, advice, adviceCount, sizeof(*advice), hint_order);
  if (!h || h->until <= t)
    return 0;
  // Local predictions are floors. A majority choice below 85% needs a
  // matching measurement here or in a completed run of this exact pattern.
  double cpu = fmax(j->peakCPU, j->learned ? j->estimateCPU : 0);
  double mem = fmax(j->peakMem, j->learned ? j->estimateMem : 0);
  if (h->kind == 'C')
    return cpu >= .5 ? 'c' : 0;
  if (h->kind == 'M')
    return mem >= ramMiB / 128 ? 'm' : 0;
  return h->kind;
}
static void record_jev(Job *j, bool changed, bool delayed) {
  if (changed && !j->jevApplied) {
    j->jevApplied = true;
    jevForecasts++;
  }
  if (delayed && !j->jevDelayed) {
    j->jevDelayed = true;
    jevDelays++;
  }
}
static void jev_tick(Meter m) {
  static double published = -10;
  static bool enabled;
  bool on = !access("jev-enabled", F_OK);
  if (!on && !enabled)
    return;
  enabled = on;
  if (!on) {
    for (int i = 0; i < nj; i++)
      jobs[i].advice = 0;
    sampleCount = adviceCount = adviceFile = 0;
    unlink("jev-inbox");
    return;
  }
  if (now - published >= 1) {
    read_advice();
    for (int i = sampleCount - 1; i >= 0; i--)
      if (now - samples[i].last > 5)
        samples[i] = samples[--sampleCount];
  }
  long long t = time(NULL);
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    /* A local prediction is never a Jev cache hit. Include light, existing,
       profiled, held and already learned jobs, even in manual mode. */
    observe_shape(j->jevKey, tool_label(j->exe), j->operation, j->peakMem, j->peakCPU, j->wasParent);
    j->advice = m.manual ? 0 : suggestion(j, t);
  }
  for (int i = 0; i < nBrowsers; i++) {
    BrowserTree *b = browsers + i;
    observe_shape(tag(b->name, strlen(b->name)), "browser", "headless", b->mem, b->cpu, true);
  }
  if (now - published >= 1) {
    publish_samples();
    published = now;
  }
}
