"""Private controller and synthetic sensor readings. Never heat the host."""
import csv
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import tempfile
import time

from cleanup import stop_fixture

root = Path(__file__).resolve().parents[1]
lab = root / 'build/devqd-lab'
client = root / 'build/devqd'
children = []


def start(*args):
    p = sp.Popen(args, cwd=state, start_new_session=True, text=True, stderr=sp.PIPE)
    children.append(p)
    return p


def wait(check, timeout=8):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError((check.__code__.co_firstlineno, status(), queue()))
        time.sleep(.05)


def status():
    return (state / 'status').read_text() if (state / 'status').exists() else ''


def queue():
    return json.loads(sp.check_output([client, 'client', state, 'why', '--json']))['workers']


def meter(heat=0, lid=0, pressure=1, swap=0, reads=0):
    (state / 'next').write_text(f'2 {swap} 1 {pressure} 0.45 {heat} {lid} {reads}')
    (state / 'next').replace(state / 'meter')


def request():
    return start(client, 'client', state, 'wait', 'browser')


def waiting_for(p, reason, age=0):
    return any(w['pid'] == p.pid and w['reason'] == reason and w['wait_seconds'] >= age
               for w in queue())


def stopped(p):
    return sp.check_output(['ps', '-p', str(p.pid), '-o', 'stat='], text=True).strip().startswith('T')


