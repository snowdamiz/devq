/* Recognize tests and builds before they start. Many open sockets or start
   helpers within a second, after which DevQ can no longer pause them safely.
   An unfamiliar command starts at once and is discovered as usual. */
static bool heavy_word(const char *s) {
  char word[24];
  size_t n = 0;
  for (;; s++) {
    if (isalnum((unsigned char)*s)) {
      if (n < sizeof(word) - 1)
        word[n] = (char)tolower((unsigned char)*s);
      n++;
      continue;
    }
    if (n && n < sizeof(word)) {
      word[n] = 0;
      if (IS(word, "test", "tests", "e2e", "build", "builds", "compile", "check", "checks",
             "typecheck", "types", "lint", "tsc", "bundle", "verify", "coverage", "bench",
             "benchmark", "benchmarks"))
        return true;
    }
    n = 0;
    if (!*s)
      return false;
  }
}
static bool heavy_tool(const char *s) {
  return IS(s, "vitest", "jest", "mocha", "ava", "pytest", "py.test", "tox", "nox", "rspec",
            "phpunit", "ctest", "tsc", "tsgo", "vue-tsc", "eslint", "mypy", "pyright", "knip",
            "webpack", "rollup", "make", "gmake", "ninja", "xcodebuild", "gradle", "gradlew",
            "mvn", "mvnw", "bazel", "bazelisk");
}
static bool package_manager(const char *s) {
  return IS(s, "npm", "pnpm", "yarn", "bun", "bun.native", "vp", "deno");
}
static bool script_runtime(const char *s) {
  return shell(s) || package_manager(s) || IS(s, "node", "tsx", "ts-node", "ruby", "python") ||
         !strncmp(s, "python3", 7);
}
static bool heavy_command(int ac, char **av, int depth);
/* Read an inline script one simple command at a time. This only decides
   whether to wait first, so expansions and escapes stay as plain text. */
static bool heavy_script(const char *script, int depth) {
  char text[4096], *word[48];
  if (strlen(script) >= sizeof(text) - 1)
    return false;
  int n = 0;
  bool heavy = false, open = false;
  char quote = 0, *out = text;
  for (const char *p = script; !heavy; p++) {
    if (*p && (quote ? *p != quote : !strchr(" \t\n;&|(){}'\"", *p))) {
      if (!open && n < (int)COUNT(word)) {
        word[n++] = out;
        open = true;
      }
      if (open) *out++ = *p;
      continue;
    }
    if (*p && (*p == quote || strchr("'\"", *p))) {
      quote = quote ? 0 : *p;
      continue;
    }
    if (open) *out++ = 0;
    open = false;
    if (!*p || strchr("\n;&|(){}", *p)) {
      heavy = n && heavy_command(n, word, depth);
      n = 0;
      out = text;
    }
    if (!*p) break;
  }
  memset_s(text, sizeof(text), 0, sizeof(text));
  return heavy;
}
static bool heavy_command(int ac, char **av, int depth) {
  int i = 0;
  while (i < ac && strchr(av[i], '=') && av[i][0] != '-' && av[i][0] != '/') i++;
  if (i >= ac || depth > 4)
    return false;
  ac -= i;
  av += i;
  const char *name = base(av[0]);
  if (IS(name, "env", "exec", "command", "time", "nice", "nohup", "timeout", "gtimeout",
         "caffeinate", "arch", "xcrun")) {
    /* Skip options, their numeric values and a leading duration. */
    for (i = 1; i < ac && (av[i][0] == '-' || isdigit((unsigned char)av[i][0]) ||
                           IS(av[i - 1], "-s", "-k", "-u", "--sdk")); i++) {}
    return i < ac && heavy_command(ac - i, av + i, depth + 1);
  }
  char *own[48];
  int n = 0;
  bool manager = package_manager(name);
  for (i = 0; i < ac && n < (int)COUNT(own); i++) {
    /* A workspace selector is not a watch flag. */
    if (manager && i && IS(av[i], "-w", "-C", "-F", "--filter", "--cwd", "--dir", "--prefix",
                           "--workspace")) {
      i++;
      continue;
    }
    own[n++] = av[i];
  }
  if (interactive_args(n, own))
    return false;
  if (heavy_tool(name))
    return true;
  int verb = 1;
  while (verb < n && (own[verb][0] == '-' || own[verb][0] == '+')) {
    if (EQ(name, "node") && EQ(own[verb], "--test"))
      return true;
    if (EQ(name, "cmake") && EQ(own[verb], "--build"))
      return true;
    if (EQ(own[verb], "-m") && !strncmp(name, "python", 6))
      return verb + 1 < n &&
             (heavy_tool(own[verb + 1]) || IS(own[verb + 1], "unittest", "build", "compileall"));
    if (shell(name) && own[verb][1] != '-' && strchr(own[verb], 'c'))
      return verb + 1 < n && heavy_script(own[verb + 1], depth + 1);
    if (!shell(name) && IS(own[verb], "-e", "-p", "-c", "--eval", "--print"))
      return false;
    verb++;
  }
  if (verb >= n)
    return false;
  const char *word = own[verb];
  if (EQ(name, "cargo"))
    return IS(word, "build", "b", "test", "t", "check", "c", "clippy", "bench", "doc", "nextest",
              "install", "rustc");
  if (EQ(name, "go"))
    return IS(word, "build", "test", "vet", "install");
  if (IS(name, "swift", "dotnet", "zig", "next", "vite", "astro", "nuxt", "playwright", "forge"))
    return IS(word, "build", "test");
  if (EQ(name, "cypress"))
    return EQ(word, "run");
  if (IS(name, "turbo", "nx", "just", "task", "rake", "moon")) {
    for (; verb < n; verb++)
      if (own[verb][0] != '-' && heavy_word(own[verb]))
        return true;
    return false;
  }
  bool runner = IS(name, "npx", "bunx", "pnpx", "uvx");
  if (runner || (manager && IS(word, "exec", "x", "dlx")) ||
      (IS(name, "uv", "poetry", "pipenv") && EQ(word, "run")) ||
      (EQ(name, "bundle") && EQ(word, "exec"))) {
    for (verb += !runner; verb < n && own[verb][0] == '-'; verb++) {}
    return verb < n && heavy_command(n - verb, own + verb, depth + 1);
  }
  if (manager && IS(word, "run", "run-script", "task")) {
    for (verb++; verb < n && own[verb][0] == '-'; verb++) {}
    return verb < n && heavy_word(base(own[verb]));
  }
  if (manager && EQ(word, "t"))
    return true;
  return script_runtime(name) && heavy_word(base(word));
}
/* devqd client STATE run --expedite [--] COMMAND */
static bool expedited_wrapper(pid_t pid) {
  static char buf[1048576];
  int mib[] = {CTL_KERN, KERN_PROCARGS2, pid}, total = 0;
  size_t len = sizeof(buf);
  if (sysctl(mib, 3, buf, &len, NULL, 0) || len <= sizeof(int))
    return false;
  memcpy(&total, buf, sizeof(total));
  char *p = buf + sizeof(int), *end = buf + len;
  while (p < end && *p) p++;
  while (p < end && !*p) p++;
  bool match = total > 5;
  for (int i = 0; match && i < 5; i++) {
    char *q = p < end ? memchr(p, 0, (size_t)(end - p)) : NULL;
    match = q && (i != 1 || EQ(p, "client")) && (i != 3 || EQ(p, "run")) &&
            (i != 4 || EQ(p, "--expedite"));
#ifdef LAB
    /* Fixtures under an expedited test run are not expedited themselves. */
    match = match && (i != 2 || HAS(p, "/devq-sandbox-"));
#endif
    if (match) p = q + 1;
  }
  memset_s(buf, sizeof(buf), 0, len);
  return match;
}
/* Everything an expedited command starts keeps its place in front. Read live
   parents, so this survives a controller restart. An agent session started
   this way does not pass it on to all of its own work. */
