static struct kinfo_proc *procs;
static unsigned count;
static int pidmap[100000];
static uint64_t birthof(struct proc_bsdinfo *b) {
  return b->pbi_start_tvsec * 1000000ULL + b->pbi_start_tvusec;
}
static bool info(pid_t p, struct proc_bsdinfo *b) {
  return p > 1 && proc_pidinfo(p, PROC_PIDTBSDINFO, 0, b, sizeof(*b)) == (int)sizeof(*b) &&
         b->pbi_uid == getuid() && b->pbi_ruid == getuid() && b->pbi_status != SZOMB;
}
static bool same(const Job *j, struct proc_bsdinfo *b) {
  char path[PROC_PIDPATHINFO_MAXSIZE];
  return info(j->pid, b) && birthof(b) == j->birth &&
         proc_pidpath(j->pid, path, sizeof(path)) > 0 && tag(path, strlen(path)) == j->image;
}
static int snapshot(void) {
  int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_UID, (int)getuid()};
  size_t bytes = 0;
  if (sysctl(mib, 4, NULL, &bytes, NULL, 0))
    return -1;
  bytes += sizeof(struct kinfo_proc) * 512;
  struct kinfo_proc *p = realloc(procs, bytes);
  if (!p)
    return -1;
  procs = p;
  if (sysctl(mib, 4, procs, &bytes, NULL, 0))
    return -1;
  count = (unsigned)(bytes / sizeof(*procs));
  memset(pidmap, 0, sizeof(pidmap));
  for (unsigned i = 0; i < count; i++) {
    unsigned pid = procs[i].kp_proc.p_pid;
    if (pid < COUNT(pidmap))
      pidmap[pid] = i + 1;
  }
  return 0;
}
static struct kinfo_proc *lookup(unsigned pid) {
  return pid < COUNT(pidmap) && pidmap[pid] ? &procs[pidmap[pid] - 1] : NULL;
}
static char roots[64][96];
static int nroots;
static void load_roots(void) {
  nroots = 0;
  FILE *f = fopen("agents", "r");
  if (!f)
    return;
  char line[128], name[96];
  while (nroots < 64 && fgets(line, sizeof(line), f))
    if (line[0] != '#' && sscanf(line, "%95s", name) == 1)
      strlcpy(roots[nroots++], name, sizeof(roots[0]));
  fclose(f);
}
/* Roles only establish boundaries and exclusions. They never decide cost. */
static bool shell(const char *n) {
  return IS(n, "sh", "zsh", "bash", "fish", "dash", "ksh", "nu", "pwsh", "csh", "tcsh");
}
static bool sponsor(const char *n) {
  for (int i = 0; i < nroots; i++)
    if (EQ(roots[i], n))
      return true;
  return IS(n, "claude", "codex", "t3", "antigravity", "agent-host", "opencode", "gemini",
            "cursor-agent", "codex-cli", "aider", "amp", "goose", "grok", "devq-agent",
            "claude-code", "agent", "codex-app-server");
}
/* Only explicit command shells can confer batch ownership. Recognize
   hook scripts separately for accounting and npm's rewritten process
   title only for its narrow noninteractive type-check invocation. */
enum Launcher { UNKNOWN_PARENT, COMMAND_SHELL, HOOK_SHELL, NPM_CHECK };
static enum Launcher terminal_launcher(pid_t pid) {
  static char buf[1048576];
  int mib[] = {CTL_KERN, KERN_PROCARGS2, pid}, ac = 0;
  size_t len = sizeof(buf);
  if (sysctl(mib, 3, buf, &len, NULL, 0) || len <= sizeof(ac)) return UNKNOWN_PARENT;
  memcpy(&ac, buf, sizeof(ac));
  char *p = buf + sizeof(ac), *end = buf + len;
  while (p < end && *p) p++;
  while (p < end && !*p) p++;
  enum Launcher result = UNKNOWN_PARENT;
  for (int i = 0; i < ac && i < 10 && p < end; i++) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q) break;
    static const char npm[] = "npm exec tsc --noEmit";
    if (!i && !strncmp(p, npm, sizeof(npm) - 1) &&
        q == p + sizeof(npm) - 1 + strspn(p + sizeof(npm) - 1, " ")) {
      result = NPM_CHECK;
      break;
    }
    if (i == 1 && IS(base(p), "pre-push", "pre-commit") && strchr(p, '/')) {
      result = HOOK_SHELL;
      break;
    }
    if (i && IS(p, "-c", "-lc", "-fc", "-ec", "-euc", "-cl")) {
      if (i + 1 < ac && q + 1 < end && q[1] && memchr(q + 1, 0, end - (q + 1)))
        result = COMMAND_SHELL;
      break;
    }
    if (i && !IS(p, "-f", "-l", "-e", "-u", "--noprofile", "--norc")) break;
    p = q + 1;
  }
  memset_s(buf, sizeof(buf), 0, len);
  return result;
}

