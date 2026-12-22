/* Cooperative admission. The browser launcher waits on a private stream before
   creating a browser. Closing the stream cancels the request. No signal, slot
   file, or suspended process is involved. */
#include <sys/socket.h>
#include <sys/un.h>

static const struct sockaddr_un endpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "browser.sock"};
static const struct sockaddr_un gitEndpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "git.sock"};
static int listener = -1, gitListener = -1;
static Job launches[SOMAXCONN];
static int nLaunches;
static double lastLaunch = -1e8;
static uint64_t nextTicket;
static Job *line[MAXJ + SOMAXCONN];
static int nWaiting;

static int by_ticket(const void *a, const void *b) {
  const Job *x = *(Job *const *)a, *y = *(Job *const *)b;
  return (x->ticket > y->ticket) - (x->ticket < y->ticket);
}

static int launch_socket(const struct sockaddr_un *address) {
  struct stat st;
  if (!lstat(address->sun_path, &st) &&
      (!S_ISSOCK(st.st_mode) || st.st_uid != getuid() || unlink(address->sun_path)))
    return -1;
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return -1;
  if (!fcntl(fd, F_SETFL, O_NONBLOCK) &&
      !bind(fd, (const struct sockaddr *)address, sizeof(*address)) && !listen(fd, SOMAXCONN))
    return fd;
  close(fd);
  return -1;
}

static bool still_waiting(Job *j) {
  char data;
  struct proc_bsdinfo b;
  return recv(j->stream, &data, 1, MSG_PEEK) == -1 && errno == EAGAIN &&
         info(j->pid, &b) && birthof(&b) == j->birth;
}

static void accept_launches(void) {
  int keep = 0;
  for (int i = 0; i < nLaunches; i++) {
    Job *j = launches + i;
    if (j->stream < 0)
      continue;
    if (still_waiting(j))
      launches[keep++] = *j;
    else
      close(j->stream);
  }
  nLaunches = keep;
  /* Merge the two streams by arrival within this scan. Preserve acceptance
     order on each socket, and every previously issued ticket. */
  int first = keep;
  for (int i = 0; i < 32 && nLaunches < SOMAXCONN && nLaunches + nj < MAXJ; i++) {
    bool git = i >= 16;
    int source = git ? gitListener : listener;
    int fd = source >= 0 ? accept(source, NULL, NULL) : -1;
    if (fd < 0) {
      if (git)
        break;
      i = 15;
      continue;
    }
    pid_t pid;
    socklen_t len = sizeof(pid);
    struct proc_bsdinfo b;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) ||
        getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) || !info(pid, &b)) {
      close(fd);
      continue;
    }
    Job request = {.pid = pid, .ppid = b.pbi_ppid, .birth = birthof(&b), .launch = true,
                   .key = git ? 0 : launcher_key(b.pbi_ppid),
                   .stream = fd, .queued = now, .gitLaunch = git};
    strlcpy(request.exe, git ? "Git launch" : "Browser launch", sizeof(request.exe));
    int pos = nLaunches++;
    while (git && pos > first && !launches[pos - 1].gitLaunch &&
           launches[pos - 1].birth > request.birth) {
      launches[pos] = launches[pos - 1];
      pos--;
    }
    launches[pos] = request;
  }
}

/* A heartbeat bounds how long a client can wait on a wedged controller. */
static bool notify_launch(Job *j) {
  unsigned char reply = j->delay;
  if (reply != READY && j->position && now - j->last < 2)
    return true;
  bool sent = send(j->stream, &reply, 1, MSG_NOSIGNAL) == 1;
  j->last = now;
  if (!sent || reply == READY) {
    close(j->stream);
    j->stream = -1;
  }
  return sent;
}

static int await_launch(const char *state, bool git) {
  pid_t parent = getppid();
  const struct sockaddr_un *address = git ? &gitEndpoint : &endpoint;
  const char *label = git ? "Git" : "Browser";
  int cwd = open(".", O_RDONLY | O_DIRECTORY);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  struct timeval timeout = {.tv_sec = 7};
  bool connected = cwd >= 0 && fd >= 0 && !chdir(state) &&
                   !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) &&
                   !connect(fd, (const struct sockaddr *)address, sizeof(*address));
  int error = errno;
  if (cwd >= 0) {
    if (fchdir(cwd))
      return 3;
    close(cwd);
  }
  if (!connected) {
    if (fd >= 0)
      close(fd);
    /* Preserve run's normal offline behavior. Never start after a lost
       connection once a request was submitted. */
    if (git && (error == ENOENT || error == ECONNREFUSED))
      return 0;
    fprintf(stderr, "[DevQ] Cannot request %s admission. Check devq status.\n", label);
    return 3;
  }
  unsigned char reason;
  double next = 0;
  while (recv(fd, &reason, 1, 0) == 1 && reason < REASONS) {
    if (getppid() != parent)
      break;
    if (reason == READY) {
      close(fd);
      if (next)
        fprintf(stderr, "[DevQ] %s launch admitted.\n", label);
      return 0;
    }
    if (mono() >= next) {
      fprintf(stderr, "[DevQ] %s launch waiting (%s). Keep this command. Check devq why %d.\n",
              label, reasons[reason], getpid());
      next = mono() + 20;
    }
  }
  close(fd);
  fprintf(stderr, "[DevQ] %s admission interrupted. Check devq status.\n", label);
  return 3;
}
