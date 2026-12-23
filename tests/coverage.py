"""Real session detachment, safe Git handling and shared FIFO in a private lab."""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess as sp
import sys
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
client = root / 'build/devqd'
children = []
detached = []


def wait(predicate):
    deadline = time.monotonic() + 8
    while not predicate():
        if time.monotonic() > deadline:
            raise AssertionError((predicate.__code__.co_firstlineno, status()))
        time.sleep(.05)


def status():
    return (state / 'status').read_text() if (state / 'status').exists() else ''


def pressure(value):
    (state / 'new').write_text(f'2 0 1 {value} .65')
    (state / 'new').replace(state / 'meter')


def start(*args):
    child = sp.Popen(args, cwd=work, start_new_session=True, stdin=sp.DEVNULL,
                     stdout=sp.PIPE, stderr=sp.PIPE, text=True)
    children.append(child)
    return child


def orphan(*args):
    # The launcher exits before the scanner sees the new session. The
    # executable is a copy of the disposable worker unique to this lab.
    launch = """import subprocess as sp, sys
p = sp.Popen(sys.argv[1:], start_new_session=True, stdin=sp.DEVNULL,
             stdout=sp.DEVNULL, stderr=sp.DEVNULL)
print(p.pid, flush=True)
"""
    pid = int(sp.check_output([sys.executable, '-c', launch, bun, *args], cwd=work))
    detached.append(pid)
    wait(lambda: identity(pid))
    return pid


def identity(pid):
    row = sp.run(['ps', '-p', str(pid), '-o', 'ppid=,pgid=,comm='],
                 capture_output=True, text=True).stdout.split(None, 2)
    return len(row) == 3 and row[:2] == ['1', str(pid)] and row[2].strip() == str(bun)


def why(*args):
    return json.loads(sp.check_output([client, 'client', state, 'why', '--json', *args]))


def expect(*pids):
    wait(lambda: [w['pid'] for w in why()['workers']] == list(pids))


