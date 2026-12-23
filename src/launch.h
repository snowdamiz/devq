/* Cooperative admission. The browser launcher waits on a private stream before
   creating a browser. Closing the stream cancels the request. No signal, slot
   file, or suspended process is involved. */
#include <sys/socket.h>
#include <sys/un.h>

static const struct sockaddr_un endpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "browser.sock"};
static const struct sockaddr_un gitEndpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "git.sock"};
static const struct sockaddr_un runEndpoint = {
    .sun_len = sizeof(struct sockaddr_un), .sun_family = AF_UNIX, .sun_path = "run.sock"};
enum LaunchKind { BROWSER_LAUNCH, GIT_LAUNCH, RUN_LAUNCH, LAUNCH_KINDS };
static const struct sockaddr_un *const endpoints[LAUNCH_KINDS] = {&endpoint, &gitEndpoint, &runEndpoint};
static int listener = -1, gitListener = -1, runListener = -1;
#define MAXL 1024
static Job launches[MAXL];
static int nLaunches;
static double lastLaunch = -1e8;
static uint64_t nextTicket;
/* Load, paging or slow wake-ups shrink the memory budget. When a job would fit
   the full budget, name what shrank it. Scheduling still sees MEMORY. */
static enum Delay shown_delay(const Job *j) {
  return j->delay == MEMORY && j->squeeze ? j->squeeze : j->delay;
}
static Job *line[MAXJ + MAXL];
static int nWaiting;

