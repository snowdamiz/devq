"""Exercise the controller side with real processes and no credentials or network."""
from pathlib import Path
import json
import os
import shutil
import socket
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]


def wait(check):
    limit = time.monotonic() + 10
    while not check():
        if auto_roles:
            answer_all()
        if time.monotonic() > limit:
            raise AssertionError((check.__code__.co_firstlineno, status()))
        time.sleep(.05)


def status():
    return (state / "status").read_text() if (state / "status").exists() else ""


def lines():
    return inbox.read_text().splitlines() if inbox.exists() else []


auto_roles = False


def publish(answers):
    body = "".join(f"{key} {kind} {score} {int(time.time()) + 600}\n"
                   for key, (kind, score) in answers.items())
    (state / "roles.new").write_text(body)
    (state / "roles.new").replace(state / "jev-roles-v4")


browser_answer = "p"


def answer_all():
    # Intentionally tell the controller that even the UI and shells are workers.
    # The local safety checks must remain effective independently.
    keys = {line.split("\t")[0]: ("w", 990) for line in lines()}
    for row in lines():
        key, name, *_ = row.split("\t")
        if name in {"chrome", "fresh-viewer"}:
            keys[key] = (browser_answer, 990)
    if keys and set(keys) != published:
        publish(keys)
        published.clear()
        published.update(keys)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-automation-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v4"
    (state / "jev-enabled-v4").touch()
    (state / "meter").write_text("2 0 1 1 .15")
    app = state / "Example.app/Contents/MacOS/Example Viewer"
    app.parent.mkdir(parents=True)
    shutil.copy2(root / "build/worker", app)
    processes = []
    daemon = None

    def app_rows():
        return [r for line in lines() if (r := line.split("\t"))[1] == app.name]

    try:
        for args in [(), ("--remote-debugging-port=9000",), ("--", "--headless"),
                     ("--headless", "--type=renderer"), ("--remote-debugging-pipe", "-contentproc"),
                     ("--headless=private-mode",), ("--remote-debugging-pipe",),
                     (*["--ignored"] * 52, "--user-data-dir=/private/profile", "--headless=new",
                      "--remote-debugging-pipe", "--headless", "--auth=private-value")]:
            processes.append(sp.Popen([app, "idle", *args], cwd=state, start_new_session=True, stdout=sp.PIPE))
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: len(app_rows()) == 8 and "Jev scanned 8 " in status())
        assert all(len(r) == 5 for r in app_rows())
        basic_keys = {r[0] for r in app_rows()}
        (state / "jev-context-v1").touch()
        wait(lambda: len(app_rows()) == 8 and all(len(r) == 11 for r in app_rows()))
        rows = app_rows()
        assert not basic_keys.intersection(r[0] for r in rows)
        assert all(r[5] == "argv1" for r in rows)
        assert {r[6] for r in rows} == {
            "idle", "idle --remote-debugging-port", "idle -- --headless",
            "idle --headless --type", "idle --remote-debugging-pipe -contentproc",
            "idle --headless", "idle --remote-debugging-pipe",
            "idle " + "--ignored " * 52 + "--user-data-dir --headless --remote-debugging-pipe --headless"}
        assert not any(word in inbox.read_text() for word in ("private", "--auth", "9000", str(state)))
        # Identical evidence must survive even for a locally protected name
        # and an unfamiliar runtime in an app's Frameworks directory.
        helpers = [state / "zsh", state / "new-runtime", app.parents[1] / "Frameworks/new-helper"]
        for exe in helpers:
            exe.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(root / "build/worker", exe)
            processes.append(sp.Popen([exe, "idle", "--fresh", "run", "/example/a.taskx",
                                       "--password", "hiddenword", "--check"],
                                      cwd=state, start_new_session=True, stdout=sp.PIPE,
                                      env={**os.environ, "TEST_CANARY": "hiddenword"}))
        wait(lambda: {r[1] for line in lines() if len(r := line.split("\t")) == 11 and
                      r[6] == "idle --fresh run a.taskx --check"} == {exe.name for exe in helpers})
        assert "hiddenword" not in inbox.read_text() and "TEST_CANARY" not in inbox.read_text()
        print("PASS unfamiliar runtimes, protected names and app helpers carry identical command evidence")
        (state / "jev-context-v1").unlink()
        wait(lambda: len(app_rows()) == 8 and all(len(r) == 5 for r in app_rows()))
        print("PASS bundled tasks expose the same ordered evidence, including unknown and late switches")
    finally:
        if daemon and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-ipc-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v4"
    (state / "jev-enabled-v4").touch()
    (state / "jev-apply-v4").touch()
    (state / "profiles").write_text("tool 128 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    shutil.copy2(root / "build/worker", state / "tool")
    processes = []
    endpoints = []
    published = set()
    auto_roles = True
    daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
    try:
        wait(lambda: "Jev mode apply" in status())
        # An attached heartbeat service must be measured without pausing the
        # protocol. Ordinary commands using the same image retain their tickets.

        def launch(*args):
            reader, output = socket.socketpair()
            writer, input_fd = socket.socketpair()
            endpoints.extend([reader, writer])
            with input_fd, output:
                p = sp.Popen([state / "tool", *args], cwd=state, stdin=input_fd, stdout=output)
            processes.append(p)
            return p.pid

        service = launch("--service=1.2.3", "--ping")
        independent = launch("--compile")
        option = launch("--service=example")
        separated = launch("--", "--service=example", "--ping")
        wait(lambda: all(f"{pid}  waiting" in status() for pid in (independent, option, separated)))
        wait(lambda: f"{service}  waiting" in status() or f"{service}  accounted" in status())
        assert f"{service}  accounted" in status(), "attached service incorrectly queued"
        row = sp.check_output(["ps", "-p", str(service), "-o", "state=,nice="], text=True).split()
        assert "T" not in row[0] and int(row[1]) == 0
        print("PASS Jev worker role preserves attached service IPC and still queues independent commands")
    finally:
        if daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)
        for fd in endpoints:
            fd.close()
        auto_roles = False