with tempfile.TemporaryDirectory(prefix='devq-sandbox-coverage-') as tmp:
    state = Path(tmp).resolve()
    work = state / 'bin'
    work.mkdir()
    bun, git = work / 'bun', work / 'git'
    for exe in [bun, git, work / 'bun.native']:
        shutil.copy2(root / 'build/worker', exe)
    (state / 'profiles').write_text('bun 64 1\ngit 64 1\n')
    pressure(4)
    try:
        daemon = sp.Popen([root / 'build/devqd-lab', 'serve'], cwd=state)
        wait(lambda: 'System ' in status() and 'Unassigned ' in status())
        watcher = orphan('test', '--watch')
        service = orphan('serve')
        tests = [orphan('test', '--isolate') for _ in range(3)]
        expect(*tests)
        assert all(why(str(pid))['state'] == 'waiting' for pid in tests)
        assert all(why(str(pid))['state'] == 'clear' for pid in (watcher, service))
        print('PASS three detached tests queued, unrelated session and watch mode untouched', flush=True)

        # Same disposable executable, different launch evidence. The original
        # launcher has exited before we inspect these process groups.
        debug = orphan('idle', '--remote-debugging-port=9222')
        single = orphan('idle', '--headless')
        renderer = orphan('idle', '--headless', '--remote-debugging-pipe', '--type=renderer')
        engine = orphan('idle', '--headless=new', '--remote-debugging-pipe')
        wait(lambda: any(row.split()[0] == str(engine) and 'tree' in row and 'parent 1]' in row
                         for row in status().splitlines() if row.strip()))
        assert all(f'{pid}  accounted' not in status() for pid in (debug, single, renderer))
        assert all(why(str(pid))['state'] == 'clear' for pid in (engine, debug, single, renderer))
        expect(*tests)
        print('PASS orphan automation is accounted once, single flags and renderers stay out', flush=True)

        reader = start(git, '-C', '.', 'log')
        expect(*tests, reader.pid)
        commit = start(git, 'commit')
        transfer = start(git, 'fetch')
        wait(lambda: f'{transfer.pid}  accounted ' in status())
        expect(*tests, reader.pid)
        # Fixtures inherit the priority of this run, so compare with it.
        usual = os.getpriority(os.PRIO_PROCESS, 0)
        assert all(p.poll() is None and os.getpriority(os.PRIO_PROCESS, p.pid) == usual
                   for p in (commit, transfer))
        print('PASS Git reader waits, commit stays protected and live fetch is accounted', flush=True)

        # A separate executable records its first instruction and cwd. A
        # launch request must wait before a Git process could acquire a lock.
        probe = work / 'probe' / 'git'
        probe.parent.mkdir()
        probe.write_text('#!/bin/sh\necho "$1" >> invoked\nexit 23\n')
        probe.chmod(0o700)
        fetch = start(client, 'client', state, 'run', '--', probe, 'fetch')
        expect(*tests, reader.pid, fetch.pid)
        browser = start(client, 'client', state, 'wait', 'browser')
        expect(*tests, reader.pid, fetch.pid, browser.pid)
        wait(lambda: 'Git launch' in status() and 'Browser launch' in status())
        assert not (work / 'invoked').exists()
        assert why(str(fetch.pid))['state'] == 'waiting'
        assert str(fetch.pid) not in [l.split()[0] for l in (state / 'held').read_text().splitlines()]
        pressure(1)
        wait(lambda: fetch.poll() is not None)
        assert fetch.returncode == 23 and (work / 'invoked').read_text() == 'fetch\n'
        notices = fetch.stderr.read()
        assert 'Git launch waiting' in notices and 'Git launch admitted' in notices
        assert browser.wait(timeout=6) == 0
        expect()
        assert not (state / 'held').read_bytes()
        print('PASS one FIFO, pre-exec Git wait, exact cwd and exit, automatic release', flush=True)

        pressure(4)
        wait(lambda: 'VM pressure 4' in status())
        push = start(client, 'client', state, 'run', '--', probe, 'push', 'origin')
        expect(push.pid)
        assert why(str(push.pid))['state'] == 'waiting'
        assert (work / 'invoked').read_text() == 'fetch\n'
        pressure(1)
        assert push.wait(timeout=6) == 23 and (work / 'invoked').read_text() == 'fetch\npush\n'
        print('PASS wrapped push waits before the transfer or its hooks start', flush=True)
        pressure(4)
        wait(lambda: 'VM pressure 4' in status())
        pending = start(client, 'client', state, 'run', '--', probe, 'clone')
        expect(pending.pid)
        pending.terminate()
        pending.wait(timeout=3)
        expect()
        assert (work / 'invoked').read_text() == 'fetch\npush\n'
        print('PASS cancelled Git request never starts', flush=True)

        runner = sp.Popen([bun, 'test', '--isolate', 'deadline'], cwd=work, start_new_session=True,
                          stdin=sp.PIPE, stdout=sp.PIPE, text=True)
        children.append(runner)
        expect(runner.pid)
        pressure(1)
        wait(lambda: f'{runner.pid}  running ' in status())
        pressure(4)
        wait(lambda: 'VM pressure 4' in status())
        runner.stdin.write('g')
        runner.stdin.flush()
        helpers = [int(runner.stdout.readline()) for _ in range(4)]
        peer = start(bun, '--no-env-file', '--eval', 'unrelated')
        wait(lambda: f'{peer.pid}  waiting ' in status() and
             all(f'{pid}  accounted ' in status() for pid in helpers))
        expect(peer.pid)
        (work / 'complete').touch()
        assert runner.wait(timeout=4) == 0
        print('PASS queued test runs four timed children together while an unrelated job waits', flush=True)
        wait(lambda: 'Completed/min 1\n' in status())
        peer.kill()
        peer.wait(timeout=3)
        expect()
        assert 'Completed/min 1\n' in status()
        print('PASS one worker exit counted, helper exits and queued cancellations excluded', flush=True)
    finally:
        if daemon.poll() is None:
            daemon.terminate()
            daemon.wait(timeout=4)
        for process in reversed(children):
            stop_fixture(process)
        for pid in detached:
            if identity(pid):
                os.kill(pid, signal.SIGKILL)
                wait(lambda: not identity(pid))
