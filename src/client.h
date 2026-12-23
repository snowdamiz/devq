/* One short-lived, private snapshot. No program names or arguments.
   The control journal remains independent of these read-only notices. */
static void publish_waits(void) {
  static double last;
  static bool pending;
  int n = nWaiting;
  if (!n && !pending && last && now - last < 2)
    return;
  struct proc_bsdinfo owner;
  if (!info(getpid(), &owner))
    return;
  /* Clients need a recent stamp, not a rewrite on every scan. */
  static char *shown;
  char *text = NULL;
  size_t size = 0;
  FILE *f = open_memstream(&text, &size);
  if (!f)
    return;
  for (int i = 0; i < n; i++) {
    Job *j = line[i];
    fprintf(f, "%d %llu %.6f %d %d\n", j->pid, j->birth, j->queued, j->position, shown_delay(j));
  }
  /* Existing wrappers ignore this suffix and still verify stopped workers. */
  for (int i = 0; i < n; i++)
    if (line[i]->launch)
      fprintf(f, "browser %d\n", i + 1);
  bool failed = ferror(f);
  if (fclose(f) || failed || (shown && last && now - last < 2 && EQ(shown, text))) {
    free(text);
    return;
  }
  f = fopen("waiting.new", "w");
  if (f)
    fprintf(f, "v1 %d %llu %.6f %d\n%s", getpid(), birthof(&owner), now, n, text);
  failed = !f || ferror(f);
  if ((f && fclose(f)) || failed || rename("waiting.new", "waiting")) {
    free(text);
    return;
  }
  free(shown);
  shown = text;
  pending = n > 0;
  last = now;
}
typedef struct {
  int pid, position, reason;
  bool launch;
  uint64_t birth;
  double since;
} Notice;
static Notice notices[MAXJ + MAXL];
static bool in_tree(int pid, int root) {
  if (!root)
    return true;
  for (int depth = 0; depth < 96 && pid > 1; depth++) {
    if (pid == root)
      return true;
    struct proc_bsdinfo b;
    if (!info(pid, &b))
      return false;
    pid = (int)b.pbi_ppid;
  }
  return false;
}
static bool live_owner(pid_t owner, uint64_t birth, double stamp) {
  struct proc_bsdinfo b;
  double age = mono() - stamp;
  return age >= -.01 && age < 7 && info(owner, &b) && birthof(&b) == birth;
}

/* Read and validate the same open file, even if the writer publishes a newer one. */
static int show_status(void) {
  FILE *f = fopen("status", "r");
  struct stat st;
  int owner;
  uint64_t birth;
  double stamp;
  if (f && !fstat(fileno(f), &st) && fabs(difftime(time(NULL), st.st_mtime)) < 7 &&
      fscanf(f, "DevQ 2  [%d %llu %lf]", &owner, &birth, &stamp) == 3 &&
      live_owner(owner, birth, stamp)) {
    fputs("DevQ 2", stdout);
    char line[1024];
    while (fgets(line, sizeof(line), f))
      fputs(line, stdout);
    bool ok = !ferror(f);
    fclose(f);
    return ok ? 0 : 3;
  }
  if (f)
    fclose(f);
  puts("DevQ status unavailable. No fresh report from a live controller. Recheck devq why.");
  return 3;
}

