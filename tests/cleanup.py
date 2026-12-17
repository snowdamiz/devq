"""Dispose only of processes launched by the current test."""
import os
import signal
import time


def stop_fixture(process):
    # Wrappers and worker launchers use start_new_session=True. A stopped
    # grandchild can outlive its leader if only the leader is killed.
    group = None
    try:
        if process.poll() is None:
            pid = process.pid
            if os.getpgid(pid) == pid and os.getsid(pid) == pid:
                group = pid
                os.killpg(group, signal.SIGKILL)
            else:
                process.kill()
    except ProcessLookupError:
        pass
    process.wait(timeout=3)
    if group:
        deadline = time.monotonic() + 3
        while True:
            try:
                os.killpg(group, 0)
            except ProcessLookupError:
                break
            except PermissionError:
                # A disappearing group can briefly reject a signal-zero check.
                # Still require ESRCH before treating teardown as complete.
                pass
            if time.monotonic() >= deadline:
                raise AssertionError(f"Fixture group {group} survived teardown")
            time.sleep(.025)
