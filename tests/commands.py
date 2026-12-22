"""Wrapped tests wait before they start, once, and survive a controller restart."""
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
cli = root / 'devq'
children = []


def start(*args, **options):
    child = sp.Popen(args, cwd=state, env=env, text=True, start_new_session=True,
                     stdout=sp.PIPE, stderr=sp.PIPE, **options)
    children.append(child)
    return child


def until(check, timeout=12):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError((check.__code__.co_firstlineno, started(), report()))
        time.sleep(.04)


def report():
    return (state / 'status').read_text() if (state / 'status').exists() else ''


def started():
    path = state / 'started'
    return [int(x) for x in path.read_text().split()] if path.exists() else []


def meter(pressure, load=2, cpu=.45):
    (state / 'new').write_text(f'{load} 0 1 {pressure} {cpu}')
    (state / 'new').replace(state / 'meter')
    until(lambda: f'VM pressure {pressure}' in report() and f'Load {load}.00' in report())


def queue():
    return json.loads(sp.check_output([cli, 'why', '--json'], env=env, text=True))['workers']


def counter(name):
    return int(report().split(name + ' ')[1].split()[0])


def controller():
    p = start('/bin/sh', '-c', 'ulimit -Sn 256; exec "$0" serve', root / 'build/devqd-lab')
    until(lambda: (state / 'waiting').exists() and f'[{p.pid} ' in report())
    time.sleep(.7)
    return p


def run():
    return start(cli, 'run', '--', './bun', 'test', 'escape')


def reset():
    (state / 'finish').touch()
    for p in children:
        if p is not daemon:
            stop_fixture(p)
    children[:] = [daemon]
    until(lambda: counter('Managed') == 0 and not queue())
    (state / 'finish').unlink()
    (state / 'started').unlink(missing_ok=True)


