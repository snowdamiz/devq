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
   hook scripts separately to avoid interrupting a running Git transfer. */
enum Launcher { UNKNOWN_PARENT, COMMAND_SHELL, HOOK_SHELL };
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
   stopping a leaf. Git transfers and test deadlines remain protected. */
static bool protected_name(const char *s);
static bool system_path(const char *path);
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
    } else if (protected_name(name) || system_path(path) || HAS(path, ".app/")) {
      *observe = true;
    }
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
    if (IS(a, "--hot", "--inspect", "--watch", "--watchAll", "-w", "--help", "--version", "--stdio", "--lsp", "--serve",
           "--daemon", "--inspect-brk", "--ui", "--interactive", "--server", "--repl", "--listen",
           "--agent", "--mcp", "--resume", "--session", "--chat", "--agent-mode", "--continue",
           "--remote-debugging-port", "--headless", "--remote-debugging-pipe") ||
        HAS(a, "--inspect=") || HAS(a, "--watch=") || HAS(a, "--inspect-brk=") || HAS(a, "--session-id") ||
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
// This reads launch metadata locally. The only output used by the Jev
// cache is a keyed digest. Arguments are never put into the inbox.
// Command structure for Jev. This parser never assigns a role. Only take
// names from entry-point positions, never from arbitrary option values.
typedef struct {
  char launcher[64], script[96], task[64], options[128], package[64];
  bool persistent;
} LaunchFacts;
static bool simple_name(const char *s, size_t capacity) {
  return isalpha((unsigned char)*s) && strlen(s) < capacity &&
         strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == strlen(s);
}
// Resolve the innermost package owning a module. Omit directories,
// scope names and nested package-manager version or store identifiers.
static void module_owner(LaunchFacts *f, const char *path) {
  const char *segment = "node_modules/", *owner = NULL;
  for (const char *p = path; (p = strstr(p, segment)); p += strlen(segment))
    if (p == path || p[-1] == '/') owner = p + strlen(segment);
  if (!owner) return;
  if (*owner == '@') {
    const char *slash = strchr(owner, '/');
    if (!slash) return;
    owner = slash + 1;
  }
  size_t size = strcspn(owner, "/");
  if (owner[size] && size && size < sizeof(f->package)) {
    char name[64] = {0};
    memcpy(name, owner, size);
    if (simple_name(name, sizeof(name))) strlcpy(f->package, name, sizeof(f->package));
  }
}
static void launch_facts(LaunchFacts *f, const char *exe, int ac, char **av) {
  if (ac < 2) return;
  int i = 1;
  const char *bin = "node_modules/.bin/";
  const char *at = strstr(av[i], bin);
  if (at && (at == av[i] || at[-1] == '/') && !strpbrk(av[i], "=:") && av[i][0] != '-' &&
      simple_name(at + strlen(bin), sizeof(f->launcher))) {
    strlcpy(f->launcher, base(av[i]), sizeof(f->launcher));
    i++;
  }
  // Skip known option layouts, keeping the name but never the config path.
  while (i < ac) {
    if (task_switch(av[i]) || !strncmp(av[i], "--config=", 9)) i++;
    else if (EQ(av[i], "--config") && i + 1 < ac) i += 2;
    else break;
  }
  bool verb = i < ac && IS(av[i], "run", "exec", "-m");
  if (verb) i++;
  if (i < ac && av[i][0] != '-' && !strpbrk(av[i], "=:")) {
    const char *name = base(av[i]), *dot = strrchr(name, '.');
    if (dot && simple_name(name, sizeof(f->script)) &&
        IS(dot, ".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".cjs", ".mjs", ".py", ".rb",
           ".php", ".lua", ".sh", ".bash", ".zsh", ".swift", ".pl", ".exs", ".jar", ".go", ".r", ".R"))
      strlcpy(f->script, name, sizeof(f->script));
    else if ((verb || ((f->launcher[0] || task_runtime(exe)) && !strchr(av[i], '.'))) &&
             simple_name(av[i], sizeof(f->task)))
      strlcpy(f->task, av[i], sizeof(f->task));
    if (f->script[0] && !f->launcher[0]) module_owner(f, av[i]);
  }
  if (verb && f->launcher[0] && !f->script[0] && !f->task[0])
    strlcpy(f->task, av[i - 1], sizeof(f->task));
  if (!f->launcher[0] && !f->script[0] && !f->task[0]) return;
  if (f->launcher[0] && f->task[0]) {
    strlcpy(f->package, f->launcher, sizeof(f->package));
    memset(f->launcher, 0, sizeof(f->launcher));
  }
  f->persistent = interactive_args(ac, av);
  for (int k = 1; k < ac; k++) {
    const char *arg = av[k];
    if (IS(arg, "--", "--eval", "-e", "-c")) break;
    if (strncmp(arg, "--", 2)) continue;
    size_t n = strcspn(arg, "=");
    if (n < 3 || n > 40 || n + strlen(f->options) + 2 > sizeof(f->options)) continue;
    char flag[41];
    memcpy(flag, arg, n);
    flag[n] = 0;
    if (!simple_name(flag + 2, sizeof(flag)) || strcasestr(flag, "token") ||
        strcasestr(flag, "key") || strcasestr(flag, "password") || strcasestr(flag, "secret") ||
        strcasestr(flag, "auth")) continue;
    if (f->options[0]) strlcat(f->options, " ", sizeof(f->options));
    strlcat(f->options, flag, sizeof(f->options));
  }
}
// A parent awaiting service heartbeats can time out if its IPC peer is
// stopped. Standard streams alone are common on independent batch jobs.
// This is a control veto only. Jev still decides the role of both processes.
static bool heartbeat_ipc(pid_t pid, int ac, char **av) {
  bool ping = false, service = false;
  for (int i = 1; i < ac && !EQ(av[i], "--"); i++) {
    ping |= EQ(av[i], "--ping");
    service |= EQ(av[i], "--service") || !strncmp(av[i], "--service=", 10);
  }
  if (!ping || !service) return false;
  struct proc_fdinfo fd[64];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fd, sizeof(fd));
  if (bytes <= 0 || bytes >= (int)sizeof(fd)) return true;
  bool input = false, output = false;
  for (int i = 0; i < bytes / (int)sizeof(*fd); i++) {
    if (fd[i].proc_fdtype != PROX_FDTYPE_SOCKET && fd[i].proc_fdtype != PROX_FDTYPE_PIPE) continue;
    input |= fd[i].proc_fd == STDIN_FILENO;
    output |= fd[i].proc_fd == STDOUT_FILENO;
  }
  return input && output;
}
static bool read_arguments(Job *j, const char *path, bool browser, uint64_t *digest, LaunchFacts *facts) {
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
  bool headless = false, pipeMode = false, helper = false, operands = false;
  while (p < end && ac < n) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q)
      break;
    if (browser && ac > 0) {
      if (EQ(p, "--")) operands = true;
      if (!operands) {
        headless |= IS(p, "-headless", "--headless") || !strncmp(p, "--headless=", 11);
        pipeMode |= EQ(p, "--remote-debugging-pipe");
      }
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
    if (!ac || helper || (!headless && !pipeMode)) return false;
    if (facts) {
      // A browser can exceed the 48-argument task limit. Only these two
      // switch names survive the full scan, never values or other arguments.
      if (ac != n) return false;
      const char *options = !headless ? "--remote-debugging-pipe" :
                            pipeMode ? "--headless --remote-debugging-pipe" : "--headless";
      strlcpy(facts->options, options, sizeof(facts->options));
    }
    return true;
  }
  bool complete = ac == n && ac <= (int)COUNT(av);
  if (ac > (int)COUNT(av))
    ac = (int)COUNT(av);
  if (digest) {
    if (facts && complete) launch_facts(facts, base(path), ac, av);
    if (complete && ac > 0) *digest = signature(base(path), ac, av);
    memset_s(buf, sizeof(buf), 0, len);
    return complete && ac > 0;
  }
  bool ok = ac > 0 && !interactive_args(ac, av) && !protected_name(base(av[0]));
  if (j->terminalParent && (!complete || ac < 2)) j->terminalObserve = true;
  j->attachedIPC = heartbeat_ipc(j->pid, ac, av);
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
    j->completeArgs = complete;
  }
  memset_s(buf, sizeof(buf), 0, len);
  return ok;
}
static bool identify(Job *j, const char *path, bool browser) {
  return read_arguments(j, path, browser, NULL, NULL);
}
static bool socket_state(pid_t pid, bool ifUnknown) {
  struct proc_fdinfo fd[256];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fd, sizeof(fd));
  if (bytes <= 0) return ifUnknown;
  if (bytes >= (int)sizeof(fd) && ifUnknown) return true;
  for (int i = 0; i < bytes / (int)sizeof(*fd); i++)
    if (fd[i].proc_fdtype == PROX_FDTYPE_SOCKET && fd[i].proc_fd > 2)
      return true;
  return false;
}
static bool connected(pid_t pid) { return socket_state(pid, true); }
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