static bool expedited(pid_t pid) {
  struct proc_bsdinfo b;
  for (int depth = 0; pid > 1 && depth < 48 && info(pid, &b); depth++) {
    if (sponsor(b.pbi_comm))
      return false;
    if (IS(b.pbi_comm, "devqd", "devqd-lab") && expedited_wrapper(pid))
      return true;
    pid = (pid_t)b.pbi_ppid;
  }
  return false;
}
/* The daemon reads the waiting wrapper's own arguments, never a new message. */
static void describe_command(Job *j) {
  static char buf[1048576];
  char *av[48];
  int mib[] = {CTL_KERN, KERN_PROCARGS2, j->pid}, total = 0, n = 0, seen = 0;
  size_t len = sizeof(buf);
  strlcpy(j->exe, "Command launch", sizeof(j->exe));
  if (sysctl(mib, 3, buf, &len, NULL, 0) || len <= sizeof(int))
    return;
  memcpy(&total, buf, sizeof(total));
  char *p = buf + sizeof(int), *end = buf + len;
  while (p < end && *p) p++;
  while (p < end && !*p) p++;
  /* devqd client STATE run [--expedite] [--] COMMAND */
  int first = 4;
  for (; p < end && seen < total && n < (int)COUNT(av); seen++) {
    char *q = memchr(p, 0, (size_t)(end - p));
    if (!q) break;
    if (seen == 4 && EQ(p, "--expedite")) first = 5;
    else if (seen > first || (seen == first && !EQ(p, "--"))) av[n++] = p;
    p = q + 1;
  }
  if (n) {
    const char *name = base(av[0]);
    if (*name && strlen(name) < sizeof(j->exe) - 8) {
      bool plain = true;
      for (const char *c = name; *c; c++) plain &= isgraph((unsigned char)*c) != 0;
      if (plain) snprintf(j->exe, sizeof(j->exe), "%s launch", name);
    }
    /* An inline script has no stable identity. */
    if (!shell(name)) {
      uint64_t shape[] = {signature(name, n, av), 0x72756e2d7631};
      j->key = shape[0] ? local_key(j->pid, tag(shape, sizeof(shape))) : 0;
      /* The same command in another checkout only informs a first forecast. */
      shape[1]++;
      j->sharedKey = shape[0] ? tag(shape, sizeof(shape)) : 0;
    }
    /* Reuse an explicit hint for the program, as for a discovered worker. */
    char shown[sizeof(j->exe)];
    strlcpy(shown, j->exe, sizeof(shown));
    strlcpy(j->exe, name, sizeof(j->exe));
    predict(j);
    strlcpy(j->exe, shown, sizeof(j->exe));
  }
  memset_s(buf, sizeof(buf), 0, len);
}