with tempfile.TemporaryDirectory(prefix='devq-sandbox-run-') as tmp:
    home = Path(tmp).resolve()
    env = dict(os.environ, HOME=str(home))
    state = home / '.local/state/devq'
    share = home / '.local/share/devq'
    state.mkdir(parents=True)
    share.mkdir(parents=True)
    (share / 'devqd').symlink_to(root / 'build/devqd')
    for name in ('bun', 'compiler', 'heron'):
        shutil.copy2(root / 'build/worker', state / name)
    (state / 'check.sh').write_text(f'"{cli}" run -- ./bun test escape\nexit $?\n')
    (state / 'profiles').write_text('compiler 1200 1\n')
    try:
        (state / 'finish').touch()
        offline = run()
        assert offline.communicate(timeout=5)[0] == 'clean output\n' and offline.returncode == 23
        for name in ('finish', 'started'):
            (state / name).unlink()
        print('PASS a stopped controller never delays a wrapped test')
        (state / 'meter').write_text('2 0 1 4 0.45')
        daemon = controller()
        waiting = []
        for i in range(6):
            waiting.append(run())
            until(lambda: len(queue()) == i + 1)
        time.sleep(2.5)  # Longer than the observation window that used to let them all through.
        assert not started()
        assert [w['pid'] for w in queue()] == [p.pid for p in waiting]
        until(lambda: 'bun launch' in report() and counter('Waiting') == 6)
        meter(1)
        until(lambda: len(started()) == 6)
        until(lambda: counter('Managed') == 6)
        time.sleep(2.2)
        assert counter('Queued since start') == 6 and counter('Released') == 6 and not queue()
        parents = [int(sp.check_output(['ps', '-o', 'ppid=', '-p', str(p)])) for p in started()]
        assert parents == [p.pid for p in waiting]
        assert all(os.getpriority(os.PRIO_PROCESS, p) == 10 for p in started())
        (state / 'finish').touch()
        for p in waiting:
            out, err = p.communicate(timeout=5)
            assert out == 'clean output\n' and p.returncode == 23
            assert 'Command launch waiting (' in err and 'admitted after' in err
        print('PASS six parallel tests wait before starting, run in order and queue only once')
        reset()

        meter(4)
        before = counter('Queued since start')
        nested = start(cli, 'run', '--', '/bin/sh', 'check.sh')
        until(lambda: len(queue()) == 1)
        meter(1)
        until(lambda: len(started()) == 1 and counter('Managed') == 1)
        assert counter('Queued since start') == before + 1
        print('PASS a nested wrapper uses its parent admission')
        reset()

        meter(4)
        cancelled = run()
        until(lambda: len(queue()) == 1)
        cancelled.send_signal(signal.SIGTERM)
        assert cancelled.wait(timeout=3) == -signal.SIGTERM
        until(lambda: not queue())
        launcher = start('/bin/sh', '-c', f'"{cli}" run -- ./bun test escape >detached 2>&1 &')
        assert launcher.wait(timeout=3) == 0
        until(lambda: len(queue()) == 1)
        time.sleep(2.5)
        assert len(queue()) == 1 and not started()
        meter(1)
        until(lambda: len(started()) == 1)
        print('PASS cancelling starts nothing and a detached test outlives its launcher')
        reset()

        meter(4)
        crowd = []
        here = os.getcwd()
        os.chdir(state)
        for _ in range(200):
            s = socket.socket(socket.AF_UNIX)
            s.settimeout(6)
            s.connect('run.sock')
            crowd.append(s)
            time.sleep(.01)
        os.chdir(here)
        assert all(s.recv(1) not in (b'', b'\0') for s in crowd)
        assert len(queue()) == 200
        for s in crowd:
            s.close()
        until(lambda: not queue())
        print('PASS two hundred waiting commands all stay connected')
        reset()

        meter(1, load=33, cpu=1)
        big = start(cli, 'run', '--', './compiler', 'gate')
        until(lambda: queue() and queue()[0]['reason'] == 'high load')
        until(lambda: 'high load' in report())
        big.terminate()
        until(lambda: not queue())
        print('PASS load that shrinks the budget is named as the reason')
        reset()

        meter(1, load=40, cpu=1)
        ordinary = [run() for _ in range(2)]
        until(lambda: len(queue()) == 2)
        time.sleep(1)
        assert not started()
        urgent = start(cli, 'run', '--expedite', '--', './bun', 'test', 'escape')
        until(lambda: len(started()) == 1)
        parent = int(sp.check_output(['ps', '-o', 'ppid=', '-p', str(started()[0])]))
        assert parent == urgent.pid
        until(lambda: 'bun [expedited]' in report())
        assert os.getpriority(os.PRIO_PROCESS, started()[0]) == os.getpriority(os.PRIO_PROCESS, 0)
        # Not recognized as heavy, so it starts at once. Its worker must not be parked.
        direct = start(cli, 'run', '--expedite', './heron', 'memory')
        until(lambda: 'heron [expedited]' in report())
        time.sleep(1)
        assert [w['pid'] for w in queue()] == [p.pid for p in ordinary]
        direct.terminate()
        meter(4)
        held = start(cli, 'run', '--expedite', '--', './bun', 'test', 'escape')
        until(lambda: len(queue()) == 3)
        assert queue()[0]['pid'] == held.pid
        until(lambda: 'bun launch [expedited]' in report())
        print('PASS an expedited command passes a blocked queue and waits first under critical pressure')
        reset()

        meter(4)
        survivor = run()
        until(lambda: len(queue()) == 1)
        daemon.kill()
        daemon.wait()
        time.sleep(3)
        assert survivor.poll() is None and not started()
        daemon = controller()
        until(lambda: len(queue()) == 1 and queue()[0]['pid'] == survivor.pid)
        assert not started()
        daemon.terminate()
        assert daemon.wait(timeout=4) == 0 and not (state / 'run.sock').exists()
        gone = time.monotonic()
        until(lambda: len(started()) == 1, timeout=26)
        assert time.monotonic() - gone > 15
        (state / 'finish').touch()
        out, err = survivor.communicate(timeout=5)
        assert out == 'clean output\n' and survivor.returncode == 23 and 'without it' in err
        print('PASS a restart keeps the command waiting and a lost controller lets it run')
    finally:
        (state / 'finish').touch()
        for p in reversed(children):
            stop_fixture(p)
