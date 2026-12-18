"""Agent-facing CLI contract. All workers and status files belong to this test."""
from pathlib import Path
from cleanup import stop_fixture
import json
import os
import shutil
import subprocess as sp
import tempfile
import time

root = Path(__file__).resolve().parents[1]
cli = root / "devq"
lab = root / "build/devqd-lab"


def wait_until(check, timeout=4):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() > deadline:
            raise AssertionError(f"Timed out waiting for {check!r}")
        time.sleep(.04)


with tempfile.TemporaryDirectory(prefix="devq-sandbox-agents-") as tmp:
    home = Path(tmp).resolve()
    state = home / ".local/state/devq"
    share = home / ".local/share/devq"
    live = state.with_name("lab")
    live.mkdir(parents=True)
    state.symlink_to(live, target_is_directory=True)
    share.mkdir(parents=True)
    (share / "devqd").symlink_to(root / "build/devqd")
    env = dict(os.environ, HOME=str(home))

    def command(*args, code=0):
        p = sp.run([cli, *map(str, args)], cwd=state, env=env, capture_output=True,
                   text=True, timeout=4)
        assert p.returncode == code, (args, p.returncode, p.stdout, p.stderr)
        return p

    def why(pid, code=0):
        return json.loads(command("why", "--json", pid, code=code).stdout)

    for args in [("run", "--help"), ("why", "-h"), ("--help",), ("help",)]:
        result = command(*args)
        assert 'devq' in result.stdout and not result.stderr
    assert command("run", "--", "/bin/echo", "--help").stdout == "--help\n"
    forwarded = dict(d="build output", state="ready", id="task", domain="host", plist="config")
    env.update(forwarded)
    assert command("run", "--", "/bin/sh", "-c", 'echo "$d/$state/$id/$domain/$plist"').stdout == "/".join(forwarded.values()) + "\n"
    for name in forwarded:
        env.pop(name)
    print("PASS wrapper leaves exported command variables intact", flush=True)
    command("run", "--bogus", code=2)
    command("run", "--", "no-such-devq-command", code=127)
    print("PASS CLI discovery, option boundaries and command exit codes", flush=True)

    (state / "profiles").write_text("heron 800 1\n")
    (state / "meter").write_text("55 80 22 4 1")
    shutil.copy2(root / "build/worker", state / "heron")
    controller = sp.Popen([lab, "serve"], cwd=state, env=env)
    jobs = []
    try:
        wait_until(lambda: (state / 'waiting').exists())
        assert why(os.getpid())["state"] == "clear"
        dead = sp.Popen(["/usr/bin/true"])
        dead.wait()
        for pid in (dead.pid, 2147483647):
            data = why(pid, code=3)
            assert data["state"] == "unknown" and data["reason"] == "pid_unavailable"
            assert not data["workers"] and data["root_pid"] == pid
            assert 'session' in command("why", pid, code=3).stdout
        assert "session" in command("why", "session-id", code=2).stderr
        print("PASS exited, missing and invalid PIDs cannot be mistaken for clear", flush=True)

        wait_until(lambda: (state / 'status').exists())
        time.sleep(.65)  # The controller intentionally skips holding its startup population.
        def start(name, *cmd):
            with (state / name).open("w") as out:
                p = sp.Popen([cli,"run","--",*cmd], cwd=state, env=env, stdout=sp.PIPE,
                             stderr=out, text=True, start_new_session=True)
            jobs.append(p)
            return p

        a = start("first", "/bin/sh", "-c",
                  './heron gate & worker=$!; wait "$worker"; exit "$?"')
        b = start("second", "./heron", "gate")
        def messages(name):
            return (state / name).read_text()
        wait_until(lambda: "Automatic resume" in messages("first") and
                           "Automatic resume" in messages("second"))
        one = why(a.pid)["workers"]
        two = why(b.pid)["workers"]
        assert len(one) == len(two) == 1
        assert {one[0]["position"], two[0]["position"]} == {1,2}
        assert one[0]["pid"] != two[0]["pid"]
        assert str(one[0]["pid"]) not in messages("second")
        assert str(two[0]["pid"]) not in messages("first")
        assert len(why(os.getpid())["workers"]) == 2
        print("PASS two concurrent agent invocations, nested worker ownership and no cross-talk", flush=True)

        # Simulate telemetry loss without stopping the lab or touching the live Mac.
        # Disconnect only the client symlink. The lab keeps its original working directory.
        moved = state.with_name("saved")
        state.rename(moved)
        state.mkdir()
        try:
            wait_until(lambda: "unavailable" in (moved / "first").read_text())
            assert "hold cleared" not in (moved / "first").read_text()
            assert why(a.pid, code=3)["state"] == "unknown"
        finally:
            state.rmdir()
            moved.rename(state)
        wait_until(lambda: messages("first").count("Automatic resume") == 2)
        assert messages("first").count("unavailable") == 1
        print("PASS previously announced holds report lost and restored queue data", flush=True)

        (state / "meter.next").write_text("2 0 1 1 0.3")
        (state / "meter.next").replace(state / "meter")
        # The first worker can run while the second still needs its reservation.
        wait_until(lambda: "hold cleared" in messages("first") or "hold cleared" in messages("second"))
        (state / "finish").touch()
        for p, records in [(a, one), (b, two)]:
            stdout = p.communicate(timeout=5)[0].splitlines()
            assert p.returncode == 23 and len(stdout) == 2 and stdout[1] == "clean output"
            assert int(stdout[0]) == records[0]["pid"]
        print("PASS both original commands resume exactly once and preserve output and exit status")
    finally:
        (state / "finish").touch()
        for p in jobs:
            stop_fixture(p)
        stop_fixture(controller)
