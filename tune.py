"""Transactional changes to the six reloadable admission settings."""
from pathlib import Path
import base64
import fcntl
import math
import os
import subprocess
import sys
import tempfile
import time


def write(path, data):
    fd, name = tempfile.mkstemp(prefix=".tune-", dir=path.parent)
    try:
        with os.fdopen(fd, 'wb') as out:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
        os.replace(name, path)
    finally:
        Path(name).unlink(missing_ok=True)


def policy(raw, numbers):
    lines = raw.decode('ascii').splitlines(keepends=True)
    if [s.split()[0] for s in lines] != ['load', 'swap', 'cache', 'wake', 'safety', 'nice']:
        raise ValueError('Unexpected policy format.')
    if len(numbers) != 6 or not all(math.isfinite(n) for n in numbers):
        raise ValueError('Expected six finite thresholds.')
    a, b, c, d, e, f = numbers
    if not (0 < a < b < 10000 and 0 < c < d < 1e6 and e >= 0 and 0 < f < 10000):
        raise ValueError('Check threshold order and ranges.')
    return (f'load {a:g} {b:g}\nswap {c:g} {d:g}\ncache {e:g}\nwake {f:g}\n'
            + ''.join(lines[4:])).encode('ascii')


def apply(state, expect, mode, values, reload_policy):
    # Keep the pre-manual settings intact across repeated edits.
    with (state / 'tuning.lock').open('a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        current = state / 'policy'
        ack = state / 'applied'
        automatic = state / 'policy.automatic'
        previous = current.read_bytes()
        base = automatic.read_bytes() if automatic.exists() else None
        if (expect != base64.b64encode(previous + b'\0' + (base or b'')).decode()
                or ack.read_bytes() != previous or (state / 'reload').exists()):
            raise ValueError('Settings changed. Reopen Tuning to refresh.')
        if mode == 'manual':
            new = policy(previous, values)
        elif mode == 'automatic' and base and not values:
            new = base
        else:
            raise ValueError('Invalid mode or missing automatic settings.')
        if new.splitlines()[4:] != previous.splitlines()[4:]:
            raise ValueError('Safety settings changed. Review your policy first.')
        if previous != current.read_bytes():
            raise ValueError('Settings changed. Reopen Tuning to refresh.')
        write(state / 'policy.previous', previous)
        if base is None:
            write(automatic, previous)
        try:
            write(current, new)
            reload_policy()
            if current.read_bytes() != new or ack.read_bytes() != new:
                raise ValueError('Controller did not acknowledge these settings.')
        except Exception as cause:
            if current.read_bytes() != new:
                raise ValueError('Concurrent edit detected. Check devq status.') from cause
            write(current, previous)
            try:
                reload_policy()
            except Exception:
                if ack.read_bytes() != previous or (state / 'reload').exists():
                    raise ValueError('Policy restored on disk. Check the controller.') from cause
            if base is None and ack.read_bytes() == previous:
                automatic.unlink(missing_ok=True)
            raise ValueError('Apply failed. Previous settings restored.') from cause
        if mode == 'automatic':
            automatic.unlink()
        with (state / 'tuning.log').open('a') as log:
            log.write(time.strftime('%F %T %Z') + '  Menu ' + mode + ' confirmed. '
                      + ' '.join(new.decode().splitlines()[:4]) + '\n')


if __name__ == '__main__':
    os.umask(0o077)
    home = Path.home()
    state = home / '.local/state/devq'
    def reload_policy():
        subprocess.run([home / '.local/bin/devq', 'reload'], check=True, timeout=12,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    try:
        mode, expected, *args = sys.argv[1:]
        apply(state, expected, mode, [float(a) for a in args], reload_policy)
    except (OSError, ValueError) as error:
        sys.exit(str(error))