static int read_waits(const char *path, int root) {
  FILE *f = fopen(path, "r");
  if (!f)
    return -1;
  int count = 0, owner, total;
  uint64_t birth;
  double stamp;
  if (fscanf(f, "v1 %d %llu %lf %d", &owner, &birth, &stamp, &total) != 4 ||
      total < 0 || total > (int)COUNT(notices) || !live_owner(owner, birth, stamp))
    goto invalid;
  for (int i = 0; i < total; i++) {
    Notice a = {0};
    if (fscanf(f, "%d %llu %lf %d %d", &a.pid, &a.birth, &a.since, &a.position, &a.reason) != 5 ||
        a.pid <= 1 || a.reason <= READY || a.reason >= REASONS || a.position != i + 1 ||
        !(a.since > 0 && a.since <= stamp))
      goto invalid;
    notices[i] = a;
  }
  int pos;
  while (fscanf(f, " browser %d", &pos) == 1) {
    if (pos < 1 || pos > total || notices[pos - 1].launch)
      goto invalid;
    notices[pos - 1].launch = true;
  }
  if (!feof(f) || ferror(f))
    goto invalid;
  /* A process cannot move into another tree. Check each stranger once, not
     on every poll of every wrapper. The queue order rarely changes. */
  static struct {
    int pid;
    uint64_t birth;
  } strangers[2][COUNT(notices)];
  static int known, side, checkedRoot;
  if (checkedRoot != root)
    known = 0;
  checkedRoot = root;
  int next = 0, cursor = 0;
  for (int i = 0; i < total; i++) {
    Notice a = notices[i];
    int k = cursor;
    while (k < known && (strangers[side][k].pid != a.pid || strangers[side][k].birth != a.birth)) k++;
    bool stranger = k < known;
    if (stranger)
      cursor = k + 1;
    if (stranger || !in_tree(a.pid, root)) {
      strangers[!side][next].pid = a.pid;
      strangers[!side][next++].birth = a.birth;
      continue;
    }
    enum HoldState state = process_state(a.pid, a.birth);
    if (state == GONE || (!a.launch && state == RUNNING))
      continue;
    if (state == UNVERIFIED || a.reason == RELEASE_PENDING)
      goto invalid;
    notices[count++] = a;
  }
  side = !side;
  known = next;
  fclose(f);
  return count;
invalid:
  fclose(f);
  return -1;
}
static void show_waits(int n, bool json, int root) {
  const char *state = n < 0 ? "unknown" : n ? "waiting" : "clear";
  if (json)
    printf("{\"state\":\"%s\",\"root_pid\":%d,\"workers\":[", state, root);
  else if (n < 0)
    puts("DevQ cannot verify the queue or a pending release. Check devq status.");
  else if (!n)
    puts(root ? "DevQ has no confirmed hold for this PID or its descendants."
              : "DevQ has no confirmed holds.");
  if (n > 0 && !json && !root)
    puts("Account-wide holds. Check devq why PID on your own command before attributing a delay.");
  for (int i = 0; i < n; i++) {
    Notice a = notices[i];
    double elapsed = fmax(0, mono() - a.since);
    if (json)
      printf("%s{\"pid\":%d,\"position\":%d,\"wait_seconds\":%.2f,\"reason\":\"%s\"}", i ? "," : "",
             a.pid, a.position, elapsed, reasons[a.reason]);
    else
      printf("PID %d waiting %.1fs at #%d (%s). DevQ will resume it. Keep the original job and "
             "avoid duplicate launches.\n",
             a.pid, elapsed, a.position, reasons[a.reason]);
  }
  if (json)
    puts("]}");
}

/* Only the wrapper reports on stderr, never the controller. Keep its child
   unmodified, including working directory, process group and file descriptors. */
static volatile sig_atomic_t cancel_signal;
static void requested_cancel(int sig) { cancel_signal = sig; }
/* Snapshot descendants while the immediate child is still ours. Deliver a
   caller's cancellation from leaves to root, without signalling shared groups. */
typedef struct {
  pid_t pid;
  uint64_t birth;
  int depth;
} Child;
static Child cancelling[MAXJ];
static int cancellingCount;

static void cancel_tree(pid_t child, int sig) {
  pid_t group = getpgid(child);
  int maxDepth = 0;
  bool partial = snapshot() != 0;
  if (!partial) {
    for (unsigned i = 0; i < count; i++) {
      pid_t pid = procs[i].kp_proc.p_pid, parent = procs[i].kp_eproc.e_ppid;
      int depth = 1;
      while (parent > 1 && parent != child && depth < 96) {
        struct kinfo_proc *p = lookup(parent);
        if (!p)
          break;
        parent = p->kp_eproc.e_ppid;
        depth++;
      }
      if (parent != child)
        continue;
      struct proc_bsdinfo b;
      if (!info(pid, &b) || cancellingCount >= MAXJ) {
        partial = true;
        continue;
      }
      cancelling[cancellingCount++] = (Child){pid, birthof(&b), depth};
      if (depth > maxDepth)
        maxDepth = depth;
    }
  }
  for (int depth = maxDepth; depth; depth--) {
    for (int i = 0; i < cancellingCount; i++) {
      Child c = cancelling[i];
      struct proc_bsdinfo b;
      if (c.depth == depth && group > 1 && getpgid(c.pid) == group && in_tree(c.pid, child) &&
          info(c.pid, &b) && birthof(&b) == c.birth && !(b.pbi_flags & PROC_FLAG_TRACED))
        kill(c.pid, sig);
    }
  }
  kill(child, sig);
  if (partial)
    fprintf(stderr, "[DevQ] Could not verify every descendant. Check for surviving work before retrying.\n");
}

