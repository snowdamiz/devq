/* Cooperative admission. The browser launcher waits on a private stream before
   creating a browser. Closing the stream cancels the request. No signal, slot
   file, or suspended process is involved. */
#include <sys/socket.h>
#include <sys/un.h>

static const struct sockaddr_un endpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "browser.sock"};
static int listener = -1;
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

static bool listen_for_launches(void) {
  struct stat st;
  if (!lstat(endpoint.sun_path, &st) &&
      (!S_ISSOCK(st.st_mode) || st.st_uid != getuid() || unlink(endpoint.sun_path)))
    return false;
  listener = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listener < 0)
    return false;
  if (!fcntl(listener, F_SETFL, O_NONBLOCK) &&
      !bind(listener, (const struct sockaddr *)&endpoint, sizeof(endpoint)) &&
      !listen(listener, SOMAXCONN))
    return true;
  close(listener);
  listener = -1;
  return false;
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
  if (listener < 0)
    return;
  /* Bound work per scan and keep file descriptors available for recovery. */
  for (int i = 0; i < 16 && nLaunches < SOMAXCONN && nLaunches + nj < MAXJ; i++) {
    int fd = accept(listener, NULL, NULL);
    if (fd < 0)
      break;
    pid_t pid;
    socklen_t len = sizeof(pid);
    struct proc_bsdinfo b;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) ||
        getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) || !info(pid, &b)) {
      close(fd);
      continue;
    }
    launches[nLaunches++] = (Job){.pid = pid, .birth = birthof(&b), .launch = true,
                                  .stream = fd, .queued = now,
                                  .exe = "Browser launch"};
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

static int await_browser(const char *state) {
  pid_t parent = getppid();
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  struct timeval timeout = {.tv_sec = 7};
  if (fd < 0 || chdir(state) ||
      setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
      connect(fd, (const struct sockaddr *)&endpoint, sizeof(endpoint))) {
    perror("[DevQ] Cannot request browser admission. Check devq status");
    return 3;
  }
  unsigned char reason;
  double next = 0;
  while (recv(fd, &reason, 1, 0) == 1 && reason < REASONS) {
    if (getppid() != parent)
      return 3;
    if (reason == READY) {
      if (next)
        fprintf(stderr, "[DevQ] Browser launch admitted.\n");
      return 0;
    }
    if (mono() >= next) {
      fprintf(stderr, "[DevQ] Browser launch waiting (%s). Keep this command. Check devq why %d.\n",
              reasons[reason], getpid());
      next = mono() + 20;
    }
  }
  fprintf(stderr, "[DevQ] Browser admission interrupted. Check devq status.\n");
  return 3;
}
