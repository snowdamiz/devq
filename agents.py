"""Manage only DevQ's instruction block in existing per-user agent homes."""
import os
import hashlib
from pathlib import Path
import stat
import sys
import tempfile

HOME = Path.home().resolve()
START = b"<!-- devq:begin -->"
END = b"<!-- devq:end -->"
PREVIOUS = {
    "57c7079bb8c5f245461bf32cb7a0c1213a922aa31e0fc20bcb58bd7eb783ff7a",
    "75b7de4837b487601f03b036b5837484d811f18f79d33c174a7e08372dd619bf",
    "5f362a9ae059a9287f034d069e56f05c56f405d8d7838036d5375b62c4cfef33",
}
GUIDE = b"""<!-- devq:begin -->
## Local Mac workload queue

DevQ can pause heavy background workers. For long builds, checks, tests and heavy Git operations such as history searches, fetches and clones, use `~/.local/bin/devq run -- COMMAND [ARGS...]` once, when compatible with the requested command and permissions. It reports waits and releases on stderr. Preserve exact commands and raw streams when required.

Keep the wrapper alive until the command exits. For parallel or detached tests, wrap each worker at launch. Checking the queue afterward does not request admission. Wrapped Git operations can wait before Git starts.

Before retrying silent work, check `~/.local/bin/devq why PID` with the command's local PID or its dedicated wrapper PID. Never use a tool session ID or a shared agent PID. Without a PID, `~/.local/bin/devq why` lists the whole account. Verify the worker belongs to your command before attributing a delay to DevQ.

- Waiting on your worker means keep polling the original invocation. DevQ resumes it automatically. External deadlines still apply.
- Clear only means no hold was confirmed. Check actual progress before diagnosing a hang.
- Unknown means recheck the PID and `~/.local/bin/devq status`. If either is unavailable, keep the original invocation. Never bypass DevQ or duplicate work. After cancellation, check for surviving workers before retrying.
<!-- devq:end -->
"""


def targets():
    codex = [HOME / ".codex", *sorted((HOME / ".codex-t3/accounts").glob("codex_*"))]
    claude = [HOME / ".claude", *sorted(HOME.glob(".claude_*"))]
    for base in codex:
        if base.is_dir():
            override = base / "AGENTS.override.md"
            if override.is_symlink() or (override.is_file() and override.stat().st_size):
                yield override
            else:
                yield base / "AGENTS.md"
    for base in claude:
        if base.is_dir() and (base.name == ".claude" or (base / ".claude.json").is_file()):
            yield base / "CLAUDE.md"
    for name in [".gemini/GEMINI.md", ".config/opencode/AGENTS.md", ".config/amp/AGENTS.md"]:
        path = HOME / name
        if path.parent.is_dir():
            # Keep OpenCode's existing fallback to global Claude guidance.
            if name == ".config/opencode/AGENTS.md" and not path.exists() and (HOME / ".claude").is_dir():
                continue
            yield path


def manage(path, action):
    if path.parent.resolve() != path.parent or path.is_symlink():
        return "skipped link"
    exists = path.exists()
    if exists:
        st = path.stat()
        if not stat.S_ISREG(st.st_mode) or st.st_uid != os.getuid() or st.st_nlink != 1:
            return "skipped shared or unowned file"
    old = path.read_bytes() if exists else b""
    if START in old or END in old:
        if old.count(START) != 1 or old.count(END) != 1:
            return "skipped manually edited section"
        # Upgrade only our exact prior bytes. Preserve all surrounding instructions.
        section = old[old.index(START):old.index(END) + len(END) + 1]
        if section != GUIDE and hashlib.sha256(section).hexdigest() not in PREVIOUS:
            return "skipped manually edited section"
        if action == "status":
            return "installed" if section == GUIDE else "update available"
        if action == "install":
            if section == GUIDE:
                return "installed"
            new = old.replace(section, GUIDE, 1)
        else:
            block = b"\n\n" + section
            new = old.replace(block if block in old else section, b"", 1)
    else:
        if action != "install":
            return "absent"
        new = old + (b"\n\n" if exists else b"") + GUIDE
    fd, tmp = tempfile.mkstemp(prefix=".devq-", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(new)
            os.fchmod(f.fileno(), stat.S_IMODE(st.st_mode) if exists else 0o600)
        if exists:
            if path.is_symlink() or path.stat().st_ino != st.st_ino or path.read_bytes() != old:
                return "skipped concurrent edit"
            if new or old != section:
                os.replace(tmp, path)
            else:
                path.unlink()
        else:
            os.link(tmp, path)
    finally:
        Path(tmp).unlink(missing_ok=True)
    return "installed" if action == "install" else "removed"


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in ("status", "install", "remove"):
        sys.exit("Usage: devq agents [status|install|remove]")
    failed = False
    for path in list(targets()):
        try:
            result = manage(path, sys.argv[1])
            failed |= result.startswith("skipped")
            print(result, "~/" + str(path.relative_to(HOME)))
        except OSError as error:
            failed = True
            print(error, file=sys.stderr)
    sys.exit(1 if failed else 0)
