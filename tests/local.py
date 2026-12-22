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
        if time.monotonic() > limit:
            raise AssertionError((check.__code__.co_firstlineno, status()))
        time.sleep(.05)


def status():
    return (state / "status").read_text() if (state / "status").exists() else ""


with tempfile.TemporaryDirectory(prefix="devq-sandbox-ipc-") as tmp:
    state = Path(tmp).resolve()
    (state / "profiles").write_text("tool 128 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    shutil.copy2(root / "build/worker", state / "tool")
    processes = []
    endpoints = []
    daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
    try:
        wait(lambda: "Admission " in status())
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
        print("PASS Local admission preserves attached service IPC and still queues independent commands")
    finally:
        if daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)
        for fd in endpoints:
            fd.close()


with tempfile.TemporaryDirectory(prefix="devq-sandbox-terminal-") as tmp:
    state = Path(tmp).resolve()
    (state / "profiles").write_text("node 120 1\nbun 120 1\ntsc 120 1\n")
    (state / "meter").write_text("2 0 1 4 .65")
    for name in ("esbuild", "node", "bun", "devq-agent", "terminal-host", "tsc", "git", "chrome", "fresh-viewer"):
        shutil.copy2(root / "build/worker", state / name)
    parents = []

    def terminal(*args, parent="devq-agent", exe="node"):
        p = sp.Popen([state / parent, "agent-pty", state / exe, *args], cwd=state,
                     stdin=sp.PIPE, stdout=sp.PIPE, start_new_session=True)
        parents.append(p)
        return int(p.stdout.readline())

    script = ("node_modules/.bin/vite-node", "--config", "example.mjs", "example.ts")
    daemon = None
    try:
        module = terminal("/sample/node_modules/runner/lib/worker.js")
        package = terminal("node_modules/.bin/runner", "test", "--reporter=private")
        family = terminal("node_modules/.bin/vite-node", ".audit/check.ts", "--fixture-helper")
        prior = terminal(*script)
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: "Admission " in status())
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
        wait(lambda: any(f"{family}  accounted" in row and "family" in row and "2 processes" in row
                         for row in status().splitlines()))
        print("PASS the observed script and its only helper appear once as a family")
        assert all(f"{pid}  accounted" in status() for pid in (prior, module, package))
        assert "Waiting 3 " in status()
        assert all(f"{pid}  " not in status() for pid in excluded)
        for pid in excluded + [prior] + [p.pid for p in parents]:
            row = sp.check_output(["ps", "-p", str(pid), "-o", "state=,nice="], text=True).split()
            assert "T" not in row[0] and int(row[1]) == 0, (pid, row)
        print("PASS only fresh dedicated agent batch terminals queue")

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
        # A wrapped test has not started yet, so the wrapper itself is in line.
        assert held.pop() == iso_wrapper and f"{iso_wrapper}  waiting" in status()
        assert sp.run(["pgrep", "-P", str(iso_wrapper)], stdout=sp.DEVNULL).returncode == 1
        assert all(f"{pid}  waiting" in status() for pid in held)
        assert why(human)["state"] == "clear"
        for pid in (human, shell_job, shell_wrapper, iso_wrapper, helper):
            row = sp.check_output(["ps", "-p", str(pid), "-o", "state=,nice="], text=True).split()
            assert "T" not in row[0] and int(row[1]) == 0, (pid, row)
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
        alternate = terminal("detached-gate", state / "fresh-viewer", "gate", "--headless=new", exe="node")
        try:
            wait(lambda: f"fresh-viewer  [1 process, parent {alternate}]" in status())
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
            assert "Waiting 8 " in status()
            print("PASS DevQ groups a new browser name and Chrome without suspending either or Git hooks")
        finally:
            (state / "finish").touch()
        wait(lambda: "chrome  [" not in status())
        (state / "meter.new").write_text("2 0 1 1 .15")
        (state / "meter.new").replace(state / "meter")
        wait(lambda: all(f"{pid}  running" in status() for pid in (worker, test, wrapped, *held, compiler)))
        assert "Released 8 " in status()
        late = int(sp.check_output(["pgrep", "-P", str(iso_wrapper)]))
        wait(lambda: f"{late}  running" in status())
        print("PASS terminal workers resume on recovery without stopping their agent sessions")
    finally:
        if daemon and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in parents:
            p.stdin.close()
        for p in parents:
            p.wait(timeout=5)