/* Follow only the foreground group of a dedicated agent session. Bind
   every hop to its lifetime and recheck it before changing priority or
   stopping a leaf. Generic runtime parents permit accounting only, since
   they may own deadlines or live protocols. */
static uint64_t agent_terminal(const struct proc_bsdinfo *b, bool *wrapped, bool *observe) {
  struct proc_bsdinfo cursor = *b, parent;
  char path[PROC_PIDPATHINFO_MAXSIZE];
  uint64_t chain[20];
  bool hook = false, git = false;
  size_t n = 0;
  *wrapped = *observe = false;
  if (!(b->pbi_flags & PROC_FLAG_CONTROLT) || b->e_tpgid != b->pbi_pgid) return 0;
  while (!(cursor.pbi_flags & PROC_FLAG_SLEADER)) {
    if (n >= COUNT(chain) - 1 || !info(cursor.pbi_ppid, &parent) ||
        !(parent.pbi_flags & PROC_FLAG_CONTROLT) ||
        (parent.pbi_flags & (PROC_FLAG_TRACED | PROC_FLAG_INEXIT)) ||
        parent.pbi_pgid != b->pbi_pgid || parent.e_tdev != b->e_tdev ||
        parent.e_tpgid != b->e_tpgid || proc_pidpath(parent.pbi_pid, path, sizeof(path)) <= 0)
      return 0;
    const char *name = base(path);
    if (shell(name)) {
      enum Launcher kind = terminal_launcher(parent.pbi_pid);
      if (kind == HOOK_SHELL) hook = true;
      else if (kind != COMMAND_SHELL) return 0;
    } else if (EQ(name, "git")) {
      git = *observe = true;
    } else if (IS(name, "devqd", "devqd-lab")) {
      char self[PROC_PIDPATHINFO_MAXSIZE];
      if (proc_pidpath(getpid(), self, sizeof(self)) <= 0 || !EQ(path, self)) return 0;
      *wrapped = true;
    } else if (IS(name, "node", "bun", "bun.native", "npm", "pnpm", "yarn")) {
      // npm exec tsc is a launcher for a finite check. A generic runtime
      // could own a test timeout, so its descendants are accounting only.
      if (!(n == 0 && EQ(name, "node") && EQ(b->pbi_comm, "tsc") &&
            terminal_launcher(parent.pbi_pid) == NPM_CHECK))
        *observe = true;
    } else return 0;
    chain[n++] = birthof(&parent);
    cursor = parent;
  }
  if ((hook && !git) || cursor.pbi_pid != b->pbi_pgid || !info(cursor.pbi_ppid, &parent) ||
      (parent.pbi_flags & (PROC_FLAG_CONTROLT | PROC_FLAG_TRACED | PROC_FLAG_INEXIT)) ||
      proc_pidpath(cursor.pbi_ppid, path, sizeof(path)) <= 0 || !sponsor(base(path)))
    return 0;
  chain[n++] = birthof(&parent);
  return tag(chain, n * sizeof(*chain));
}
static bool protected_name(const char *s) {
  return shell(s) || sponsor(s) ||
         IS(s, "devqd", "devqd-lab", "launchd", "ssh", "sshd", "sudo", "login", "su", "tmux",
            "screen", "node_repl", "browse", "codex-code-mode-host", "git-remote-https",
            "postgres", "redis-server", "docker", "docker-compose", "Dock", "Finder",
            "WindowServer", "Terminal", "taskpolicy", "timeout", "xargs", "caffeinate", "osascript",
            "open", "npm", "npx", "pnpm", "yarn", "make", "ninja") ||
         HAS(s, ".xpc") || HAS(s, "MCP") || HAS(s, "-agent") || HAS(s, "-mcp") || HAS(s, "mcp-") ||
         HAS(s, "-daemon") || HAS(s, "language-server") || HAS(s, "agent-host") ||
         HAS(s, "-server") || HAS(s, "-session") || HAS(s, "-repl");
}
static bool system_path(const char *path) {
  return !strncmp(path, "/System/", 8) || !strncmp(path, "/usr/libexec/", 13) ||
         !strncmp(path, "/usr/sbin/", 10) || !strncmp(path, "/Library/Apple/", 15) ||
         HAS(path, ".xpc/") || HAS(path, "/SimulatorRuntime") || HAS(path, ".simruntime/") ||
         HAS(path, "/CoreSimulator/Devices/") || HAS(path, ".appex/");
}
static bool interactive_args(int ac, char **av) {
  for (int i = 1; i < ac; i++) {
    const char *a = av[i];
    if (IS(a, "--watch", "--watchAll", "-w", "--help", "--version", "--stdio", "--lsp", "--serve",
           "--daemon", "--inspect-brk", "--ui", "--interactive", "--server", "--repl", "--listen",
           "--agent", "--mcp", "--resume", "--session", "--chat", "--agent-mode", "--continue",
           "--remote-debugging-port", "--headless", "--remote-debugging-pipe") ||
        HAS(a, "--watch=") || HAS(a, "--inspect-brk=") || HAS(a, "--session-id") ||
        HAS(a, "--session=") || HAS(a, "--agent=") || HAS(a, "--headless="))
      return true;
    if (i < 4 && (IS(a, "watch", "dev", "server", "serve", "start", "daemon", "app-server", "agent",
                     "chat", "repl", "mcp", "lsp") ||
                  HAS(a, "/claude-code/") || HAS(a, "/@openai/codex/") ||
                  HAS(a, "/agent-device/") || HAS(a, "/expo-device-hub/") ||
                  IS(base(a), "server.js", "server.mjs", "server.ts", "agent.js", "agent.mjs",
                     "cli-agent.js")))
      return true;
  }
  return false;
}
static enum Scope scope(pid_t pid) {
  struct kinfo_proc *self = lookup(pid);
  if (!self)
    return IGNORE;
  pid_t pp = self->kp_eproc.e_ppid;
  bool viaShell = false;
  for (int depth = 0; depth < 48 && pp > 1; depth++) {
    struct kinfo_proc *k = lookup(pp);
    if (!k)
      break;
    const char *n = k->kp_proc.p_comm;
    if (sponsor(n))
      return BATCH;
    if (k->kp_proc.p_flag & P_CONTROLT)
      return IGNORE;
    /* A headless devq run invocation is an explicit batch launch. */
    if (shell(n) || IS(n, "devqd", "devqd-lab"))
      viaShell = true;
    if (k->kp_eproc.e_flag & EPROC_SLEADER)
      break;
    pp = k->kp_eproc.e_ppid;
  }
  /* A noninteractive shell can be used by any new agent. Standalone
     grandchildren of non-GUI tools have weaker provenance. */
  if (viaShell)
    return BATCH;
  struct kinfo_proc *p = lookup(self->kp_eproc.e_ppid);
  if (!p)
    return IGNORE;
  char path[PROC_PIDPATHINFO_MAXSIZE];
  if (proc_pidpath(p->kp_proc.p_pid, path, sizeof(path)) <= 0 || system_path(path) ||
      HAS(path, ".app/"))
    return IGNORE;
  /* An unfamiliar headless runner capturing output looks like a batch
     launcher, even if it never invokes a shell or sets an agent name. */
  struct proc_fdinfo fd[64];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fd, sizeof(fd));
  for (int i = 0; i < bytes / (int)sizeof(*fd); i++)
    if ((fd[i].proc_fd == 1 || fd[i].proc_fd == 2) && fd[i].proc_fdtype == PROX_FDTYPE_PIPE)
      return BATCH;
  // A CLI launched by a user service has no trusted agent ancestry. Only
  // consider a developer tool here, never a GUI, terminal or system parent.
  return p->kp_eproc.e_ppid > 1 ? INDIRECT : REVIEW;
}
/* Only leaf readers can be stopped. A writer, network transfer, hook or
   nested Git helper may already own a lock or be feeding a live protocol. */
