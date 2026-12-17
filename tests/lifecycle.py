"""Real process lifetimes, separate home and synthetic pressure. No live queue writes."""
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
lab = root / 'build/devqd-lab'
cli = root / 'devq'
stress = '55 80 22 4 1'
normal = '2 0 1 1 0.3'


def until(check, timeout=5):
    deadline = time.monotonic() + timeout
    while not check():
        if time.monotonic() >= deadline:
            raise AssertionError(f'Condition timed out at line {check.__code__.co_firstlineno}')
        time.sleep(.035)


def ps(pid):
    return sp.run(['/bin/ps', '-p', str(pid), '-o', 'stat='],
                  capture_output=True, text=True).stdout.strip()


def write(name, data):
    temp = state / (name + '.tmp')
    temp.write_text(data)
    temp.replace(state / name)


def query(*args, code=0):
    result = sp.run([cli, *map(str, args)], cwd=state, env=env, text=True,
                    capture_output=True, timeout=3)
    assert result.returncode == code, result
    return result.stdout


def why(pid):
    return json.loads(query('why', '--json', pid))


def controller():
    d = sp.Popen([lab, 'serve'], cwd=state, env=env)
    jobs.append(d)
    until(lambda: (state / 'waiting').exists() and
          (state / 'waiting').read_text().split()[1] == str(d.pid))
    return d


def launch(command=('./finch', 'gate')):
    (state / 'finish').unlink(missing_ok=True)
    with (state / 'err').open('w') as err, (state / 'out').open('w') as out:
        w = sp.Popen([cli, 'run', '--', *command], cwd=state, env=env,
                     start_new_session=True, stdout=out, stderr=err)
    jobs.append(w)
    def identify():
        nonlocal pid
        if w.poll() is not None:
            raise AssertionError((w.returncode, (state / 'err').read_text()))
        # A profiled worker can be stopped before it gets to print its PID.
        output = (state / 'out').read_text().splitlines()
        if output:
            pid = int(output[0])
        elif 'Automatic resume' in (state / 'err').read_text():
            pid = why(w.pid)['workers'][0]['pid']
        return pid
    pid = None
    until(identify)
    return w, pid


def held(w, pid):
    until(lambda: 'Automatic resume' in (state / 'err').read_text())
    assert why(w.pid)['workers'][0]['pid'] == pid and ps(pid).startswith('T')
    assert 'Account-wide' in query('why')


def started_fixture(sampler):
    # Wait for the worker to reach main before moving its executable.
    # A hold during exec can otherwise race Gatekeeper's path check.
    sampler.send_signal(signal.SIGSTOP)
    try:
        until(lambda: ps(sampler.pid).startswith('T'))
        wrapper, pid = launch()
        assert (state / 'out').read_text().splitlines() == [str(pid)]
    finally:
        sampler.send_signal(signal.SIGCONT)
    held(wrapper, pid)
    return wrapper, pid


def complete(w, pid):
    (state / 'finish').touch()
    result = w.wait(timeout=4)
    assert result == 23, (result, pid, (state / 'out').read_text(), (state / 'err').read_text())
    assert (state / 'out').read_text().splitlines() == [str(pid), 'clean output']
    assert not ps(pid)


def recover(expected=0):
    r = sp.run([lab, 'recover'], cwd=state, env=env, capture_output=True, timeout=4)
    assert r.returncode == expected, r


with tempfile.TemporaryDirectory(prefix='devq-sandbox-lifecycle-') as directory:
    home = Path(directory).resolve()
    state = home / '.local/state/devq'
    share = home / '.local/share/devq'
    state.mkdir(parents=True)
    share.mkdir(parents=True)
    (share / 'devqd').symlink_to(root / 'build/devqd')
    env = dict(os.environ, HOME=str(home))
    jobs = []
    write('meter', stress)
    write('profiles', 'finch 800 1\n')
    binary = state / 'finch'
    shutil.copy2(root / 'build/worker', binary)
    journal = state / 'held'
    try:
        d = controller()
        until(lambda: (state / 'status').is_file())
        assert 'DevQ 2' in query('status')
        # Freeze only the isolated sampler. The same profile should still
        # queue when its first observation comes more than a second late.
        d.send_signal(signal.SIGSTOP)
        try:
            until(lambda: ps(d.pid).startswith('T'))
            report = state / 'status'
            old = time.time() - 3600
            os.utime(report, (old, old))
            assert 'unavailable' in query('status', code=3)
            w, pid = launch()
            time.sleep(1.35)
        finally:
            d.send_signal(signal.SIGCONT)
        held(w, pid)
        print('PASS a new profiled worker queues across a delayed scan, stale status rejected')
        for action in ['rename', 'unlink', 'replace']:
            if action != 'rename':
                write('meter', stress)
                until(lambda: 'Admission waiting' in report.read_text())
                w, pid = started_fixture(d)
            if action == 'rename':
                binary.rename(state / 'moved')
            elif action == 'unlink':
                binary.unlink()
            shutil.copy2(root / 'build/worker', state / 'new')
            (state / 'new').replace(binary)
            write('meter', normal)
            until(lambda: 'hold cleared' in (state / 'err').read_text())
            assert not ps(pid).startswith('T') and journal.read_bytes() == b''
            complete(w, pid)
        print('PASS renamed, unlinked and atomically replaced workers actually resume')
        write('meter', stress)
        until(lambda: 'Admission waiting' in report.read_text())
        w, pid = started_fixture(d)
        d.kill()
        d.wait(timeout=3)
        assert 'unavailable' in query('status', code=3)
        assert json.loads(query('why', '--json', pid, code=3))['state'] == 'unknown'
        saved = journal.read_text()
        fields = saved.split()
        assert len(fields) == 4
        binary.rename(state / 'changed')
        fields[3] = f'{int(fields[3], 16) ^ 1:016x}'
        write('held', ' '.join(fields) + '\n')
        recover(6)
        assert journal.read_text().split() == fields and ps(pid).startswith('T')
        write('held', saved)
        recover()
        complete(w, pid)
        assert not journal.read_bytes()
        print('PASS dead controller rejected, uncertain identity retained, renamed worker recovered')
        (state / 'changed').rename(binary)
        d = controller()
        nested = ('/bin/sh', '-c', './finch gate & j=$!; wait "$j"; exit "$?"')
        sibling = sp.Popen(['/bin/sleep', '30'], cwd=state, env=env)
        jobs.append(sibling)
        w, pid = launch(nested)
        held(w, pid)
        w.terminate()
        assert w.wait(timeout=4) == -signal.SIGTERM
        until(lambda: not ps(pid))
        assert 'clean output' not in (state / 'out').read_text()
        assert sibling.poll() is None
        print('PASS cancellation reaches a nested held worker and preserves an unrelated sibling')
        w, pid = launch(nested)
        held(w, pid)
        try:
            raise AssertionError('injected failure after nested hold')
        except AssertionError:
            stop_fixture(w)
        assert not ps(pid) and sibling.poll() is None
        until(lambda: not journal.read_bytes())
        print('PASS failed test teardown leaves no stopped grandchild or journal entry')
    finally:
        for p in reversed(jobs):
            stop_fixture(p)
