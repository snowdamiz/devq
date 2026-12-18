/* Only fixed, categorical context goes to the menu. Process identity,
   credentials and all scheduling inputs stay on this Mac. */
typedef struct {
  uint64_t key;
  double last;
  const char *tool, *operation, *parent, *launch, *origin, *behavior, *ancestor, *entry;
  bool batch;
  unsigned evidence;
} JevSample;
typedef struct {
  uint64_t key;
  long long until;
  char kind;
  int score;
} JevRole;
static JevSample samples[MAXJ];
static JevRole roles[MAXP];
static int sampleCount, roleCount, jevMissed, jevProtected;
static unsigned long jevQueued, jevExcluded;
static struct {
  unsigned long matches, agree, evidence, confidence, promotions;
} jevDecisions;
static ino_t roleFile;
static bool jevEnabled, jevApply, jevPublishing;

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

static int role_order(const void *a, const void *b) {
  uint64_t x = ((const JevRole *)a)->key, y = ((const JevRole *)b)->key;
  return (x > y) - (x < y);
}
static void read_roles(void) {
  struct stat st;
  if (lstat("jev-roles-v3", &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
      st.st_size > MAXP * 64) {
    roleCount = roleFile = 0;
    return;
  }
  if (st.st_ino == roleFile)
    return;
  roleCount = 0;
  roleFile = 0;
  FILE *f = fopen("jev-roles-v3", "r");
  if (!f)
    return;
  char line[80], extra;
  long long t = time(NULL);
  while (roleCount < MAXP && fgets(line, sizeof(line), f)) {
    JevRole h;
    if (strspn(line, "0123456789abcdef") == 16 && line[16] == ' ' && strchr(line, '\n') &&
        sscanf(line, "%16llx %c %4d %lld %c", &h.key, &h.kind, &h.score, &h.until, &extra) == 4 &&
        h.key && h.score >= 700 && h.score <= 1000 && strchr("bawispo", h.kind) && h.until > t && h.until <= t + 30 * 86400)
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
static bool compiler_tool(const char *name) {
  return IS(name, "tsgo", "tsc", "rustc", "javac", "swiftc", "swift-frontend", "clang",
            "clang++", "ld", "gcc", "g++", "wasm-opt", "esbuild", "pytest", "rspec", "eslint");
}
static bool build_action(const char *op) {
  return IS(op, "build", "test", "check", "compile", "lint", "bundle", "typecheck", "link");
}
static bool ambiguous(const Job *j) {
  if (!j->key || !j->completeArgs || !j->operation || !j->origin || !j->launchScope ||
      j->testRunner || j->terminalObserve || EQ(j->exe, "git") || protected_name(j->exe))
    return false;
  /* A compiler is unambiguous under an agent, but the same tool launched
     by an unfamiliar service has no trusted batch ancestry. */
  if (j->launchScope != BATCH)
    return true;
  return !compiler_tool(j->exe) && !(build_action(j->operation) && !EQ(tool_label(j->exe), "other"));
}
static const char *parent_label(const char *n) {
  if (sponsor(n)) return "agent";
  if (shell(n)) return "shell";
  if (IS(n, "devqd", "devqd-lab")) return "wrapper";
  if (IS(n, "npm", "npx", "yarn", "pnpm", "make", "ninja", "cargo", "xcodebuild") ||
      compiler_tool(n)) return "builder";
  if (IS(n, "node", "bun", "bun.native", "deno", "python", "python3", "ruby", "java"))
    return "runtime";
  return "other";
}
static const char *launch_label(const Job *j) {
  if (j->terminalParent) return j->terminalWrapped ? "wrapper" : "agent-terminal";
  if (j->launchScope == INDIRECT) return "indirect";
  if (j->launchScope == REVIEW) return "service";
  const char *label = "runner";
  pid_t pp = j->ppid;
  for (int depth = 0; pp > 1 && depth < 48; depth++) {
#ifdef LAB
    // The test driver is the sandbox root. Its own devq run invocation
    // is outside the fixture, unlike a wrapper launched inside it.
    if (pp == getppid()) break;
#endif
    struct kinfo_proc *p = lookup(pp);
    if (!p) break;
    const char *n = p->kp_proc.p_comm;
    if (sponsor(n)) return "agent";
    if (IS(n, "devqd", "devqd-lab")) return "wrapper";
    if (shell(n)) label = "shell";
    if (p->kp_eproc.e_flag & EPROC_SLEADER) break;
    pp = p->kp_eproc.e_ppid;
  }
  return label;
}
// Look above the immediate parent for a task runner, even across
// intermediate shells. Stop at a session boundary or missing metadata.
static const char *ancestor_label(struct kinfo_proc *p) {
  for (int i = 0; p && i < 6 && !(p->kp_eproc.e_flag & EPROC_SLEADER); i++) {
    p = lookup(p->kp_eproc.e_ppid);
    if (!p) break;
    const char *label = parent_label(p->kp_proc.p_comm);
    if (!IS(label, "other", "shell")) return label;
  }
  return "other";
}
static JevSample context_for(const Job *j, const char *behavior) {
  struct kinfo_proc *parent = lookup(j->ppid);
  JevSample s = {.tool = tool_label(j->exe), .operation = j->operation,
                 .parent = parent ? parent_label(parent->kp_proc.p_comm) : "other",
                 .ancestor = ancestor_label(parent), .entry = j->entry ? j->entry : "unknown",
                 .launch = launch_label(j), .origin = j->origin, .behavior = behavior,
                 .last = now, .batch = j->launchScope == BATCH};
  // Count independent signal families once each. A script name, runtime
  // or ancestor by itself is never permission to pause a process.
  if (EQ(behavior, "leaf") && !IS(s.entry, "language-service", "browser-tool")) {
    s.evidence = (compiler_tool(j->exe) || build_action(s.operation) ||
                  IS(s.entry, "type-checker", "test-runner", "code-quality")) +
                 IS(s.origin, "project", "toolchain") + EQ(s.parent, "builder");
  }
  char identity[256];
  int n = snprintf(identity, sizeof(identity), "v3 %016llx %016llx %s %s %s %s %s %s %s %s",
                   j->key, j->image, s.tool, s.operation, s.parent, s.launch, s.origin,
                   behavior, s.ancestor, s.entry);
  if (n > 0 && (size_t)n < sizeof(identity))
    s.key = tag(identity, (size_t)n);
  return s;
}
static void remember(JevSample s) {
  if (!s.key || EQ(s.launch, "wrapper")) return;
  int i = 0;
  while (i < sampleCount && samples[i].key != s.key) i++;
  if (i == MAXJ) return;
  if (i == sampleCount) sampleCount++;
  samples[i] = s;
}
enum RoleChange { UNCHANGED, PROTECT, PROMOTE };
static enum RoleChange compare_role(JevSample s, JevRole r) {
  if (!r.kind || r.score < 700 || r.score > 1000 || EQ(s.launch, "wrapper")) return UNCHANGED;
  if (!s.batch && s.evidence && (r.kind == 'b' || r.kind == 'w')) {
    // A service has no batch ancestry. Require corroboration even for
    // a very confident answer. Never infer a service from a filename.
    if (EQ(s.launch, "service"))
      return s.evidence >= 2 && r.score >= 950 ? PROMOTE : UNCHANGED;
    return r.score >= (s.evidence >= 2 ? 750 : 900) ? PROMOTE : UNCHANGED;
  }
  // Only opt out of batch control. Browser pre-launch stays local.
  if (s.batch && EQ(s.behavior, "leaf") && strchr("asipo", r.kind)) {
    bool corroborated = EQ(s.entry, "language-service") || EQ(s.entry, "browser-tool");
    return r.score >= (corroborated ? 700 : 850) ? PROTECT : UNCHANGED;
  }
  return UNCHANGED;
}
/* Count exact cached matches once on fresh launches, never on the
   periodic suggestions feed or a subsequent safety recheck. */
static enum RoleChange assess_role(JevSample s, JevRole role) {
  if (!role.kind || EQ(s.launch, "wrapper")) return UNCHANGED;
  jevDecisions.matches++;
  enum RoleChange change = compare_role(s, role);
  if (change == PROMOTE) jevDecisions.promotions++;
  if (change != UNCHANGED) return change;
  bool worker = role.kind == 'w' || role.kind == 'b';
  if (worker == s.batch) {
    jevDecisions.agree++;
  } else {
    // Would perfect confidence change this decision under the same rules?
    role.score = 1000;
    if (compare_role(s, role) == UNCHANGED) jevDecisions.evidence++;
    else jevDecisions.confidence++;
  }
  return UNCHANGED;
}
/* Called only on first discovery. An in-flight API answer cannot park a
   running process. Absence, uncertainty and manual mode preserve local rules. */
static bool jev_discover(Job *j, bool hasChildren) {
  bool review = j->launchScope == REVIEW;
  if (!jevEnabled || !ambiguous(j) || (!review && !jevApply)) return !review;
  JevSample s = context_for(j, hasChildren ? "children" : connected(j->pid) ? "network" : "leaf");
  if (review && jevPublishing && (s.evidence || !EQ(s.tool, "other") || EQ(s.ancestor, "builder")))
    remember(s);
  if (!jevApply || j->guarded || !j->learnable) return !review;
  enum RoleChange change = assess_role(s, role_for(s.key));
  if (change == PROMOTE) {
    j->rolePromoted = j->eligible = true;
    j->priorityOnly = false;
    j->roleKey = s.key;
    return true;
  }
  if (change == PROTECT && !review) {
    j->roleProtect = true;
    j->roleKey = s.key;
  }
  return !review;
}
static bool valid_promotion(const Job *j) {
  if (!jevApply || !ambiguous(j) || scope(j->pid) != j->launchScope) return false;
  JevSample s = context_for(j, "leaf");
  return s.key == j->roleKey && compare_role(s, role_for(s.key)) == PROMOTE;
}
// Called after the normal observation, child, connection and session
// checks. Count an exclusion only when it changes local eligibility.
static void jev_protect(Job *j) {
  if (!j->roleProtect || !j->material || j->observing) return;
  j->roleProtect = false;
  if (!jevApply || !j->eligible || j->active || j->guarded || j->priorityOnly ||
      j->child || j->held || j->wasParent) return;
  JevSample s = context_for(j, "leaf");
  if (s.key != j->roleKey || compare_role(s, role_for(s.key)) != PROTECT) return;
  j->guarded = j->priorityOnly = true;
  j->eligible = j->learnable = false;
  jevExcluded++;
}
static void jev_refresh(Meter m) {
  static double published = -10;
  jevEnabled = !access("jev-enabled", F_OK);
  jevApply = jevEnabled && !m.manual && !access("jev-apply-v3", F_OK);
  jevPublishing = jevEnabled && now - published >= 1;
  if (!jevEnabled) {
    if (published >= 0) unlink("jev-inbox-v3");
    published = -10;
    sampleCount = roleCount = roleFile = 0;
    jevMissed = jevProtected = 0;
  } else if (jevPublishing) {
    published = now;
    read_roles();
    for (int i = sampleCount - 1; i >= 0; i--)
      if (now - samples[i].last > 5)
        samples[i] = samples[--sampleCount];
  }
}
static void jev_publish(void) {
  if (!jevPublishing) return;
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (!ambiguous(j) || (!j->material && !expensive(j->peakMem, j->peakCPU))) continue;
    remember(context_for(j, j->wasParent ? "children" : connected(j->pid) ? "network" : "leaf"));
  }
  jevMissed = jevProtected = 0;
  FILE *f = fopen("jev-inbox-v3.new", "w");
  if (!f) return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample s = samples[i];
    enum RoleChange change = compare_role(s, role_for(s.key));
    jevMissed += change == PROMOTE;
    jevProtected += change == PROTECT && s.batch;
    fprintf(f, "%016llx %s %s %s %s %s %s %s %s\n", s.key, s.tool, s.operation, s.parent,
            s.launch, s.origin, s.behavior, s.ancestor, s.entry);
  }
  bool ok = !ferror(f);
  if (!fclose(f) && ok)
    rename("jev-inbox-v3.new", "jev-inbox-v3");
}