with tempfile.TemporaryDirectory(prefix="devq-sandbox-jev-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v4"
    marker = state / "jev-enabled-v4"
    (state / "profiles").write_text("rustc 100 0.2\nnewtool 100 0.2\nbun 100 0.2\n")
    (state / "meter").write_text("2 0 1 4 .65")
    processes = []

    def start(name, *args):
        exe = state / name
        if not exe.exists():
            exe.parent.mkdir(exist_ok=True, parents=True)
            shutil.copy2(root / "build/worker", exe)
        p = sp.Popen([exe, *args], cwd=state, start_new_session=True, stdout=sp.PIPE)
        processes.append(p)
        return p

    def keys(name):
        return {r[0] for r in (l.split("\t") for l in lines()) if r[1] == name}

    daemon = None
    try:
        prior = start("rustc", "--token", "private-value")
        light = start("newtool", "idle")
        app = start("Example.app/Contents/MacOS/Private App", "idle")
        shell = start("bash", "idle")
        agent = start("devq-agent", "idle")
        (state / "jev-enabled").touch()
        (state / "jev-apply-v3").touch()
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: f"{prior.pid}  accounted" in status())
        assert "Jev mode off" in status() and not inbox.exists()
        marker.touch()
        wait(lambda: len(lines()) == 5)
        assert all(keys(n) for n in ["newtool", "Private App", "bash", "devq-agent", "rustc"])
        assert all(len(l.split("\t")) == 5 for l in lines())
        wait(lambda: "Jev scanned 5 " in status())
        assert inbox.stat().st_mode & 0o077 == 0
        assert not any(t in inbox.read_text() for t in ("private-value", "--token", str(state)))
        print("PASS full upstream intake includes existing, light, app, shell, agent and compiler processes")
        (state / "jev-apply-v4").touch()
        wait(lambda: "Jev mode apply" in status())
        timing = state / "jev-live-v1"
        assert not timing.exists()
        (state / "jev-measure").touch()
        wait(lambda: timing.is_file() and str(prior.pid) in timing.read_text().split())
        assert timing.stat().st_mode & 0o077 == 0
        assert all(len(row.split()) == 6 for row in timing.read_text().splitlines())
        assert "private" not in timing.read_text() and str(state) not in timing.read_text()
        known = next(iter(keys("rustc")))
        answers = {known: ("p", 990), **{k: ("b", 990) for n in ["bash", "devq-agent", "Private App"]
                                      for k in keys(n)}}
        publish(answers)
        wait(lambda: "Jev answered 4 " in status())
        denied = start("rustc", "--token", "private-value")
        wait(lambda: "Jev protected 1 " in status())
        def timing_for(pid):
            return next((r.split() for r in timing.read_text().splitlines() if r.split()[0] == str(pid)), None)
        wait(lambda: (r := timing_for(denied.pid)) and r[2] == "p" and float(r[4]) >= 0)
        assert float(timing_for(denied.pid)[5]) < 0
        (state / "jev-measure").unlink()
        wait(lambda: not timing.exists())
        print("PASS opt-in timing binds the live PID and birth to the controller decision and clears on opt-out")
        assert "Waiting 0 " in status() and "Jev protected 1 " in status()
        assert all(f"{p.pid}  " not in status() for p in [app, agent, shell])
        answers[known] = ("w", 990)
        publish(answers)
        wait(lambda: "Jev workers 5 " in status())
        approved = start("rustc", "--token", "private-value")
        wait(lambda: f"{approved.pid}  waiting" in status())
        assert f"{denied.pid}  " not in status() and "Jev queued 1 " in status()
        assert denied.poll() is None and "T" not in sp.check_output(
            ["ps", "-p", str(denied.pid), "-o", "stat="], text=True)
        print("PASS identical compiler launches follow opposite Jev roles without changing existing work")

        late = start("newtool", "later")
        wait(lambda: "Jev timeouts 1 " in status())
        for k in keys("newtool"):
            answers[k] = ("w", 990)
        publish(answers)
        wait(lambda: "Jev workers 8 " in status())
        assert f"{late.pid}  accounted" in status()
        other = start("newtool", "later")
        wait(lambda: f"{other.pid}  waiting" in status())
        print("PASS a missing or late answer cannot stop existing work and a new unfamiliar worker can queue")

        preview = start("bun", "run", "preview")
        wait(lambda: len(keys("bun")) == 1)
        answers[next(iter(keys("bun")))] = ("s", 980)
        publish(answers)
        wait(lambda: f"{preview.pid}  accounted" in status())
        tasks = [start("bun", "run", t) for t in ["build", "lint", "private-custom"]]
        wait(lambda: len(keys("bun")) == 4)
        for k in keys("bun"):
            answers.setdefault(k, ("b", 990))
        publish(answers)
        wait(lambda: all(f"{task.pid}  waiting" in status() for task in tasks))
        assert "private-custom" not in inbox.read_text() and "preview" not in inbox.read_text()
        print("PASS private selectors stay local and each task uses its own returned Jev decision")
        (state / "policy.automatic").touch()
        wait(lambda: "Jev mode observe" in status())
        manual = start("rustc", "--token", "private-value")
        wait(lambda: f"{manual.pid}  waiting" in status())
        marker.unlink()
        wait(lambda: not inbox.exists() and "Jev mode off" in status())
        assert f"{approved.pid}  waiting" in status()
        print("PASS manual mode observes and disconnect does not discard existing tickets")
    finally:
        if daemon and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-terminal-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v4"
    (state / "jev-enabled-v4").touch()
    (state / "jev-apply-v4").touch()
    (state / "profiles").write_text("node 120 1\nbun 120 1\ntsc 120 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    for name in ("esbuild", "node", "bun", "devq-agent", "terminal-host", "tsc", "git", "chrome", "fresh-viewer"):
        shutil.copy2(root / "build/worker", state / name)
    parents = []
    auto_roles = True
    published = set()

    def terminal(*args, parent="devq-agent", exe="node"):
        p = sp.Popen([state / parent, "agent-pty", state / exe, *args], cwd=state,
                     stdin=sp.PIPE, stdout=sp.PIPE, start_new_session=True)
        parents.append(p)
        return int(p.stdout.readline())

    script = ("node_modules/.bin/vite-node", "--config", "example.mjs", "example.ts")
    daemon = None
    try:
        (state / "jev-context-v1").touch()
        module = terminal("/sample/node_modules/runner/lib/worker.js")
        package = terminal("node_modules/.bin/runner", "test", "--reporter=private")
        family = terminal("node_modules/.bin/vite-node", ".audit/check.ts", "--fixture-helper")
        prior = terminal(*script)
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: "Jev mode apply" in status())
        excluded = [terminal(*script, parent="terminal-host"), terminal("--interactive"),
                    terminal(*script, "--watch"), terminal(*script, "--inspect"),
                    terminal("test", "--hot", exe="bun"), terminal("server.js")]
        excluded += [terminal("test", "--isolate", flag, exe="bun")
                     for flag in ("--watch", "--inspect", "--repl")]
        worker = terminal(*script)
        test = terminal("test", "example.test.ts", exe="bun")
        wait(lambda: all(f"{pid}  waiting" in status() for pid in (worker, test)))
        client = [root / "build/devqd-lab", "client", state]
        wrapper = terminal(*client[1:], "run", "--", state / "node", *script, "--only=suite", exe=client[0])
        wait(lambda: "Waiting 3 " in status() and all(f"{pid}  waiting" in status() for pid in (worker, test)))
        def notices():
            return json.loads(sp.check_output([*client, "why", "--json", str(wrapper)], cwd=state))
        wait(lambda: notices()["state"] == "waiting")
        notice = notices()["workers"][0]
        wrapped = notice["pid"]
        assert wrapped != wrapper and notice["position"] == 3 and notice["reason"] == "earlier worker ahead", notice
        assert f"{wrapped}  waiting" in status()
        wait(lambda: any(l.split("\t")[1:3] == ["node", "devqd-lab"] for l in lines()))
        assert "private" not in inbox.read_text()
        tasks = [l.split("\t") for l in lines() if l.split("\t")[1] == "bun"]
        assert any(f[6] == "test example.test.ts" for f in tasks)
        assert any(f[6] == "test --isolate --watch" for f in tasks)
        print("PASS test and watch commands have separate upstream context even in the same runtime")
        assert any(f[6:8] == ["worker.js", "runner"] for f in (l.split("\t") for l in lines()))
        assert any(f[6] == "runner test --reporter" for f in (l.split("\t") for l in lines()))
        print("PASS package subcommand and worker owner survive upstream intake")
        assert any(l.split("\t")[6] == "vite-node --config example.mjs example.ts" for l in lines())
        wait(lambda: any(f[6] == "vite-node check.ts --fixture-helper" and f[9] == "esbuild"
                         for f in (l.split("\t") for l in lines())))
        wait(lambda: any(f"{family}  accounted" in row and "family" in row and "2 processes" in row
                         for row in status().splitlines()))
        assert "node_modules" not in inbox.read_text() and ".audit" not in inbox.read_text()
        print("PASS one observed script family with a real direct helper and two independent Jev roles")
        print("PASS wrapped and direct terminal launches reach Jev and report their queued child")
        assert f"{prior}  accounted" in status() and "Waiting 3 " in status()
        assert all(f"{pid}  " not in status() for pid in excluded)
        for pid in excluded + [prior] + [p.pid for p in parents]:
            row = sp.check_output(["ps", "-p", str(pid), "-o", "state=,nice="], text=True).split()
            assert "T" not in row[0] and int(row[1]) == 0, (pid, row)
        print("PASS only fresh dedicated agent batch terminals queue and expose categorical context")

        def shell(argv, parent="devq-agent"):
            return terminal("-f", "-c", '"$@"; return $?', "cmd", *argv, parent=parent, exe="/bin/zsh")

        def why(pid):
            return json.loads(sp.check_output([*client, "why", "--json", str(pid)], cwd=state))

        cmd = [state / "node", *script]
        human = shell(cmd, parent="terminal-host")
        shell_job = shell(cmd)
        shell_wrapper = shell([*client, "run", "--", *cmd])
        isolated = terminal("test", "--isolate", "suite.test.ts", exe="bun")
        iso_wrapper = terminal(*client[1:], "run", "--", state / "bun", "test",
                               "--isolate", "suite.test.ts", exe=client[0])
        helper = terminal("socket", "scripts/compile.ts")
        wait(lambda: "Waiting 7 " in status() and f"{helper}  accounted" in status())
        jobs = [shell_job, shell_wrapper, isolated, iso_wrapper]
        wait(lambda: all(why(pid)["state"] == "waiting" for pid in jobs))
        held = [why(pid)["workers"][0]["pid"] for pid in jobs]
        assert len(set(held)) == 4 and held[2] == isolated
        assert all(f"{pid}  waiting" in status() for pid in held)
        assert why(human)["state"] == "clear"
        for pid in (human, shell_job, shell_wrapper, iso_wrapper, helper):
            row = sp.check_output(["ps", "-p", str(pid), "-o", "state=,nice="], text=True).split()
            assert "T" not in row[0] and int(row[1]) == 0, (pid, row)
        wait(lambda: any(l.split("\t")[2] == "terminal-host" for l in lines()))
        assert all(l.split("\t")[3][0] == "1" for l in lines() if l.split("\t")[1] == "bun")
        print("PASS direct and wrapped agent shell workers queue while human terminals and parents stay clear")
        print("PASS isolated Bun tests queue with and without a wrapper and helpers are accounting only")
        # Reproduce an npm process title rewritten after exec and an attached
        # TypeScript child. The parent and a watch-mode control stay untouched.
        npm = terminal("-f", "-c", 'exec -a "npm exec tsc --noEmit " "$@"', "cmd", state / "node",
                       "relay", state / "tsc", "--noEmit", exe="/bin/zsh")
        watch = terminal("--noEmit", "--watch", exe="tsc")
        wait(lambda: why(npm)["state"] == "waiting")
        compiler = why(npm)["workers"][0]["pid"]
        assert compiler != npm
        wait(lambda: f"{compiler}  waiting" in status())
        assert why(watch)["state"] == "clear" and f"{watch}  " not in status()
        print("PASS npm type check queues at the compiler while watch mode stays clear")

        (state / "hooks").mkdir()
        (state / "hooks/pre-push").write_text('"$@"\nexit $?\n')
        hook = shell([state / "git", "relay", "/bin/bash", "hooks/pre-push",
                      state / "bun", "relay", state / "bun", "lint"])
        bundled = state / "Viewer.app/Contents/MacOS/chrome"
        bundled.parent.mkdir(parents=True)
        shutil.copy2(root / "build/worker", bundled)
        browser = terminal("detached-gate", bundled, "gate", "--headless=new", "--remote-debugging-pipe", exe="node")
        unlabeled = terminal("detached-gate", state / "fresh-viewer", "gate", "--headless=new", exe="node")
        try:
            wait(lambda: keys("chrome") and keys("fresh-viewer"))
            wait(lambda: "Jev answered " in status() and all(key in published
                 for key in keys("chrome") | keys("fresh-viewer")))
            # Wait until the controller processes a distinct answer for a sentinel.
            before = int(status().split("Jev protected ")[1].split()[0])
            sentinel = terminal("gate", "--sentinel", exe="chrome")
            wait(lambda: int(status().split("Jev protected ")[1].split()[0]) > before)
            assert "chrome  [" not in status() and "fresh-viewer  [" not in status()
            assert why(sentinel)["state"] == "clear"
            print("PASS apparent headless launches stay outside Jobs when Jev says personal")
            browser_answer = "a"
            published.clear()
            wait(lambda: f"fresh-viewer  [1 process, parent {unlabeled}]" in status())
            # The direct subcommand now identifies this two-process family.
            # Check its session as well as its disposition, even with unrelated Bun work.
            def hook_accounted():
                for row in status().splitlines():
                    if "accounted" in row and "family" in row and "  bun  [2 processes," in row:
                        if os.getsid(int(row.split()[0])) == hook:
                            return True
                return False
            wait(hook_accounted)
            wait(lambda: f"chrome  [1 process, parent {browser}]" in status())
            assert why(hook)["state"] == why(browser)["state"] == "clear"
            wait(lambda: any(l.split("\t")[1] == "chrome" for l in lines()))
            assert "Waiting 8 " in status()
            print("PASS Jev groups a new browser name and Chrome without suspending either or Git hooks")
        finally:
            (state / "finish").touch()
        wait(lambda: "chrome  [" not in status())
        (state / "meter.new").write_text("2 0 1 1 .15")
        (state / "meter.new").replace(state / "meter")
        wait(lambda: all(f"{pid}  running" in status() for pid in (worker, test, wrapped, *held, compiler)))
        assert "Released 8 " in status()
        print("PASS terminal workers resume on recovery without stopping their agent sessions")
    finally:
        if daemon and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in parents:
            p.stdin.close()
        for p in parents:
            p.wait(timeout=5)
