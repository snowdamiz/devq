"""Exercise the controller side with real processes and no credentials or network."""
from pathlib import Path
import json
import shutil
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]


def wait(check):
    limit = time.monotonic() + 10
    while not check():
        if time.monotonic() > limit:
            raise AssertionError((check.__code__.co_firstlineno, status()))
        time.sleep(.05)


def status():
    return (state / "status").read_text() if (state / "status").exists() else ""


def lines():
    return inbox.read_text().splitlines() if inbox.exists() else []


with tempfile.TemporaryDirectory(prefix="devq-sandbox-jev-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v3"
    marker = state / "jev-enabled"
    (state / "profiles").write_text("bun 300 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    processes = []

    def start(name, *args):
        exe = state / name
        if not exe.exists():
            shutil.copy2(root / "build/worker", exe)
        p = sp.Popen([exe, *args], cwd=state, start_new_session=True, stdout=sp.PIPE)
        processes.append(p)
        return p

    try:
        prior = start("bun", "test", "--token", "private-value")
        light = start("private-name", "idle")
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: f"{prior.pid}  accounted" in status() and "Light 1 " in status())
        assert not inbox.exists()
        marker.touch()
        wrapped = sp.Popen([root / "build/devqd-lab", "client", state, "run", "--", state / "bun",
                            "run", "scripts/private.ts"], cwd=state, start_new_session=True,
                           stdout=sp.PIPE, stderr=sp.PIPE)
        processes.append(wrapped)
        wait(lambda: "Waiting 1 " in status() and inbox.exists())
        assert not lines()
        print("PASS explicit DevQ worker still queues locally and consumes no Jev request")
        args = ("run", "preview", "--token", "private-value")
        worker = start("bun", *args)
        wait(lambda: len(lines()) == 1 and f"{worker.pid}  waiting" in status())
        text = inbox.read_text()
        assert " bun run " in text and "standalone leaf" in text and "Jev mode observe" in status()
        assert all(x not in text for x in ["private", "preview", "token", str(state), "test", "idle"])
        assert len(text.split()) == 9 and text.split()[-1] == "unknown"
        assert inbox.stat().st_mode & 0o077 == 0
        print("PASS only ambiguous heavy workers reach the private categorical feed")
        key = lines()[0].split()[0]
        (state / "jev-hints").write_text(f"{key} m {int(time.time()) + 600}\n")
        (state / "jev-roles-v3").write_text(f"{key} s 850 {int(time.time()) + 600}\n")
        wait(lambda: "Jev exclusions 1" in status())
        shadow = start("bun", *args)
        wait(lambda: f"{shadow.pid}  waiting" in status())
        assert "critical memory pressure" in status() and "jev-ram" not in status()
        assert "Jev queued 0   Jev protected 0" in status()
        print("PASS observation mode ignores legacy hints and never changes a queue decision")
        apply = state / "jev-apply-v3"
        apply.touch()
        wait(lambda: "Jev mode apply" in status())
        server = start("bun", *args)
        wait(lambda: f"{server.pid}  accounted" in status())
        assert f"{shadow.pid}  waiting" in status() and f"{worker.pid}  waiting" in status()
        build = start("bun", "test")
        wait(lambda: f"{build.pid}  waiting" in status())
        assert "Jev queued 0   Jev protected 1" in status()
        print("PASS server role protects a repeat launch only, known tests retain their local queue")
        unrelated = [start("bun", "run", task, *args[2:]) for task in ("build", "lint", "private-custom")]
        wait(lambda: all(f"{p.pid}  waiting" in status() for p in unrelated))
        wait(lambda: len(lines()) == 2)
        assert all(x not in inbox.read_text() for x in ("private", "preview", "token"))
        assert "Jev protected 1 " in status() and "Jev matches 1 " in status()
        print("PASS a preview role cannot exempt build, lint or unrelated private package scripts")
        manual = state / "policy.automatic"
        manual.touch()
        wait(lambda: "Jev mode observe" in status())
        manual_worker = start("bun", *args)
        wait(lambda: f"{manual_worker.pid}  waiting" in status())
        print("PASS manual mode suppresses role application even when enabled")
        marker.unlink()
        wait(lambda: not inbox.exists() and "Jev mode off" in status())
        assert f"{worker.pid}  waiting" in status()
        print("PASS disconnect clears the feed without releasing earlier tickets")
    finally:
        if "daemon" in locals() and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-roles-") as tmp:
    state = Path(tmp).resolve()
    marker = state / "jev-enabled"
    marker.touch()
    (state / "profiles").write_text("newtool 300 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    (state / "bin").mkdir()
    for name in ("make", "bin/newtool"):
        shutil.copy2(root / "build/worker", state / name)
    processes = []

    # A non-shell parent captures output to a file. No agent ancestry,
    # terminal or stdout pipe can grant local batch status here.
    def launch():
        fn = f"child-{len(processes)}"
        with (state / fn).open("w") as f:
            parent = sp.Popen([state / "make", "spawn"], cwd=state, stdout=f,
                              stderr=sp.STDOUT, start_new_session=True)
        processes.append(parent)
        wait(lambda: (state / fn).read_text().strip())
        return int((state / fn).read_text())

    daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
    try:
        wait(lambda: "Jev mode observe" in status())
        first = launch()
        wait(lambda: f"{first}  priority" in status() and "builder indirect" in (state / "jev-inbox-v3").read_text())
        key = (state / "jev-inbox-v3").read_text().split()[0]
        (state / "jev-roles-v3").write_text(f"{key} w 900 {int(time.time()) + 600}\n")
        wait(lambda: "Jev candidates 1" in status())
        second = launch()
        wait(lambda: f"{second}  priority" in status())
        assert "Jev queued 0   Jev protected 0" in status()
        print("PASS unfamiliar build child identified but left running in observation mode")
        (state / "jev-apply-v3").touch()
        wait(lambda: "Jev mode apply" in status())
        third = launch()
        wait(lambda: f"{third}  waiting" in status())
        assert all(f"{pid}  priority" in status() for pid in (first, second))
        assert "Jev queued 1   Jev protected 0" in status()
        assert "Jev matches 1 " in status() and "Jev promotions 1" in status()
        print("PASS opt-in only queues the new build child with a matching local parent and role")
        (state / "jev-apply-v3").unlink()
        wait(lambda: "Jev mode observe" in status())
        fourth = launch()
        wait(lambda: f"{fourth}  priority" in status())
        assert f"{third}  waiting" in status()
        (state / "meter.new").write_text("2 0 1 1 .15")
        (state / "meter.new").replace(state / "meter")
        wait(lambda: f"{third}  running" in status())
        assert "Jev queued 1   Jev protected 0" in status()
        print("PASS disabling preserves existing ticket and local controller resumes when safe")
    finally:
        if daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-terminal-") as tmp:
    state = Path(tmp).resolve()
    inbox = state / "jev-inbox-v3"
    (state / "jev-enabled").touch()
    (state / "jev-apply-v3").touch()
    (state / "profiles").write_text("node 120 1\nbun 120 1\ntsc 120 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    for name in ("node", "bun", "devq-agent", "terminal-host", "tsc", "git", "chrome"):
        shutil.copy2(root / "build/worker", state / name)
    parents = []

    def terminal(*args, parent="devq-agent", exe="node"):
        p = sp.Popen([state / parent, "agent-pty", state / exe, *args], cwd=state,
                     stdin=sp.PIPE, stdout=sp.PIPE, start_new_session=True)
        parents.append(p)
        return int(p.stdout.readline())

    script = ("node_modules/.bin/vite-node", "--config", "private.mjs", "private.ts")
    daemon = None
    try:
        prior = terminal(*script)
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: "Jev mode apply" in status())
        excluded = [terminal(*script, parent="terminal-host"), terminal(), terminal("--interactive"),
                    terminal(*script, "--watch"), terminal(*script, "--inspect"),
                    terminal("test", "--hot", exe="bun"), terminal("server.js")]
        excluded += [terminal("test", "--isolate", flag, exe="bun")
                     for flag in ("--watch", "--inspect", "--mystery")]
        worker = terminal(*script)
        test = terminal("test", "private.test.ts", exe="bun")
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
        print("PASS a dedicated DevQ terminal wrapper reports its queued child without a Jev request")
        wait(lambda: len(lines()) == 1)
        assert lines()[0].split()[1:] == [
            "node", "dependency-script", "agent", "agent-terminal", "standalone",
            "leaf", "other", "script-runner"]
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
        helper = terminal("scripts/compile.ts")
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
        wait(lambda: len(lines()) == 2)
        assert all(line.split()[4] == "agent-terminal" for line in lines())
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
        browser = terminal("detached-gate", state / "chrome", "gate", "--headless=new", exe="node")
        try:
            wait(lambda: any("accounted" in l and l.endswith("  bun") for l in status().splitlines()))
            wait(lambda: f"chrome  [1 process, parent {browser}]" in status())
            assert why(hook)["state"] == why(browser)["state"] == "clear"
            assert "Waiting 8 " in status()
            print("PASS Git hooks and detached automated Chrome count without suspending live protocols")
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