static int by_ticket(const void *a, const void *b) {
  const Job *x = *(Job *const *)a, *y = *(Job *const *)b;
  if (x->expedited != y->expedited)
    return x->expedited ? -1 : 1;
  if (x->ticket != y->ticket)
    return x->ticket < y->ticket ? -1 : 1;
  /* Workers of one command share its ticket. */
  if (x->birth != y->birth)
    return x->birth < y->birth ? -1 : 1;
  return (x->pid > y->pid) - (x->pid < y->pid);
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

/* Queue places from before a restart. A paused worker or a reconnecting
   command gets its ticket and its original waiting time back. */
typedef struct {
  pid_t pid;
  uint64_t birth, ticket;
  double since;
} Place;
static Place places[MAXJ + MAXL];
static int nPlaces;
static void load_places(void) {
  int owner, total, position, reason;
  uint64_t birth;
  double stamp;
  nPlaces = 0;
  FILE *f = fopen("waiting", "r");
  if (!f)
    return;
  if (fscanf(f, "v1 %d %llu %lf %d", &owner, &birth, &stamp, &total) == 4 &&
      total <= (int)COUNT(places) && stamp <= mono())
    while (nPlaces < total) {
      Place *p = places + nPlaces;
      if (fscanf(f, "%d %llu %lf %d %d", &p->pid, &p->birth, &p->since, &position, &reason) != 5 ||
          position != nPlaces + 1 || !(p->since > 0 && p->since <= stamp))
        break;
      p->ticket = (uint64_t)++nPlaces;
    }
  fclose(f);
  nextTicket = (uint64_t)nPlaces;
}
static void restore_place(Job *j) {
  for (int i = 0; i < nPlaces; i++)
    if (places[i].pid == j->pid && places[i].birth == j->birth) {
      j->ticket = places[i].ticket;
      j->queued = places[i].since;
      return;
    }
}

/* A recognized command waited for its turn once. Its later workers keep that
   place, so a started build finishes before newer work instead of going to the
   back for every compiler. Each worker still has to fit. */
static Place commands[MAXL];
static int nCommands;
static uint64_t command_ticket(pid_t pid) {
  struct proc_bsdinfo b;
  for (int depth = 0; nCommands && pid > 1 && depth < 48 && info(pid, &b); depth++) {
    for (int i = 0; i < nCommands; i++)
      if (commands[i].pid == pid && commands[i].birth == birthof(&b))
        return commands[i].ticket;
    pid = (pid_t)b.pbi_ppid;
  }
  return 0;
}
static void expire_commands(void) {
  int keep = 0;
  struct proc_bsdinfo b;
  for (int i = 0; i < nCommands; i++)
    if (info(commands[i].pid, &b) && birthof(&b) == commands[i].birth)
      commands[keep++] = commands[i];
  nCommands = keep;
}

/* An admitted command has started, but its first heavy worker has not shown
   up yet. Hold its forecast and pass the admission on to that worker, so one
   command never waits twice. The wrapper keeps its PID for the whole run. */
typedef struct {
  pid_t pid;
  uint64_t birth, key, shared;
  double at, mem, cpu;
  bool backfilled, probe, expedited;
} CommandGrant;
#define COMMAND_START 30.
static CommandGrant commandGrants[256];
static int nCommandGrants;
static void grant_command(const Job *j, bool fill, bool probe) {
  if (nCommandGrants < (int)COUNT(commandGrants))
    commandGrants[nCommandGrants++] = (CommandGrant){
        j->pid, j->birth, j->key, j->sharedKey, now, j->estimateMem, j->estimateCPU,
        fill, probe, j->expedited};
  if (j->ticket && nCommands < (int)COUNT(commands))
    commands[nCommands++] = (Place){j->pid, j->birth, j->ticket, j->queued};
}
static void drop_command_grant(int i) {
  memmove(commandGrants + i, commandGrants + i + 1,
          (size_t)(--nCommandGrants - i) * sizeof(*commandGrants));
}
static void expire_command_grants(void) {
  for (int i = nCommandGrants - 1; i >= 0; i--) {
    struct proc_bsdinfo b;
    if (now - commandGrants[i].at >= COMMAND_START || !info(commandGrants[i].pid, &b) ||
        birthof(&b) != commandGrants[i].birth)
      drop_command_grant(i);
  }
}
/* Read live parents. A new process can be missing from this scan's snapshot. */
static int command_grant(pid_t pid) {
  struct proc_bsdinfo b;
  for (int depth = 0; nCommandGrants && pid > 1 && depth < 48 && info(pid, &b); depth++) {
    for (int i = 0; i < nCommandGrants; i++)
      if (commandGrants[i].pid == pid && commandGrants[i].birth == birthof(&b))
        return i;
    pid = (pid_t)b.pbi_ppid;
  }
  return -1;
}
static double command_reserve(void) {
  double total = 0;
  for (int i = 0; i < nCommandGrants; i++)
    total += commandGrants[i].mem;
  return total;
}
static void claim_command(Job *j) {
  int i = command_grant(j->ppid);
  if (i < 0)
    return;
  CommandGrant g = commandGrants[i];
  drop_command_grant(i);
  j->granted = j->active = true;
  j->managed = !dry;
  j->admitted = now;
  j->commandKey = g.key;
  j->sharedKey = g.shared;
  j->estimateMem = fmax(j->estimateMem, g.mem);
  j->estimateCPU = fmax(j->estimateCPU, g.cpu);
  j->backfilled = g.backfilled;
  j->probe = g.probe;
}
/* A nested wrapper inherits its parent's unused admission. A command started
   by a running test must not wait while that test's own deadline runs. */
static bool nested_command(const Job *j) {
  int i = command_grant(j->ppid);
  if (i >= 0) {
    commandGrants[i].pid = j->pid;
    commandGrants[i].birth = j->birth;
    commandGrants[i].at = now;
    if (j->learned) {
      commandGrants[i].key = j->key;
      commandGrants[i].shared = j->sharedKey;
      commandGrants[i].mem = fmax(commandGrants[i].mem, j->estimateMem);
    }
    return true;
  }
  struct proc_bsdinfo b;
  pid_t pid = j->ppid;
  for (int depth = 0; pid > 1 && depth < 48 && info(pid, &b); depth++) {
    Job *parent = find(jobs, nj, pid);
    if (parent && parent->testRunner && !parent->held)
      return true;
    pid = (pid_t)b.pbi_ppid;
  }
  return false;
}

static bool still_waiting(Job *j) {
  char data;
  struct proc_bsdinfo b;
  return recv(j->stream, &data, 1, MSG_PEEK) == -1 && errno == EAGAIN &&
         info(j->pid, &b) && birthof(&b) == j->birth;
}

static enum LaunchKind launch_kind(const Job *j) {
  return j->runLaunch ? RUN_LAUNCH : j->gitLaunch ? GIT_LAUNCH : BROWSER_LAUNCH;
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
  /* Merge the streams by arrival within this scan. Preserve acceptance
     order on each socket, and every previously issued ticket. */
  int first = keep;
  const int sources[LAUNCH_KINDS] = {listener, gitListener, runListener};
  for (int i = 0; i < 16 * LAUNCH_KINDS && nLaunches < MAXL && nLaunches + nj < MAXJ; i++) {
    enum LaunchKind kind = i / 16;
    int fd = sources[kind] >= 0 ? accept(sources[kind], NULL, NULL) : -1;
    if (fd < 0) {
      i = 16 * (kind + 1) - 1;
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
                   .key = kind == BROWSER_LAUNCH ? launcher_key(b.pbi_ppid) : 0,
                   .stream = fd, .queued = now, .gitLaunch = kind == GIT_LAUNCH,
                   .runLaunch = kind == RUN_LAUNCH, .expedited = expedited(pid)};
    strlcpy(request.exe, kind == GIT_LAUNCH ? "Git launch" : "Browser launch", sizeof(request.exe));
    if (request.runLaunch) {
      describe_command(&request);
      if (nested_command(&request)) {
        unsigned char reply = READY;
        send(fd, &reply, 1, MSG_NOSIGNAL);
        close(fd);
        continue;
      }
    }
    request.ticket = command_ticket(request.ppid);
    restore_place(&request);
    int pos = nLaunches++;
    while (kind && pos > first && launch_kind(launches + pos - 1) != kind &&
           launches[pos - 1].birth > request.birth) {
      launches[pos] = launches[pos - 1];
      pos--;
    }
    launches[pos] = request;
  }
}

/* A heartbeat bounds how long a client can wait on a wedged controller. */
static bool notify_launch(Job *j) {
  unsigned char reply = shown_delay(j);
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

/* 0 starts the command. 3 never does. LOST means the controller went away. */
#define LOST (-1)
static int await_launch(const char *state, enum LaunchKind kind, double *heard) {
  static const char *const labels[] = {"Browser", "Git", "Command"};
  static double next, asked;
  static pid_t parent;
  if (!parent)
    parent = getppid();
  const struct sockaddr_un *address = endpoints[kind];
  const char *label = labels[kind];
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
    if (kind == RUN_LAUNCH || *heard)
      return LOST;
    /* Preserve run's normal offline behavior. Never start after a lost
       connection once a request was submitted. */
    if (kind == GIT_LAUNCH && (error == ENOENT || error == ECONNREFUSED))
      return 0;
    fprintf(stderr, "[DevQ] Cannot request %s admission. Check devq status.\n", label);
    return 3;
  }
  unsigned char reason;
  if (!asked)
    asked = mono();
  while (recv(fd, &reason, 1, 0) == 1 && reason < REASONS) {
    /* A detached command outlives the shell that launched it. */
    if (kind != RUN_LAUNCH && getppid() != parent) {
      close(fd);
      fprintf(stderr, "[DevQ] %s launcher exited. Nothing was started.\n", label);
      return 3;
    }
    *heard = mono();
    if (reason == READY) {
      close(fd);
      if (next)
        fprintf(stderr, "[DevQ] %s launch admitted after %.1fs.\n", label, mono() - asked);
      return 0;
    }
    if (mono() >= next) {
      fprintf(stderr, "[DevQ] %s launch waiting (%s). Keep this command. Check devq why %d.\n",
              label, reasons[reason], getpid());
      next = mono() + 20;
    }
  }
  close(fd);
  return LOST;
}
/* A restart takes a few seconds and keeps the queue, so ask again first.
   DevQ releases paused work when it is turned off. A waiting command starts
   then too, while a browser or Git request never starts unapproved. */
static int await_admission(const char *state, enum LaunchKind kind) {
  double heard = 0;
  int result;
  while ((result = await_launch(state, kind, &heard)) == LOST) {
    if (heard && mono() - heard <= 20) {
      usleep(250000);
      continue;
    }
    if (kind != RUN_LAUNCH) {
      fprintf(stderr, "[DevQ] %s admission interrupted. Check devq status.\n",
              kind == GIT_LAUNCH ? "Git" : "Browser");
      return 3;
    }
    if (heard)
      fprintf(stderr, "[DevQ] Controller unavailable. Starting the command without it.\n");
    return 0;
  }
  return result;
}
