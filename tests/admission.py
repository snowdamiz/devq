"""A single FIFO for cooperative browser launches and auto-discovered workers."""
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
cli = root / 'devq'
children = []


def start(*args):
    child = sp.Popen(args, cwd=state, env=env, text=True, start_new_session=True,
                     stdout=sp.PIPE, stderr=sp.PIPE)
    children.append(child)
    return child


def until(check, timeout=7):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            for p in children:
                if p.poll() is not None:
                    print(p.pid, p.returncode, p.stderr.read())
            raise AssertionError((check.__code__.co_firstlineno, (state / 'waiting').read_text(),
                                  (state / 'status').read_text()))
        time.sleep(.05)


def meter(pressure):
    (state / 'new').write_text(f'2 0 1 {pressure} 0.45')
    (state / 'new').replace(state / 'meter')


def queue():
    return json.loads(sp.check_output([cli, 'why', '--json'], env=env, text=True))['workers']


def expect(*jobs):
    until(lambda: [(j['pid'], j['position']) for j in queue()] ==
          [(p.pid, i + 1) for i, p in enumerate(jobs)])


def request():
    return start(cli, 'wait', 'browser')


with tempfile.TemporaryDirectory(prefix='devq-sandbox-admit-') as tmp:
    home = Path(tmp).resolve()
    env = dict(os.environ, HOME=str(home))
    state = home / '.local/state/devq'
    share = home / '.local/share/devq'
    state.mkdir(parents=True)
    share.mkdir(parents=True)
    (share / 'devqd').symlink_to(root / 'build/devqd')
    browser = state / 'Example.app/Contents/MacOS/Example'
    browser.parent.mkdir(parents=True)
    for name in (browser, state / 'compiler', state / 'unknown', state / 'large',
                 state / 'anchor', state / 'medium', state / 'small'):
        shutil.copy2(root / 'build/worker', name)
    (state / 'profiles').write_text(
        'compiler 1540 1\nanchor 1000 1\nlarge 1100 1\nmedium 600 1\nsmall 56 1\n')
    try:
        assert request().wait(timeout=3) == 3
        meter(4)
        daemon = start(root / 'build/devqd-lab', 'serve')
        until(lambda: (state / 'waiting').exists())
        anchor = start(state / 'anchor', 'idle')
        expect(anchor)
        large = start(state / 'large', 'idle')
        expect(anchor, large)
        small = start(state / 'small', 'idle')
        expect(anchor, large, small)
        meter(1)
        expect(large, small)
        assert queue()[0]['reason'] == 'memory budget'
        expect(large)
        assert os.getpriority(os.PRIO_PROCESS, small.pid) == 10
        assert large.poll() is None and small.poll() is None
        until(lambda: 'Backfilled 1 ' in (state / 'status').read_text())
        stop_fixture(anchor)
        expect()
        assert os.getpriority(os.PRIO_PROCESS, large.pid) == 10
        stop_fixture(large)
        stop_fixture(small)
        print('PASS held small worker runs while the blocked head keeps first place and resumes')
        meter(4)
        until(lambda: 'VM pressure 4' in (state / 'status').read_text())
        medium = start(state / 'medium', 'idle')
        expect(medium)
        large = start(state / 'large', 'idle')
        expect(medium, large)
        meter(1)
        expect(large)
        assert queue()[0]['reason'] == 'memory budget'
        expect()
        assert medium.poll() is None and os.getpriority(os.PRIO_PROCESS, large.pid) == 10
        until(lambda: 'Adjusted hints 1' in (state / 'status').read_text())
        small = start(state / 'small', 'idle')
        expect(small)
        assert queue()[0]['reason'] == 'memory budget'
        stop_fixture(medium)
        expect()
        stop_fixture(large)
        stop_fixture(small)
        print('PASS near-fit hint adapts once and the full running reservation blocks another start')
        meter(4)
        until(lambda: 'VM pressure 4' in (state / 'status').read_text())
        # Started earlier, but only joins once the observation window ends.
        earlier = start(state / 'unknown', 'memory')
        first = request()
        expect(first)
        second = start(state / 'compiler', 'idle')
        expect(first, second)
        expect(first, second, earlier)
        last = request()
        expect(first, second, earlier, last)
        assert [j['reason'] for j in queue()] == ['critical memory pressure'] + ['earlier worker ahead'] * 3
        until(lambda: 'Waiting 4 ' in (state / 'status').read_text())
        rows = [int(l.split()[0]) for l in (state / 'status').read_text().splitlines() if '  waiting ' in l]
        assert rows == [first.pid, second.pid, earlier.pid, last.pid]
        assert {int(l.split()[0]) for l in (state / 'held').read_text().splitlines()} == {second.pid, earlier.pid}
        print('PASS waiting menu and CLI agree on first eligibility across workers and browser requests')
        stop_fixture(first)
        expect(second, earlier, last)
        meter(1)
        # The first reservation fits alone. No smaller browser can pass the waiting worker.
        expect(earlier, last)
        assert queue()[0]['reason'] == 'memory budget' and last.poll() is None
        stop_fixture(second)
        assert last.wait(timeout=6) == 0
        expect()
        assert 'admitted' in last.stderr.read() and not last.stdout.read()
        print('PASS cancelled head advances the line and a smaller browser cannot skip a worker')
        stop_fixture(earlier)
        meter(4)
        until(lambda: 'VM pressure 4' in (state / 'status').read_text())
        pending = []
        for _ in range(4):
            pending.append(request())
            expect(*pending)
        meter(1)
        for i, p in enumerate(pending):
            assert p.wait(timeout=5) == 0
            assert all(waiter.poll() is None for waiter in pending[i + 1:])
            start(browser, '--headless')
        until(lambda: (state / 'status').read_text().count('  tree ') == 4)
        print('PASS healthy controller admits four concurrent browser trees in request order')
        meter(4)
        until(lambda: 'VM pressure 4' in (state / 'status').read_text())
        stranded = request()
        expect(stranded)
        daemon.terminate()
        assert daemon.wait(timeout=4) == 0 and stranded.wait(timeout=27) == 3
        assert not (state / 'browser.sock').exists() and not (state / 'held').read_text()
        print('PASS controller loss never grants a launch or leaves a stopped browser client')
    finally:
        for p in reversed(children):
            stop_fixture(p)
