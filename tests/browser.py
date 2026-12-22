"""Exercise two automated browser trees, a personal app and a competing job."""
import csv
import json
import os
from pathlib import Path
import select
import signal
import shutil
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
lab = root / 'build/devqd-lab'
client = root / 'build/devqd'
jobs = []


def wait(check, timeout=7):
    end = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= end:
            raise AssertionError((check.__code__.co_firstlineno, report()))
        time.sleep(.05)


def report():
    return (state / 'status').read_text() if (state / 'status').exists() else ''


def tree_rows():
    return {int(line.split()[0]): line.split() for line in report().splitlines()
            if ' tree ' in line and line.split()[0].isdigit()}


def launch(*args):
    p = sp.Popen(args, cwd=state, start_new_session=True, stdout=sp.PIPE, text=True)
    jobs.append(p)
    return p


def browser(mode, *args, executable=None):
    p = launch(executable or engine, mode, *args)
    assert select.select([p.stdout], [], [], 4)[0]
    return p, int(p.stdout.readline())


def why(pid):
    raw = sp.check_output([client, 'client', state, 'why', '--json', str(pid)], text=True)
    return json.loads(raw)['state']


def state_of(pid):
    return sp.check_output(['/bin/ps', '-p', str(pid), '-o', 'stat='], text=True).strip()


def unchanged(*pids):
    for pid in pids:
        assert not state_of(pid).startswith('T') and os.getpriority(os.PRIO_PROCESS, pid) == baseline


with tempfile.TemporaryDirectory(prefix='devq-sandbox-browser-') as tmp:
    state = Path(tmp).resolve()
    engine = state / 'Example.app/Contents/MacOS/Google Chrome'
    alternate = state / 'Other.app/Contents/MacOS/Example'
    helper = state / 'Example.app/Contents/Frameworks/Renderer'
    plain = state / 'bin/newtool'
    competitor = state / 'compiler'
    for binary in (engine, alternate, helper, plain, competitor):
        binary.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root / 'build/worker', binary)
    (state / 'profiles').write_text('compiler 1475 1\n')
    (state / 'meter').write_text('2 0 1 1 0.5')
    baseline = os.getpriority(os.PRIO_PROCESS, 0)
    try:
        first, child = browser('spawn', '--headless=new', '--private-flag=NOT_FOR_STATUS')
        personal, private = browser('render', '--remote-debugging-port=9876')
        controller = sp.Popen([lab, 'serve'], cwd=state)
        jobs.append(controller)
        wait(lambda: first.pid in tree_rows())
        second, renderer = browser('render', *(['--option'] * 52), '--remote-debugging-pipe')
        wait(lambda: set(tree_rows()) == {first.pid, second.pid})
        rows = tree_rows()
        assert all(45 <= int(r[3]) < 65 and '[2 processes,' in ' '.join(r) for r in rows.values())
        assert all(f'{pid}  ' not in report() for pid in (child, renderer, personal.pid, private))
        assert 'NOT_FOR_STATUS' not in report()
        unchanged(first.pid, child, second.pid, renderer, personal.pid, private)
        print('PASS automated app trees include nested helpers once and exclude a personal browser')
        history = state / 'history.csv'
        wait(lambda: history.exists() and len(history.read_text().splitlines()) > 1)
        with history.open() as file:
            charged = float(list(csv.DictReader(file))[-1]['charged_mib'])
        assert abs(charged - sum(int(r[3]) for r in rows.values())) <= 4, charged
        task = launch(competitor, 'gate')
        wait(lambda: why(task.pid) == 'waiting')
        assert why(first.pid) == why(second.pid) == why(personal.pid) == 'clear'
        unchanged(first.pid, child, second.pid, renderer, personal.pid, private)
        # Let the fixture launcher reap its own worker, then confirm exit.
        assert os.getpgid(child) == first.pid and os.getsid(child) == first.pid
        os.kill(child, signal.SIGTERM)
        assert first.wait(timeout=3) == 0
        wait(lambda: why(task.pid) == 'clear' and not state_of(task.pid).startswith('T'))
        (state / 'finish').touch()
        assert task.wait(timeout=3) == 23
        print('PASS actual browser footprint gates a new job, matches history and releases on exit')
        busy, busy_helper = browser('busy-render', '--headless', executable=alternate)
        outside, external = browser('busy-render')
        (state / 'new').write_text('55 80 22 4 1')
        (state / 'new').replace(state / 'meter')
        wait(lambda: busy.pid in tree_rows() and float(tree_rows()[busy.pid][2]) > .05
             and 'Admission waiting' in report())
        assert first.pid not in tree_rows() and why(busy.pid) == 'clear'
        unchanged(busy.pid, busy_helper, personal.pid, private, second.pid, renderer)
        print('PASS browser CPU is visible without pausing or reprioritizing browser processes')
        wait(lambda: any(line.split()[0:2] == [str(external), 'other']
                         for line in report().splitlines()))
        assert outside.pid not in tree_rows()
        unchanged(outside.pid, external)
        print('PASS busy personal browser appears under Other and stays out of admission')
        for p in reversed(jobs[:]):
            if p is not controller:
                stop_fixture(p)
        # One launcher script, run twice. Its second request must reserve what
        # the first browser actually used, before the new one has grown.
        capture = state / 'capture.sh'
        capture.write_text('"$1" client "$2" wait browser || exit 3\n"$3" render --headless\nexit 0\n')
        def film():
            return launch('/bin/sh', capture, client, state, engine)
        def pressure(level):
            (state / 'new').write_text(f'2 0 1 {level} 0.5')
            (state / 'new').replace(state / 'meter')
            wait(lambda: f'VM pressure {level}' in report())
        def forecast():
            row = [l.split() for l in report().splitlines() if 'Browser launch' in l]
            return int(row[0][5].rstrip('M')) if row else 0
        wait(lambda: not tree_rows())
        pressure(4)
        opened = film()
        wait(forecast)
        assert forecast() == 32, forecast()
        pressure(1)
        wait(lambda: len(tree_rows()) == 1 and int(list(tree_rows().values())[0][3]) >= 45)
        stop_fixture(opened)
        wait(lambda: not tree_rows())
        pressure(4)
        film()
        wait(forecast)
        assert 45 <= forecast() < 65, forecast()
        pressure(1)
        wait(lambda: len(tree_rows()) == 1)
        assert 45 <= int(list(tree_rows().values())[0][5].rstrip('M')) < 65
        print('PASS a repeated launcher reserves the size its last browser reached')
    finally:
        for p in reversed(jobs):
            stop_fixture(p)
