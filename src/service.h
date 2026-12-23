static bool conf(void) {
  FILE *f = fopen("policy", "r");
  if (!f)
    return errno == ENOENT;
  Config c = {0};
  int fields =
      fscanf(f, " load %lf %lf swap %lf %lf cache %lf wake %lf safety %lf nice %d", &c.lowLoad,
             &c.highLoad, &c.lowSwap, &c.highSwap, &c.cache, &c.goodLag, &c.wait, &c.nice);
  fclose(f);
  if (fields != 8 || !(0 < c.lowLoad && c.lowLoad < c.highLoad && c.highLoad < 10000 &&
                       0 < c.lowSwap && c.lowSwap < c.highSwap && c.highSwap < 1e6 &&
                       c.cache >= 0 && c.cache < ramMiB && c.wait > 0 && c.wait <= 3600 &&
                       c.goodLag > 0 && c.goodLag < 10000 && c.nice >= 0 && c.nice <= 19))
    return false;
  cfg = c;
  return true;
}
static void record_policy(void) {
  FILE *f = fopen("applied.new", "w");
  if (!f)
    return;
  print_config(f);
  if (!fclose(f))
    rename("applied.new", "applied");
}
#ifndef UNIT_TEST
int main(int argc, char **argv) {
  if (argc >= 4 && EQ(argv[1], "client"))
    return client_main(argv[2], argc - 3, argv + 3);
  hardware();
#ifdef LAB
  cores = 8;
  ramMiB = 2048;
  cfg = defaults(cores, ramMiB);
  char labDir[PATH_MAX];
  if (argc == 2 && !EQ(argv[1], "defaults") &&
      (!getcwd(labDir, sizeof(labDir)) || !HAS(labDir, "/devq-sandbox-")))
    return 2;
#endif
  if (argc == 2 && EQ(argv[1], "defaults")) {
    print_config(stdout);
    return 0;
  }
  if (argc == 2 && EQ(argv[1], "validate"))
    return conf() ? 0 : 4;
  /* Read-only rehearsal of a restart, safe beside a running controller. */
  if (argc == 2 && EQ(argv[1], "adoptable")) {
    dry = true;
    return load_learning() && adopt(true) ? 0 : 6;
  }
  if (argc != 2 || !IS(argv[1], "preview", "serve", "recover")) {
    fprintf(stderr, "usage: devqd preview|defaults|validate|adoptable|serve|recover\n");
    return 2;
  }
  umask(077);
  dry = EQ(argv[1], "preview");
  if (!dry) {
    int fd = open("lock", O_CREAT | O_RDWR, 0600);
    if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB))
      return 3;
    if (!load_learning()) {
      fprintf(stderr, "Cannot read local learning state\n");
      return 5;
    }
    if (EQ(argv[1], "recover") ? !recover() : !adopt(false)) {
      fprintf(stderr, "DevQ could not confirm recovery. Retained the hold journal.\n");
      return 6;
    }
    if (EQ(argv[1], "recover"))
      return 0;
  }
  if (dry && !load_learning())
    return 5;
  load_roots();
  if (!conf()) {
    fprintf(stderr, "Invalid policy\n");
    return 4;
  }
  if (!dry)
    record_policy();
  if (!dry && (gitListener = launch_socket(&gitEndpoint)) < 0)
    fprintf(stderr, "DevQ Git admission unavailable. Check git.sock.\n");
  if (!dry && (listener = launch_socket(&endpoint)) < 0)
    fprintf(stderr, "DevQ browser admission unavailable. Check browser.sock.\n");
  if (!dry && (runListener = launch_socket(&runEndpoint)) < 0)
    fprintf(stderr, "DevQ command admission unavailable. Check run.sock.\n");
  /* Each waiting launch holds a connection. launchd allows only 256 files. */
  struct rlimit files;
  if (!dry && !getrlimit(RLIMIT_NOFILE, &files) && files.rlim_cur < MAXL + 256) {
    files.rlim_cur = fmin(files.rlim_max, MAXL + 256);
    setrlimit(RLIMIT_NOFILE, &files);
  }
  signal(SIGINT, onexit);
  signal(SIGTERM, onexit);
  signal(SIGHUP, onexit);
  firstScan = previousScan = mach_absolute_time();
  now = booted = mono();
  double lastWrite = -10, lastMetrics = -10, lastLearn = -10, lag = 0;
  int errors = 0;
  while (!done) {
    now = mono();
    uint64_t scan = mach_absolute_time();
    if (snapshot()) {
      if (++errors >= 4 || dry) {
        done = 1;
        break;
      }
      usleep(100000);
      continue;
    }
    errors = 0;
    Meter m = measure(lag);
    collect();
    previousScan = scan;
    schedule(m);
    if (dry && now - booted >= OBSERVE + .3) {
      status(stdout, m);
      return 0;
    }
    if (!dry) {
      publish_waits();
      if (now - lastLearn >= 10) {
        save_learning();
        lastLearn = now;
      }
      if (now - lastMetrics >= 4) {
        record_metrics(m);
        lastMetrics = now;
      }
      if (now - lastWrite >= 2) {
        if (access("reload", F_OK) == 0) {
          Config before = cfg;
          if (access("policy", R_OK) == 0 && conf() && cfg.nice == before.nice &&
              cfg.wait == before.wait) {
            load_rules();
            load_roots();
            record_policy();
            unlink("reload");
          } else {
            cfg = before;
            rename("reload", "rejected");
          }
        }
        FILE *f = fopen("status.new", "w");
        if (f) {
          status(f, m);
          if (!fclose(f))
            rename("status.new", "status");
        }
        lastWrite = now;
      }
    }
    for (int t = 0; t < 4 && !done; t++) {
      double start = mono();
      usleep(50000);
      double delay = fmax(0, (mono() - start) * 1000 - 50);
      lag += 0.05 * (fmin(delay, 500) - lag);
    }
  }
  for (int i = 0; i < nj; i++)
    if (jobs[i].held)
      release(&jobs[i]);
  if (!dry) {
    save_learning();
    journal();
    if (gitListener >= 0) {
      close(gitListener);
      unlink(gitEndpoint.sun_path);
    }
    if (runListener >= 0) {
      close(runListener);
      unlink(runEndpoint.sun_path);
    }
    if (listener >= 0) {
      close(listener);
      unlink(endpoint.sun_path);
    }
    unlink("status");
    unlink("waiting");
  }
  return errors ? 5 : 0;
}
#endif