static void check_cancelled(void) {
  double deadline = mono() + 1.5;
  while (cancellingCount) {
    int left = 0;
    for (int i = 0; i < cancellingCount; i++) {
      Child c = cancelling[i];
      if (process_state(c.pid, c.birth) != GONE)
        cancelling[left++] = c;
    }
    cancellingCount = left;
    if (!left)
      break;
    if (mono() >= deadline) {
      fprintf(stderr, "[DevQ] Cancellation incomplete. Check PID %d for surviving work. Do not retry.\n",
              cancelling[0].pid);
      break;
    }
    usleep(30000);
  }
}

static int run_command(const char *path, char **cmd) {
  sigset_t forwarding, saved;
  sigemptyset(&forwarding);
  sigaddset(&forwarding, SIGTERM);
  sigaddset(&forwarding, SIGINT);
  sigaddset(&forwarding, SIGHUP);
  sigaddset(&forwarding, SIGQUIT);
  if (sigprocmask(SIG_BLOCK, &forwarding, &saved))
    return 125;
  pid_t child = fork();
  if (child < 0) {
    perror("devq fork");
    return 125;
  }
  if (!child) {
    sigprocmask(SIG_SETMASK, &saved, NULL);
    execvp(cmd[0], cmd);
    int err = errno;
    perror("devq exec");
    _exit(err == ENOENT ? 127 : 126);
  }
  signal(SIGINT, requested_cancel);
  signal(SIGTERM, requested_cancel);
  signal(SIGHUP, requested_cancel);
  signal(SIGQUIT, requested_cancel);
  signal(SIGPIPE, SIG_IGN);
  sigprocmask(SIG_SETMASK, &saved, NULL);
  close(STDIN_FILENO);
  close(STDOUT_FILENO);
  int kq = kqueue();
  struct kevent ev;
  EV_SET(&ev, child, EVFILT_PROC, EV_ADD | EV_ONESHOT, NOTE_EXIT, 0, NULL);
  if (kq >= 0 && kevent(kq, &ev, 1, NULL, 0, NULL) < 0) {
    close(kq);
    kq = -1;
  }
  int status;
  double next = 0, started = 0;
  bool reported = false, unavailable = false;
  Notice announced = {0};
  while (1) {
    pid_t result = waitpid(child, &status, WNOHANG);
    if (result == child)
      break;
    if (result < 0) {
      if (errno == EINTR)
        continue;
      return 125;
    }
    if (cancel_signal) {
      int sig = cancel_signal;
      cancel_signal = 0;
      cancel_tree(child, sig);
    }
    int n = read_waits(path, child);
    double t = mono();
    if (n < 0 && reported && !unavailable) {
      fprintf(stderr,
              "[DevQ] Queue data unavailable. Recheck devq why %d before drawing "
              "conclusions. Keep the original command.\n",
              child);
      fflush(stderr);
      unavailable = true;
    }
    if (n > 0 && (!reported || unavailable || t >= next || announced.pid != notices[0].pid ||
                  announced.birth != notices[0].birth)) {
      Notice a = notices[0];
      if (!reported)
        started = a.since;
      announced = a;
      unavailable = false;
      fprintf(stderr,
              "[DevQ] PID %d queued #%d for %.1fs (%s). Automatic resume. Keep waiting and do not "
              "retry.\n",
              a.pid, a.position, fmax(0, t - a.since), reasons[a.reason]);
      fflush(stderr);
      next = t + 20;
      reported = true;
    } else if (!n && reported) {
      fprintf(stderr, "[DevQ] Queue hold cleared after %.1fs. Following the original command.\n",
              t - started);
      fflush(stderr);
      reported = false;
      unavailable = false;
    }
    /* The child's exit and a cancellation both end this wait early. */
    struct timespec pause = {.tv_nsec = 400000000};
    if (kq < 0)
      nanosleep(&pause, NULL);
    else
      kevent(kq, NULL, 0, &ev, 1, &pause);
  }
  check_cancelled();
  if (reported)
    fprintf(stderr, "[DevQ] Command ended after a queue hold. Check its exit status.\n");
  if (WIFSIGNALED(status)) {
    int sig = WTERMSIG(status);
    signal(sig, SIG_DFL);
    raise(sig);
    return 128 + sig;
  }
  return WEXITSTATUS(status);
}
static int client_main(const char *state, int argc, char **argv) {
  char path[PATH_MAX];
  if (snprintf(path, sizeof(path), "%s/waiting", state) >= (int)sizeof(path))
    return 2;
  if (EQ(argv[0], "wait")) {
    if (argc == 2 && EQ(argv[1], "browser"))
      return await_admission(state, BROWSER_LAUNCH);
    if (argc == 2 && IS(argv[1], "--help", "-h")) {
      puts("devq wait browser\nWait for one launch. Start the browser only on exit 0.");
      return 0;
    }
    fprintf(stderr, "Usage: devq wait browser\n");
    return 2;
  }
  if (argc == 1 && EQ(argv[0], "status"))
    return show_status();
  if (argc >= 2 && IS(argv[1], "-h", "--help")) {
    if (EQ(argv[0], "run"))
      puts("devq run [--expedite] -- COMMAND [ARGS...]\n"
           "Run the command once. DevQ reports queue holds and releases on stderr.\n"
           "Recognized tests, builds and heavy Git commands wait before they start.\n"
           "A hold resumes automatically. External deadlines keep running.\n"
           "--expedite puts the command and everything it starts ahead of all other jobs.\n"
           "Keep it for urgent repairs. Critical memory pressure and heat still hold it.\n"
           "Example: devq run -- make test");
    else
      puts("devq why [--json] [PID]\n"
           "Use your command's local process ID, never a tool session ID.\n"
           "Omit PID to list holds across this account. Match the worker to your command.\n"
           "A clear result does not prove progress. Unknown data returns exit code 3.");
    return 0;
  }
  if (EQ(argv[0], "run")) {
    /* The daemon reads --expedite from this process, so it is not forwarded. */
    int offset = argc > 1 && EQ(argv[1], "--expedite") ? 2 : 1;
    if (argc > offset && EQ(argv[offset], "--"))
      offset++;
    else if (argc > offset && argv[offset][0] == '-')
      goto usage;
    if (argc > offset) {
      char **cmd = argv + offset;
      if (EQ(base(cmd[0]), "git") && git_mode(argc - offset, cmd) != GIT_SKIP &&
          !interactive_args(argc - offset, cmd) && !snapshot() && !inside_git(getppid())) {
        int result = await_admission(state, GIT_LAUNCH);
        if (result)
          return result;
      } else if (heavy_command(argc - offset, cmd, 0)) {
        int result = await_admission(state, RUN_LAUNCH);
        if (result)
          return result;
      }
      return run_command(path, cmd);
    }
  }
  if (EQ(argv[0], "why")) {
    bool json = false;
    int root = 0;
    for (int i = 1; i < argc; i++) {
      if (EQ(argv[i], "--json")) {
        json = true;
        continue;
      }
      char *end;
      long pid = strtol(argv[i], &end, 10);
      if (root || *end || pid <= 1 || pid > INT_MAX)
        goto usage;
      root = (int)pid;
    }
    /* Check both ends of the read. An exited process, an inaccessible one
       or a PID recycled mid-query cannot establish a clear queue. */
    struct proc_bsdinfo before = {0}, after;
    bool exists = !root || info(root, &before);
    int n = exists ? read_waits(path, root) : -1;
    if (root && (!exists || !info(root, &after) || birthof(&before) != birthof(&after))) {
      if (json)
        printf("{\"state\":\"unknown\",\"root_pid\":%d,\"workers\":[],"
               "\"reason\":\"pid_unavailable\"}\n",
               root);
      else
        printf("DevQ cannot verify PID %d. It may have exited or be inaccessible. "
               "Check the local PID, not a tool session ID. Run devq why to list holds.\n",
               root);
      return 3;
    }
    show_waits(n, json, root);
    return n < 0 ? 3 : 0;
  }
usage:
  fprintf(stderr, "Usage: devq why [--json] [PID] | devq run [--expedite] -- command [args...]\n"
                  "PID must be a local process ID, never a tool session ID.\n");
  return 2;
}