with tempfile.TemporaryDirectory(prefix='devq-sandbox-protection-') as tmp:
    state = Path(tmp).resolve()
    worker = state / 'compiler'
    anchor = state / 'anchor'
    learner = state / 'learner'
    for path in (worker, anchor, learner):
        shutil.copy2(root / 'build/worker', path)
    (state / 'profiles').write_text('compiler 1150 1\nanchor 4096 1\n')
    policy = sp.check_output([lab, 'defaults'], text=True).replace('safety 240', 'safety 1')
    (state / 'policy').write_text(policy)
    previous = 'time,controller,interval,cpu,system,load,swap_io,swap_mib,wake_ms,pressure,active,' \
               'waiting,oldest_s,queued,released,safety,admitted,budget_mib,charged_mib,head_mib,' \
               'cache_mib,stress\n' + str(int(time.time())) + ',1,4,40' + ',0' * 18 + '\n'
    (state / 'history.csv').write_text(previous)
    try:
        meter(pressure=4, swap=80)
        daemon = start(lab, 'serve')
        wait(lambda: 'Admission waiting' in status())
        browser = request()
        wait(lambda: waiting_for(browser, 'critical memory pressure', 1.3))
        assert browser.poll() is None
        meter(swap=80)
        wait(lambda: waiting_for(browser, 'swap traffic'))
        # A cooperative browser request creates no process hold journal.
        assert not (state / 'held').exists() and not stopped(browser)
        print('PASS expired browser request cannot override memory pressure or swap traffic')

        meter(heat=2)
        wait(lambda: waiting_for(browser, 'thermal pressure'))
        second = start(worker, 'idle')
        wait(lambda: waiting_for(second, 'earlier worker ahead', 1.3))
        meter(heat=3)
        wait(lambda: 'Thermal critical' in status())
        assert browser.poll() is None and stopped(second)
        assert [j['pid'] for j in queue()] == [browser.pid, second.pid]
        assert 'Safety releases 0' in status()
        wait(lambda: (state / 'history.previous.csv').exists())
        assert (state / 'history.previous.csv').read_text() == previous
        wait(lambda: any(int(r['thermal']) >= 2 for r in
                         csv.DictReader((state / 'history.csv').read_text().splitlines())))
        summary = sp.check_output(['/usr/bin/python3', root / 'history.py', '30'], cwd=state, text=True)
        assert 'Power sampled' in summary and 'serious or critical heat' in summary
        print('PASS mixed FIFO stays held during serious and critical heat, old history retained')

        meter(lid=1)
        wait(lambda: waiting_for(browser, 'closed-lid sleep'))
        assert browser.poll() is None and stopped(second)
        meter()
        wait(lambda: waiting_for(browser, 'cooling down'))
        assert stopped(second)
        meter(heat=2)
        wait(lambda: waiting_for(browser, 'thermal pressure'))
        meter(pressure=4)
        wait(lambda: waiting_for(browser, 'critical memory pressure'))
        assert browser.poll() is None and stopped(second)
        meter(heat=1)
        assert browser.wait(timeout=5) == 0
        wait(lambda: waiting_for(second, 'spacing out starts'))
        wait(lambda: not stopped(second))
        wait(lambda: not queue())
        assert (state / 'held').read_text() == ''
        print('PASS lid hold, interrupted cooling, independent pressure gate and paced FIFO recovery')

        stop_fixture(second)
        meter()
        wait(lambda: 'Admission open' in status())
        first = start(worker, 'idle')
        wait(lambda: os.getpriority(os.PRIO_PROCESS, first.pid) == 10)
        next_worker = start(worker, 'idle')
        wait(lambda: waiting_for(next_worker, 'memory budget', 1.1))
        assert stopped(next_worker)
        wait(lambda: not stopped(next_worker))
        wait(lambda: 'Safety releases 1' in status())
        assert first.poll() is None and (state / 'held').read_text() == ''
        print('PASS only a healthy Mac can discount a stale reservation for a held worker')

        stop_fixture(first)
        stop_fixture(next_worker)
        # Fair heat is normal on a busy Mac and must not switch this off.
        first = start(worker, 'idle')
        wait(lambda: os.getpriority(os.PRIO_PROCESS, first.pid) == 10)
        meter(heat=1)
        wait(lambda: 'Thermal fair' in status())
        next_worker = start(worker, 'idle')
        wait(lambda: 'Safety releases 2' in status())
        assert not stopped(next_worker) and first.poll() is None
        print('PASS fair heat keeps the review of stale reservations')
        stop_fixture(first)
        stop_fixture(next_worker)
        meter(swap=6)
        wait(lambda: 'Swap writes 6.0 MiB/s' in status() and 'Managed 0 ' in status())
        assert 'Admission paced' in status()
        meter(swap=6, reads=6)
        wait(lambda: 'Swap reads 6.0 MiB/s' in status())
        assert 'Admission open' in status() and 'Swap I/O 6.0 MiB/s' in status()
        meter(swap=80, reads=80)
        wait(lambda: 'Swap reads 80.0 MiB/s' in status())
        assert 'Admission waiting' in status()
        print('PASS equal swap totals distinguish recovery reads from writes and keep the hard stop')

        # A one-second review also applies at fair heat and would discard the
        # anchor's forecast before a probe. Use the normal interval from here.
        daemon.terminate()
        assert daemon.wait(timeout=4) == 0
        (state / 'policy').write_bytes(sp.check_output([lab, 'defaults'], cwd=state))
        daemon = start(lab, 'serve')
        # Learn an actual lightweight CPU worker. A large idle reservation
        # holds the queue above budget throughout the following checks.
        meter()
        wait(lambda: 'Admission open' in status())
        patterns = int(status().split('Patterns ')[1].split()[0])
        sample = start(learner, 'cpu')
        wait(lambda: os.getpriority(os.PRIO_PROCESS, sample.pid) == 10)
        stop_fixture(sample)
        wait(lambda: int(status().split('Patterns ')[1].split()[0]) > patterns)
        holder = start(anchor, 'idle')
        wait(lambda: os.getpriority(os.PRIO_PROCESS, holder.pid) == 10)
        meter(heat=1, pressure=2)
        wait(lambda: 'VM pressure 2' in status())
        one = start(learner, 'cpu')
        wait(lambda: waiting_for(one, 'memory budget'))
        two = start(learner, 'cpu')
        wait(lambda: waiting_for(two, 'earlier worker ahead', 4.2))
        assert stopped(one) and stopped(two) and 'Probes 0' in status()
        meter(heat=1)
        wait(lambda: not stopped(one))
        wait(lambda: 'Probes 1' in status() and waiting_for(two, 'memory budget'))
        assert stopped(two) and holder.poll() is None
        stop_fixture(holder)
        wait(lambda: not stopped(two))
        wait(lambda: not queue())
        assert one.poll() is None and two.poll() is None
        print('PASS only the learned FIFO head probes above budget after memory pressure clears')

        stop_fixture(one)
        stop_fixture(two)
        # Start without live predictions or probes from the earlier steps.
        daemon.terminate()
        assert daemon.wait(timeout=4) == 0
        meter()
        daemon = start(lab, 'serve')
        wait(lambda: 'Admission open' in status() and 'Patterns 1 ' in status())
        holder = start(anchor, 'idle')
        wait(lambda: os.getpriority(os.PRIO_PROCESS, holder.pid) == 10)
        unfamiliar = state / 'unfamiliar'
        shutil.copy2(root / 'build/worker', unfamiliar)
        meter(pressure=2)
        wait(lambda: 'VM pressure 2' in status())
        fresh = start(unfamiliar, 'cpu')
        wait(lambda: waiting_for(fresh, 'memory budget'))
        follower = start(learner, 'cpu')
        wait(lambda: waiting_for(follower, 'earlier worker ahead', 4.2))
        assert stopped(fresh) and stopped(follower) and 'Probes 0' in status()
        meter()
        wait(lambda: not stopped(fresh))
        wait(lambda: 'Probes 1' in status() and waiting_for(follower, 'memory budget'))
        assert 'Safety releases 0' in status()
        assert fresh.poll() is None and stopped(follower)
        stop_fixture(holder)
        wait(lambda: not queue() and not stopped(follower))
        print('PASS sampled worker resumes first after recovery while its learned follower waits')
    finally:
        for p in reversed(children):
            stop_fixture(p)
