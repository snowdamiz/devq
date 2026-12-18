/* Only fixed, categorical context goes to the menu. Process identity,
   credentials and all scheduling inputs stay on this Mac. */
typedef struct {
  uint64_t key;
  double last;
  const char *tool, *operation, *parent, *launch, *origin, *behavior;
  bool batch, evidence;
} JevSample;
typedef struct {
  uint64_t key;
  long long until;
  char kind;
} JevRole;
static JevSample samples[MAXJ];
static JevRole roles[MAXP];
static int sampleCount, roleCount, jevMissed, jevProtected;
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
  if (lstat("jev-roles", &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
      st.st_size > MAXP * 64) {
    roleCount = roleFile = 0;
    return;
  }
  if (st.st_ino == roleFile)
    return;
  roleCount = 0;
  roleFile = 0;
  FILE *f = fopen("jev-roles", "r");
  if (!f)
    return;
  char line[80], extra;
  long long t = time(NULL);
  while (roleCount < MAXP && fgets(line, sizeof(line), f)) {
    JevRole h;
    if (strspn(line, "0123456789abcdef") == 16 && line[16] == ' ' && strchr(line, '\n') &&
        sscanf(line, "%16llx %c %lld %c", &h.key, &h.kind, &h.until, &extra) == 3 &&
        h.key && strchr("bawispou", h.kind) && h.until > t && h.until <= t + 30 * 86400)
      roles[roleCount++] = h;
  }
  if (ferror(f))
    roleCount = 0;
  else
    roleFile = st.st_ino;
  fclose(f);
  qsort(roles, roleCount, sizeof(*roles), role_order);
}
static char role_for(uint64_t key) {
  JevRole query = {.key = key};
  const JevRole *r = bsearch(&query, roles, roleCount, sizeof(*roles), role_order);
  return r && r->until > time(NULL) ? r->kind : 0;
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
      j->testRunner || EQ(j->exe, "git") || protected_name(j->exe))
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
  if (j->launchScope == INDIRECT) return "indirect";
  if (j->launchScope == REVIEW) return "service";
  const char *label = "runner";
  pid_t pp = j->ppid;
  for (int depth = 0; pp > 1 && depth < 48; depth++) {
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
static JevSample context_for(const Job *j, const char *behavior) {
  struct kinfo_proc *parent = lookup(j->ppid);
  JevSample s = {.tool = tool_label(j->exe), .operation = j->operation,
                 .parent = parent ? parent_label(parent->kp_proc.p_comm) : "other",
                 .launch = launch_label(j), .origin = j->origin, .behavior = behavior,
                 .last = now, .batch = j->launchScope == BATCH};
  s.evidence = EQ(behavior, "leaf") && (compiler_tool(j->exe) || build_action(s.operation) ||
               IS(s.origin, "project", "toolchain") || EQ(s.parent, "builder"));
  char identity[256];
  int n = snprintf(identity, sizeof(identity), "%016llx %016llx %s %s %s %s %s %s",
                   j->key, j->image, s.tool, s.operation, s.parent, s.launch, s.origin, behavior);
  if (n > 0 && (size_t)n < sizeof(identity))
    s.key = tag(identity, (size_t)n);
  return s;
}
static void remember(JevSample s) {
  if (!s.key) return;
  int i = 0;
  while (i < sampleCount && samples[i].key != s.key) i++;
  if (i == MAXJ) return;
  if (i == sampleCount) sampleCount++;
  samples[i] = s;
}
enum RoleChange { UNCHANGED, PROTECT, PROMOTE };
static enum RoleChange compare_role(JevSample s, char kind) {
  if (!kind) return UNCHANGED;
  if (!s.batch && s.evidence && (kind == 'b' || kind == 'w')) return PROMOTE;
  // Automated browsers use the dedicated tree and pre-launch gates only.
  if (strchr("asipo", kind)) return PROTECT;
  return UNCHANGED;
}
/* Called only on first discovery. An in-flight API answer cannot park a
   running process. Absence, uncertainty and manual mode preserve local rules. */
static bool jev_discover(Job *j, bool hasChildren) {
  bool review = j->launchScope == REVIEW;
  if (!jevEnabled || !ambiguous(j) || (!review && !jevApply)) return !review;
  JevSample s = context_for(j, hasChildren ? "children" : connected(j->pid) ? "network" : "leaf");
  if (review && jevPublishing && (s.evidence || !EQ(s.tool, "other")))
    remember(s);
  if (!jevApply || j->guarded || !j->learnable) return !review;
  enum RoleChange change = compare_role(s, role_for(s.key));
  if (change == PROMOTE) {
    j->rolePromoted = j->eligible = true;
    j->priorityOnly = false;
    j->roleKey = s.key;
    return true;
  }
  if (change == PROTECT && !review) {
    j->guarded = j->priorityOnly = true;
    j->eligible = j->learnable = false;
  }
  return !review;
}
static bool valid_promotion(const Job *j) {
  if (!jevApply || !ambiguous(j) || scope(j->pid) != j->launchScope) return false;
  JevSample s = context_for(j, "leaf");
  return s.key == j->roleKey && compare_role(s, role_for(s.key)) == PROMOTE;
}
static void jev_refresh(Meter m) {
  static double published = -10;
  jevEnabled = !access("jev-enabled", F_OK);
  jevApply = jevEnabled && !m.manual && !access("jev-apply-v2", F_OK);
  jevPublishing = jevEnabled && now - published >= 1;
  if (!jevEnabled) {
    if (published >= 0) unlink("jev-purpose-inbox");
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
  FILE *f = fopen("jev-purpose-inbox.new", "w");
  if (!f) return;
  for (int i = 0; i < sampleCount; i++) {
    JevSample s = samples[i];
    enum RoleChange change = compare_role(s, role_for(s.key));
    jevMissed += change == PROMOTE;
    jevProtected += change == PROTECT && s.batch;
    fprintf(f, "%016llx %s %s %s %s %s %s\n", s.key, s.tool, s.operation, s.parent,
            s.launch, s.origin, s.behavior);
  }
  bool ok = !ferror(f);
  if (!fclose(f) && ok)
    rename("jev-purpose-inbox.new", "jev-purpose-inbox");
}
