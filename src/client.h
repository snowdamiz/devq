/* One short-lived, private snapshot. No program names or arguments.
   The control journal remains independent of these read-only notices. */
static void publish_waits(void) {
  static double last;
  static bool pending;
  int n = 0;
  for (int i = 0; i < nj; i++)
    if (jobs[i].held)
      n++;
  if (!n && !pending && last && now - last < 2)
    return;
  struct proc_bsdinfo owner;
  if (!info(getpid(), &owner))
    return;
  FILE *f = fopen("waiting.new", "w");
  if (!f)
    return;
  fprintf(f, "v1 %d %llu %.6f %d\n", getpid(), birthof(&owner), now, n);
  for (int i = 0; i < nj; i++) {
    Job *j = jobs + i;
    if (j->held)
      fprintf(f, "%d %llu %.6f %d %d\n", j->pid, j->birth, j->queued, j->position, j->delay);
  }
  bool failed = ferror(f);
  if (fclose(f) || failed || rename("waiting.new", "waiting"))
    return;
  pending = n > 0;
  last = now;
}
typedef struct {
  int pid, position, reason;
  uint64_t birth;
  double since;
} Notice;
static Notice notices[MAXJ];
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
static int read_waits(const char *path, int root) {
  FILE *f = fopen(path, "r");
  if (!f)
    return -1;
  int count = 0, owner, total;
  uint64_t birth;
  double stamp, t = mono();
  struct proc_bsdinfo b;
  if (fscanf(f, "v1 %d %llu %lf %d", &owner, &birth, &stamp, &total) != 4 ||
      !(t - stamp >= -.01 && t - stamp < 7) || total < 0 || total > MAXJ || !info(owner, &b) ||
      birthof(&b) != birth)
    goto invalid;
  for (int i = 0; i < total; i++) {
    Notice a;
    if (fscanf(f, "%d %llu %lf %d %d", &a.pid, &a.birth, &a.since, &a.position, &a.reason) != 5 ||
        a.pid <= 1 || a.reason <= READY || a.reason >= REASONS || a.position != i + 1 ||
        !(a.since > 0 && a.since <= stamp))
      goto invalid;
    if (!info(a.pid, &b) || birthof(&b) != a.birth || b.pbi_status != SSTOP ||
        (b.pbi_flags & PROC_FLAG_TRACED))
      continue;
    if (in_tree(a.pid, root))
      notices[count++] = a;
  }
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
    puts("DevQ has no fresh queue data. Check devq status.");
  else if (!n)
    puts(root ? "DevQ has no confirmed hold for this PID or its descendants."
              : "DevQ has no confirmed holds.");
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
      /* Only forward a caller's request to our own unreaped child. */
      int sig = cancel_signal;
      cancel_signal = 0;
      kill(child, sig);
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
    struct timespec pause = {.tv_nsec = 150000000};
    if (kq < 0)
      nanosleep(&pause, NULL);
    else
      kevent(kq, NULL, 0, &ev, 1, &pause);
  }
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
  if (argc >= 2 && IS(argv[1], "-h", "--help")) {
    if (EQ(argv[0], "run"))
      puts("devq run -- COMMAND [ARGS...]\n"
           "Run the command once. DevQ reports queue holds and releases on stderr.\n"
           "A hold resumes automatically. External deadlines keep running.\n"
           "Example: devq run -- make test");
    else
      puts("devq why [--json] [PID]\n"
           "Use your command's local process ID, never a tool session ID.\n"
           "Omit PID to list holds across this account. Match the worker to your command.\n"
           "A clear result does not prove progress. Unknown data returns exit code 3.");
    return 0;
  }
  if (EQ(argv[0], "run")) {
    if (argc > 1 && argv[1][0] == '-' && !EQ(argv[1], "--"))
      goto usage;
    int offset = argc > 1 && EQ(argv[1], "--") ? 2 : 1;
    if (argc > offset)
      return run_command(path, argv + offset);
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
  fprintf(stderr, "Usage: devq why [--json] [PID] | devq run -- command [args...]\n"
                  "PID must be a local process ID, never a tool session ID.\n");
  return 2;
}