enum GitMode { GIT_SKIP, GIT_READER, GIT_BEFORE_EXEC };
static enum GitMode git_mode(int ac, char **av) {
  int i = 1;
  while (i < ac && av[i][0] == '-') {
    const char *opt = av[i++];
    if (IS(opt, "-C", "-c", "--git-dir", "--work-tree"))
      i++;
    else if (!IS(opt, "--no-pager", "--no-optional-locks", "-P") &&
             strncmp(opt, "--git-dir=", 10) && strncmp(opt, "--work-tree=", 12))
      return GIT_SKIP;
  }
  if (i >= ac)
    return GIT_SKIP;
  if (IS(av[i], "fetch", "clone", "push", "gc", "repack", "maintenance", "index-pack", "pack-objects",
         "multi-pack-index", "commit-graph", "fsck"))
    return GIT_BEFORE_EXEC;
  if (!IS(av[i], "log", "rev-list", "grep", "blame", "show", "ls-tree", "shortlog"))
    return GIT_SKIP;
  for (i++; i < ac; i++)
    if (IS(av[i], "--output", "--open-files-in-pager", "--ext-diff", "-O") ||
        !strncmp(av[i], "--output=", 9))
      return GIT_BEFORE_EXEC;
  return GIT_READER;
}
static bool inside_git(pid_t pid) {
  for (int depth = 0; pid > 1 && depth < 48; depth++) {
    struct kinfo_proc *k = lookup(pid);
    if (!k)
      return true;
    const char *name = k->kp_proc.p_comm;
    if (EQ(name, "git") || !strncmp(name, "git-", 4))
      return true;
    if (sponsor(name) || (k->kp_eproc.e_flag & EPROC_SLEADER))
      break;
    pid = k->kp_eproc.e_ppid;
  }
  return false;
}
static bool test_image(const char *name) {
  return IS(name, "bun", "bun.native");
}
static bool test_command(const char *exe, int ac, char **av) {
  if (ac < 2 || !test_image(exe) || !test_image(base(av[0])) || !EQ(av[1], "test") ||
      interactive_args(ac, av))
    return false;
  for (int i = 2; i < ac; i++)
    if (EQ(av[i], "--hot") || !strncmp(av[i], "--inspect", 9))
      return false;
  return true;
}
/* Only fixed labels can cross the optional classifier boundary. */
static const char *script_label(const char *path) {
  const char *name = base(path);
  const char *ext = strrchr(name, '.');
  bool script = ext && IS(ext, ".py", ".rb", ".js", ".ts", ".cjs", ".mjs", ".mts", ".tsx");
  bool package = HAS(path, "/node_modules/") || !strncmp(path, "node_modules/", 13) ||
                 HAS(path, "/site-packages/");
  if (!script && !package) return NULL;
  if (HAS(path, "/vitest/") || HAS(path, "/jest/") || HAS(path, "/@jest/") ||
      HAS(name, ".test.") || HAS(name, ".spec.") || HAS(path, "/__tests__/") ||
      IS(name, "test.js", "test.ts", "pytest", "test.py"))
    return "test-script";
  if (HAS(path, "/typescript/bin/") || HAS(path, "/webpack/") ||
      IS(name, "build.ts", "build.js", "build.mjs", "build.py", "tsc.js", "compile.js"))
    return "build-script";
  if (HAS(path, "/eslint/") || IS(name, "lint.js", "lint.ts", "lint.mjs"))
    return "lint-script";
  if (HAS(path, "/playwright/") || HAS(path, "/puppeteer/")) return "automation-script";
  if (package) return "dependency-script";
  if (HAS(path, "/scripts/") || !strncmp(path, "scripts/", 8) || HAS(path, "/tools/"))
    return "project-script";
  return "script";
}
// Only the entry point of a recognized interpreter can provide this
// additional context. Never inspect script arguments or an option's value.
static const char *runtime_path(int ac, char **av) {
  if (ac < 2 || !IS(base(av[0]), "node", "bun", "bun.native", "python", "python3",
                    "ruby", "deno", "tsx")) return NULL;
  int i = EQ(av[1], "run") ? 2 : 1;
  while (i < ac) {
    if (IS(av[i], "--no-warnings", "--enable-source-maps", "--no-env-file", "-u")) i++;
    else if (EQ(base(av[0]), "node") && IS(av[i], "--import", "--require", "-r", "--loader") &&
             i + 1 < ac && av[i + 1][0] != '-') i += 2;
    else break;
  }
  return i < ac && av[i][0] != '-' ? av[i] : NULL;
}
static bool script_runner(const char *path) {
  if (!path) return false;
  const char *dir = !strncmp(path, "node_modules/", 13) ? path : strstr(path, "/node_modules/");
  if (!dir) return false;
  const char *name = base(path);
  return IS(name, "vite-node", "vite-node.mjs", "tsx", "ts-node") ||
         HAS(path, "node_modules/tsx/") || HAS(path, "node_modules/ts-node/") ||
         HAS(path, "node_modules/vite-node/");
}
/* Narrower than headless discovery. A generic interpreter or a runner
   without an explicit script can open a prompt on the terminal. */
