"""A crash or upgrade keeps paused jobs paused, in order. Turning DevQ off still releases them."""
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
cli, lab = root / 'devq', root / 'build/devqd-lab'
children = []


def start(*args, **options):
    child = sp.Popen(args, cwd=state, env=env, text=True, start_new_session=True,
                     stdout=sp.PIPE, stderr=sp.PIPE, **options)
    children.append(child)
    return child


def until(check, timeout=15):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError((check.__code__.co_firstlineno, report()))
        time.sleep(.04)


def report():
    return (state / 'status').read_text() if (state / 'status').exists() else ''


def meter(pressure):
    (state / 'new').write_text(f'2 0 1 {pressure} 0.3')
    (state / 'new').replace(state / 'meter')


def stat(pid):
    return sp.run(['ps', '-o', 'stat=', '-p', str(pid)], capture_output=True, text=True).stdout.strip()


def queue():
    r = sp.run([cli, 'why', '--json'], env=env, text=True, capture_output=True)
    return json.loads(r.stdout)['workers'] if r.returncode == 0 else []


def controller():
    # The log is a file, as with launchd. A pipe would close with this fixture.
    with (state / 'errors').open('w') as log:
        p = sp.Popen([lab, 'serve'], cwd=state, env=env, stderr=log)
    children.append(p)
    until(lambda: (state / 'waiting').exists() and (state / 'waiting').read_text().split()[1] == str(p.pid))
    return p


def crash(p):
    p.kill()
    p.wait()


with tempfile.TemporaryDirectory(prefix='devq-sandbox-restart-') as tmp:
    home = Path(tmp).resolve()
    env = dict(os.environ, HOME=str(home))
    state, share = home / '.local/state/devq', home / '.local/share/devq'
    state.mkdir(parents=True)
    share.mkdir(parents=True)
    (share / 'devqd').symlink_to(root / 'build/devqd')
    for name in ('bun', 'finch'):
        shutil.copy2(root / 'build/worker', state / name)
    (state / 'profiles').write_text('finch 200 1\n')
    try:
        meter(4)
        daemon = controller()
        workers = []
        for i in range(3):
            workers.append(start('./finch', 'gate'))
            until(lambda: len(queue()) == i + 1)
        wrapped = start(cli, 'run', '--', './bun', 'test', 'escape')
        until(lambda: len(queue()) == 4)
        browser = start(cli, 'wait', 'browser')
        until(lambda: len(queue()) == 5)
        workers.append(start('./finch', 'gate'))
        until(lambda: len(queue()) == 6)
        before = queue()
        order = [w['pid'] for w in before]
        assert order == [p.pid for p in workers[:3]] + [wrapped.pid, browser.pid, workers[3].pid]
        journal = (state / 'held').read_text()

        rehearsal = sp.run([lab, 'adoptable'], cwd=state, env=env, capture_output=True, text=True)
        assert rehearsal.returncode == 0 and 'can keep 4 paused workers and 6 queue places' in rehearsal.stderr
        assert (state / 'held').read_text() == journal and all(stat(p.pid).startswith('T') for p in workers)
        print('PASS a rehearsal reads the live queue and changes nothing')

        crash(daemon)
        time.sleep(1.5)
        assert all(stat(p.pid).startswith('T') for p in workers)
        meter(1)  # Room for work must not turn the restart into a stampede.
        meter(4)
        daemon = controller()
        until(lambda: len(queue()) == 6)
        time.sleep(1)
        after = queue()
        assert [w['pid'] for w in after] == order and all(stat(p.pid).startswith('T') for p in workers)
        assert all(b['wait_seconds'] > a['wait_seconds'] for a, b in zip(before, after))
        assert 'kept 4 paused workers and 6 queue places' in (state / 'errors').read_text()
        assert wrapped.poll() is None and browser.poll() is None and not (state / 'started').exists()
        print('PASS a killed controller hands over paused jobs, wrappers and browsers in order')

        crash(daemon)
        gone, moved = workers[0], workers[1]
        gone.kill()
        gone.wait()
        moved.send_signal(signal.SIGCONT)
        daemon = controller()
        until(lambda: len(queue()) == 4)
        assert not stat(moved.pid).startswith('T')
        print('PASS workers that ended or resumed meanwhile leave the queue')

        meter(1)
        until(lambda: not queue())
        assert browser.wait(timeout=5) == 0
        (state / 'finish').touch()
        assert wrapped.communicate(timeout=5)[0] == 'clean output\n'
        assert all(p.wait(timeout=5) == 23 for p in workers[1:])
        print('PASS adopted jobs run to completion through normal admission')

        (state / 'finish').unlink()
        meter(4)
        last = start('./finch', 'gate')
        until(lambda: len(queue()) == 1 and stat(last.pid).startswith('T'))
        daemon.terminate()
        assert daemon.wait(timeout=5) == 0 and not stat(last.pid).startswith('T')
        assert not (state / 'held').read_bytes()
        print('PASS a normal stop still releases every worker')
    finally:
        (state / 'finish').touch()
        for p in reversed(children):
            stop_fixture(p)
