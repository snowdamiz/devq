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
/* Ownership and safety checks are independent of the cost estimate. */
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
           "--remote-debugging-port", "--headless", "-headless", "--remote-debugging-pipe",
           "-juggler-pipe", "-contentproc") ||
        HAS(a, "--inspect=") || HAS(a, "--watch=") || HAS(a, "--inspect-brk=") || HAS(a, "--session-id") ||
        HAS(a, "--remote-debugging-port=") || HAS(a, "--session=") || HAS(a, "--agent=") || HAS(a, "--headless="))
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
  // Without batch ownership, never park a worker. Ignore direct service children.
  return p->kp_eproc.e_ppid > 1 ? INDIRECT : IGNORE;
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
// A parent awaiting service heartbeats can time out if its IPC peer is
// stopped. Standard streams alone are common on independent batch jobs.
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
typedef struct {
  bool headless, pipe, helper, operands;
} Automation;
static void automation_option(Automation *a, const char *arg) {
  if (a->operands) return;
  if (EQ(arg, "--")) { a->operands = true; return; }
  a->headless |= IS(arg, "-headless", "--headless") || !strncmp(arg, "--headless=", 11);
  a->pipe |= IS(arg, "--remote-debugging-pipe", "-juggler-pipe");
  a->helper |= !strncmp(arg, "--type=", 7) || IS(arg, "--type", "-contentproc");
}
static bool automated_root(Automation a, bool orphan) {
  // After reparenting we lose the launcher. Require two independent signals.
  return !a.helper && (orphan ? a.headless && a.pipe : a.headless || a.pipe);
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
  Automation automation = {0};
  while (p < end && ac < n) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q)
      break;
    if (browser && ac > 0)
      automation_option(&automation, p);
    if (ac < (int)COUNT(av))
      av[ac] = p;
    ac++;
    p = q + 1;
  }
  if (browser) {
    memset_s(buf, sizeof(buf), 0, len);
    return ac > 0 && ac == n && automated_root(automation, j->ppid == 1);
  }
  bool complete = ac == n && ac <= (int)COUNT(av);
  if (ac > (int)COUNT(av))
    ac = (int)COUNT(av);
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
  }
  memset_s(buf, sizeof(buf), 0, len);
  return ok;
}
/* Browser size follows the script that opens it, across checkouts and with
   any arguments. Hash only the runtime and script name. Inline shell
   commands have no stable name and stay unidentified. */
static uint64_t launcher_shape(const char *exe, int ac, char **av) {
  for (int i = 1; i < ac; i++) {
    if (IS(av[i], "-c", "-lc", "-e", "--eval", "-p", "--print"))
      return 0;
    if (av[i][0] == '-')
      continue;
    char shape[512];
    int len = snprintf(shape, sizeof(shape), "browser-v1|%s|%s", exe, base(av[i]));
    uint64_t key = len > 0 && len < (int)sizeof(shape) ? tag(shape, (size_t)len) : 0;
    memset_s(shape, sizeof(shape), 0, sizeof(shape));
    return key;
  }
  return 0;
}
static uint64_t launcher_key(pid_t pid) {
  static char buf[1048576];
  char path[PROC_PIDPATHINFO_MAXSIZE], *av[16];
  int mib[] = {CTL_KERN, KERN_PROCARGS2, pid}, n = 0, ac = 0;
  size_t len = sizeof(buf);
  if (pid <= 1 || proc_pidpath(pid, path, sizeof(path)) <= 0 ||
      sysctl(mib, 3, buf, &len, NULL, 0) || len <= sizeof(int))
    return 0;
  memcpy(&n, buf, sizeof(n));
  char *p = buf + sizeof(int), *end = buf + len;
  while (p < end && *p) p++;
  while (p < end && !*p) p++;
  while (p < end && ac < n && ac < (int)COUNT(av)) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q) break;
    av[ac++] = p;
    p = q + 1;
  }
  uint64_t key = launcher_shape(base(path), ac, av);
  memset_s(buf, sizeof(buf), 0, len);
  return key;
}
static bool connected(pid_t pid) {
  struct proc_fdinfo fd[256];
  int bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fd, sizeof(fd));
  if (bytes <= 0 || bytes >= (int)sizeof(fd)) return true;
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