static bool terminal_batch(const char *exe, int ac, char **av) {
  if (ac < 2 || interactive_args(ac, av)) return false;
  if (IS(exe, "tsc", "tsgo") && EQ(base(av[0]), exe) && ac == 2 && EQ(av[1], "--noEmit"))
    return true;
  if (test_command(exe, ac, av)) {
    for (int i = 2; i < ac; i++) {
      const char *arg = av[i];
      if (arg[0] != '-' || IS(arg, "--isolate", "--coverage", "--bail", "--only",
                             "--pass-with-no-tests", "--concurrent", "--randomize")) continue;
      if (IS(arg, "--timeout", "--rerun-each", "--max-concurrency", "--seed")) {
        if (++i == ac) return false;
        arg = av[i];
      } else if (!strncmp(arg, "--timeout=", 10) || !strncmp(arg, "--rerun-each=", 13) ||
                 !strncmp(arg, "--max-concurrency=", 18) || !strncmp(arg, "--seed=", 7)) {
        arg = strchr(arg, '=') + 1;
      } else return false;
      if (!*arg || strspn(arg, "0123456789") != strlen(arg)) return false;
    }
    return true;
  }
  if (!EQ(exe, "node") || !EQ(base(av[0]), "node") || !script_runner(av[1]) ||
      !IS(base(av[1]), "vite-node", "vite-node.mjs", "tsx", "ts-node")) return false;
  if (EQ(av[ac - 1], "--only") || !strncmp(av[ac - 1], "--only=", 7)) ac--;
  int i = 2;
  if (i + 1 < ac && EQ(av[i], "--config") && av[i + 1][0] != '-') i += 2;
  if (i + 1 != ac || av[i][0] == '-') return false;
  const char *file = base(av[i]), *ext = strrchr(file, '.');
  return ext && IS(ext, ".ts", ".js", ".cjs", ".mjs", ".mts", ".tsx") &&
         !IS(file, "server.js", "server.mjs", "server.ts", "agent.js", "agent.mjs") &&
         !HAS(file, "watch.") && !HAS(file, "repl.");
}
static const char *entry_label(const char *path) {
  if (!path) return "unknown";
  const char *name = base(path);
  if (HAS(path, "node_modules/.bin/")) {
    if (IS(name, "vitest", "jest", "mocha", "ava")) return "test-runner";
    if (IS(name, "tsc", "tsgo")) return "type-checker";
    if (IS(name, "eslint", "prettier", "biome")) return "code-quality";
    if (IS(name, "vite", "webpack", "esbuild", "rollup")) return "bundler";
    if (IS(name, "playwright", "puppeteer")) return "browser-tool";
  }
  if (HAS(path, "node_modules/vitest/") || HAS(path, "node_modules/jest/") ||
      HAS(path, "node_modules/@jest/") || HAS(path, "/site-packages/pytest/")) return "test-runner";
  if (HAS(path, "node_modules/typescript/") || HAS(path, "node_modules/tsgo/"))
    return IS(name, "tsserver.js", "tsserver") ? "language-service" : "type-checker";
  if (HAS(path, "node_modules/eslint/") || HAS(path, "node_modules/prettier/")) return "code-quality";
  if (HAS(path, "node_modules/vite/") || HAS(path, "node_modules/webpack/") ||
      HAS(path, "node_modules/esbuild/") || HAS(path, "node_modules/rollup/")) return "bundler";
  if (HAS(path, "node_modules/tinypool/") || HAS(path, "node_modules/piscina/") ||
      HAS(path, "node_modules/jest-worker/")) return "worker-pool";
  if (HAS(path, "node_modules/playwright") || HAS(path, "node_modules/puppeteer"))
    return "browser-tool";
  if (script_runner(path)) return "script-runner";
  if (HAS(path, "/bin/") || !strncmp(path, "bin/", 4)) return "command";
  if (HAS(path, "/dist/") || HAS(path, "/out/")) return "compiled-script";
  if (HAS(path, "/tests/") || !strncmp(path, "tests/", 6)) return "test-suite";
  return "unknown";
}
static const char *operation(int ac, char **av) {
  if (ac < 2)
    return "unknown";
  int verb = run_index(base(av[0]), ac, av);
  if (verb) {
    const char *task = run_task(verb, ac, av);
    // Only public categories cross the classifier boundary.
    if (task) {
      static const char *const actions[] = {"build", "test", "check", "compile", "lint",
                                            "bundle", "typecheck", "format", "link"};
      for (size_t i = 0; i < COUNT(actions); i++)
        if (EQ(task, actions[i])) return actions[i];
    }
    if (verb > 1) return "run";
  }
  const char *path = runtime_path(ac, av);
  if (path) {
    const char *label = script_label(path);
    if (label) return label;
  }
  static const char *const verbs[] = {"build", "test", "check", "compile", "lint", "install",
                                      "fetch", "clone", "run", "bundle", "typecheck", "format", "link"};
  for (size_t i = 0; i < COUNT(verbs); i++)
    if (EQ(av[1], verbs[i]))
      return verbs[i];
  if (IS(av[1], "-e", "--eval", "-c") || (ac > 2 && EQ(av[2], "--eval")))
    return "evaluate";
  if (ac > 2 && EQ(av[1], "-m"))
    return IS(av[2], "pytest", "unittest") ? "test" : "module";
  return "unknown";
}
static bool identify(Job *j, const char *path, bool browser) {
  static char buf[1048576];
  char *av[48];
  int n = 0, ac = 0;
  int mib[] = {CTL_KERN, KERN_PROCARGS2, j->pid};
  size_t len = sizeof(buf);
  if (sysctl(mib, 3, buf, &len, NULL, 0) || len <= sizeof(int))
    return false;
  memcpy(&n, buf, sizeof(n));
  char *p = buf + sizeof(int), *end = buf + len;
  while (p < end && *p)
    p++;
  while (p < end && !*p)
    p++;
  bool automated = IS(base(path), "headless_shell", "chrome-headless-shell");
  bool helper = false;
  while (p < end && ac < n) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q)
      break;
    if (browser && ac > 0) {
      if (IS(p, "-headless", "--headless", "--remote-debugging-pipe") ||
          !strncmp(p, "--headless=", 11))
        automated = true;
      if (!strncmp(p, "--type=", 7) || EQ(p, "-contentproc"))
        helper = true;
    }
    if (ac < (int)COUNT(av))
      av[ac] = p;
    ac++;
    p = q + 1;
  }
  if (browser) {
    memset_s(buf, sizeof(buf), 0, len);
    return ac > 0 && automated && !helper;
  }
  bool complete = ac == n && ac <= (int)COUNT(av);
  if (ac > (int)COUNT(av))
    ac = (int)COUNT(av);
  bool ok = ac > 0 && !interactive_args(ac, av) && !protected_name(base(av[0]));
  if (ok && j->terminalParent) {
    if (!complete) ok = false;
    else if (!terminal_batch(j->exe, ac, av)) {
      // Charge a build helper without giving it terminal control privileges.
      const char *entry = runtime_path(ac, av);
      const char *label = entry ? script_label(entry) : NULL;
      ok = (EQ(j->exe, "node") && label && !script_runner(entry) &&
            !IS(entry_label(entry), "language-service", "browser-tool")) ||
           (test_image(j->exe) && ac > 1 && IS(av[1], "lint", "check", "build", "run")) ||
           IS(j->exe, "esbuild", "tsc", "tsgo", "rustc", "clang", "clang++", "ffmpeg");
      j->terminalObserve = true;
    }
  }
  j->testRunner = test_command(j->exe, ac, av);
  j->detachedTest = complete && j->testRunner;
  if (EQ(j->exe, "git")) {
    enum GitMode mode = git_mode(ac, av);
    ok = ok && mode != GIT_SKIP && EQ(base(av[0]), "git");
    j->gitReader = complete && mode == GIT_READER;
  }
  if (ok) {
    j->image = tag(path, strlen(path));
    uint64_t shape = signature(j->exe, ac, av);
    j->key = local_key(j->pid, shape);
    j->operation = operation(ac, av);
    j->entry = entry_label(runtime_path(ac, av));
    j->completeArgs = complete;
    j->origin = HAS(path, "/node_modules/") || HAS(path, "/.venv/") ||
                        HAS(path, "/target/debug/") || HAS(path, "/target/release/") ||
                        HAS(path, "/.build/") ? "project" :
                HAS(path, "/Toolchains/") || HAS(path, "/CommandLineTools/") ||
                        HAS(path, "/.rustup/") || HAS(path, "/.cargo/bin/") ? "toolchain" :
                HAS(path, "/Homebrew/") || HAS(path, "/homebrew/") ||
                        HAS(path, "/Cellar/") ? "package" : "standalone";
  }
  memset_s(buf, sizeof(buf), 0, len);
  return ok;
}
static bool connected(pid_t pid) {
  struct proc_fdinfo fd[256];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fd, sizeof(fd));
  if (bytes <= 0 || bytes >= (int)sizeof(fd))
    return true;
  for (int i = 0; i < bytes / (int)sizeof(*fd); i++)
    if (fd[i].proc_fdtype == PROX_FDTYPE_SOCKET && fd[i].proc_fd > 2)
      return true;
  return false;
}
static int cmp(const void *a, const void *b) {
  const Job *x = a, *y = b;
  if (x->birth != y->birth)
    return x->birth < y->birth ? -1 : 1;
  return x->pid - y->pid;
}
static Job *find(Job *arr, int n, pid_t pid) {
  for (int i = 0; i < n; i++)
    if (arr[i].pid == pid)
      return &arr[i];
  return NULL;
}

#ifdef LAB
static bool in_lab(pid_t pid) {
  /* Reparented fixtures have no ancestry. Restrict these to this exact
     sandbox's own bin/bun executable, even with concurrent labs. */
  struct kinfo_proc *self = lookup(pid);
  if (self && self->kp_eproc.e_ppid == 1 && test_image(self->kp_proc.p_comm)) {
    char cwd[PATH_MAX], path[PROC_PIDPATHINFO_MAXSIZE];
    return getcwd(cwd, sizeof(cwd)) && HAS(cwd, "/devq-sandbox-") &&
           proc_pidpath(pid, path, sizeof(path)) > 0 && !strncmp(path, cwd, strlen(cwd)) &&
           EQ(path + strlen(cwd), "/bin/bun");
  }
  for (int depth = 0; pid > 1 && depth < 9; depth++) {
    struct kinfo_proc *p = lookup(pid);
    if (!p)
      return false;
    pid = p->kp_eproc.e_ppid;
    if (pid == getppid())
      return true;
  }
  return false;
}
#endif
