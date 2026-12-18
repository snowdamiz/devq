"""Exercise the controller side with real processes and no credentials or network."""
from pathlib import Path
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
    inbox = state / "jev-inbox"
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
        wait(lambda: len(lines()) == 2)
        text = inbox.read_text()
        assert "bun test " in text and "other unknown " in text
        assert all(x not in text for x in ["private", "token", str(state)])
        assert inbox.stat().st_mode & 0o077 == 0
        print("PASS Jev opt-in includes existing profiled and light workers without private strings")
        worker = start("rustc", "memory")
        wait(lambda: any(" rustc " in l for l in lines()))
        key = next(l.split()[0] for l in lines() if " rustc " in l)
        (state / "jev-hints").write_text(f"{key} m {int(time.time()) + 600}\n")
        wait(lambda: f"{worker.pid}  waiting" in status() and "jev-ram" in status())
        assert "critical memory pressure" in status()
        marker.unlink()
        wait(lambda: not inbox.exists() and "jev-ram" not in status())
        assert f"{worker.pid}  waiting" in status()
        print("PASS Jev hints hot-load and detach without overriding pressure or releasing held work")
        daemon.terminate()
        daemon.wait(timeout=5)
        (state / "patterns").write_text(f"{key} 41 100 2 5 {int(time.time())}\n")
        marker.touch()
        daemon = sp.Popen([root / "build/devqd-lab", "serve"], cwd=state)
        wait(lambda: "learned" in status() and any(l.startswith(key + " ") for l in lines()))
        assert "jev-ram" not in status()
        print("PASS a pre-Jev learned shape reaches the new inbox and retains its local forecast")
    finally:
        if "daemon" in locals() and daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=5)
        for p in reversed(processes):
            stop_fixture(p)
