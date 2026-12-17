/* During recovery a burst of reads can accompany falling swap usage.
   Only discount net reads. Fade the discount out as writes or total
   traffic approach their limits. The hard stop always uses total I/O. */
static double paging_cost(Meter m) {
  if (m.manual || m.pressure != 1 || m.power.thermal >= SERIOUS || m.power.lidSleep ||
      m.swap >= cfg.highSwap || m.swapIn <= 0 || m.swapIn > m.swap || m.cpu >= .95 ||
      m.cache < cfg.cache || m.lag >= cfg.goodLag || m.load >= cfg.lowLoad)
    return m.swap;
  double out = m.swap - m.swapIn;
  double discount = fmax(0, m.swapIn - out) * clamp(1 - 2 * out / cfg.lowSwap);
  return m.swap - discount * (1 - m.swap / cfg.highSwap);
}

/* Allow a busy CPU if work remains responsive. Gate at sustained paging,
   critical VM pressure, wake stalls or a large runnable backlog. */
static void setlevel(Meter *m) {
  double backlog = clamp((m->load - cfg.lowLoad) / (cfg.highLoad - cfg.lowLoad));
  double swap = clamp((paging_cost(*m) - cfg.lowSwap) / (cfg.highSwap - cfg.lowSwap));
  double lag = clamp((m->lag - cfg.goodLag) / cfg.goodLag);
  double busy = clamp((m->cpu - .65) / .35);
  double cache = cfg.cache > 0 ? clamp(1 - m->cache / cfg.cache) : 0;
  double memory = m->pressure >= 2 ? cache * fmax(.5, clamp(m->swap / cfg.lowSwap)) : 0;
  m->level = fmax(fmax(backlog * busy, swap), fmax(lag, memory));
  if (m->pressure >= 4)
    m->level = 1;
  m->cause = m->pressure >= 4     ? VM
             : m->level == 0      ? READY
             : m->level == swap   ? SWAP
             : m->level == lag    ? WAKE
             : m->level == memory ? CACHE
                                  : LOAD;
  m->pace = 4 * m->level / (1.05 - m->level);
  m->budget = fmax(0, m->ram - m->wired - cfg.cache) * (1 - m->level);
}
/* Hold new work through one full measurement window after heat or a
   closed-lid wake. Uptime excludes sleep, so sleep alone cannot clear it. */
static void apply_power(Meter *m, double *holdUntil) {
  bool hot = m->power.thermal >= SERIOUS;
  if (hot || m->power.lidSleep)
    *holdUntil = now + 4;
  if (now < *holdUntil) {
    m->cause = hot ? HEAT : m->power.lidSleep ? LID : COOLING;
    m->level = 1;
    m->budget = 0;
  } else if (m->power.thermal == FAIR)
    m->pace = fmax(m->pace, OBSERVE);
}
static Meter measure(double lag) {
  static double last, readRate, writeRate, busy, system, holdUntil;
  static bool sampled;
  static uint64_t reads, writes;
  static uint32_t ticks[CPU_STATE_MAX];
  static host_t host;
  if (!host)
    host = mach_host_self();
  Meter m = {.ram = ramMiB, .lag = lag};
  m.manual = !access("policy.automatic", F_OK) || errno != ENOENT;
  getloadavg(&m.load, 1);
  size_t size = sizeof(m.pressure);
  sysctlbyname("kern.memorystatus_vm_pressure_level", &m.pressure, &size, NULL, 0);
  struct xsw_usage swap = {0};
  size = sizeof(swap);
  sysctlbyname("vm.swapusage", &swap, &size, NULL, 0);
  m.usedSwap = swap.xsu_used / MIB;
  double dt = now - last;
  bool valid = last > 0 && dt > 0 && dt < 15;
  double a = valid ? 1 - exp(-dt / 4) : 1;
  host_cpu_load_info_data_t data;
  mach_msg_type_number_t len = HOST_CPU_LOAD_INFO_COUNT;
  if (host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&data, &len) == KERN_SUCCESS) {
    double sum = 0, idle = 0, sys = 0;
    for (int i = 0; i < CPU_STATE_MAX; i++) {
      uint32_t d = (uint32_t)data.cpu_ticks[i] - ticks[i];
      ticks[i] = data.cpu_ticks[i];
      sum += d;
      if (i == CPU_STATE_IDLE)
        idle = d;
      if (i == CPU_STATE_SYSTEM)
        sys = d;
    }
    if (valid && sum > 0) {
      double weight = sampled ? a : 1;
      sampled = true;
      busy += weight * (1 - idle / sum - busy);
      system += weight * (sys / sum - system);
    } else if (!valid) {
      busy = 1;
      system = 0;
      sampled = false;
    }
  }
  m.cpu = busy;
  m.system = system;
  vm_statistics64_data_t v = {0};
  mach_msg_type_number_t cnt = HOST_VM_INFO64_COUNT;
  if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&v, &cnt) == KERN_SUCCESS) {
    double scale = vm_page_size / MIB;
    m.wired = v.wire_count * scale;
#ifndef LAB
    m.compressed = v.compressor_page_count * scale;
    m.uncompressed = v.total_uncompressed_pages_in_compressor * scale;
#endif
    m.cache = (v.external_page_count + (double)v.free_count) * scale;
    if (valid && v.swapins >= reads && v.swapouts >= writes) {
      readRate += a * ((v.swapins - reads) * scale / dt - readRate);
      writeRate += a * ((v.swapouts - writes) * scale / dt - writeRate);
      m.swapIn = readRate;
    } else {
      readRate = writeRate = 0;
    }
    reads = v.swapins;
    writes = v.swapouts;
    last = now;
  }
  m.swap = readRate + writeRate;
#ifdef LAB
  FILE *f = fopen("meter", "r");
  if (f) {
    int heat = 0, lid = 0;
    m.swapIn = 0;
    int fields = fscanf(f, "%lf %lf %lf %d %lf %d %d %lf", &m.load, &m.swap, &m.lag, &m.pressure,
                        &m.cpu, &heat, &lid, &m.swapIn);
    fclose(f);
    if (fields < 5 || heat < NOMINAL || heat > CRITICAL || lid < 0 || lid > 1)
      exit(6);
    m.power = (Power){heat, lid != 0};
    m.cache = m.ram * .25;
    m.wired = m.ram * .12;
  }
#elif !defined(UNIT_TEST)
  m.power = read_power();
#endif
  setlevel(&m);
  apply_power(&m, &holdUntil);
  return m;
}
