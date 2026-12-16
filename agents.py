"""Manage only DevQ's instruction block in existing per-user agent homes."""
import os
from pathlib import Path
import stat
import sys
import tempfile

HOME = Path.home().resolve()
START = b"<!-- devq:begin -->"
END = b"<!-- devq:end -->"
GUIDE = b"""<!-- devq:begin -->
## Local Mac workload queue

DevQ can temporarily pause heavy background workers. For long builds, checks and tests, use `~/.local/bin/devq run -- COMMAND [ARGS...]` when available and compatible with the requested command, permissions and output format. This adds queue notices to stderr. Keep exact commands and raw streams intact when required.

Before treating silent work as hung or retrying, run `~/.local/bin/devq why PID` with the local process ID of the command or its parent. It checks descendants too. If the PID is unknown, use `~/.local/bin/devq why` and match the worker to your process tree. Never infer a hold from unrelated workers. For a confirmed hold, keep the original invocation, allow for queue time and recheck. DevQ resumes it automatically. External deadlines still apply. Do not bypass the queue or launch duplicates. If the hold clears or data is unavailable, check actual progress.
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
        if old.count(START) != 1 or old.count(END) != 1 or GUIDE not in old:
            return "skipped manually edited section"
        if action != "remove":
            return "installed"
        # Remove the two separating line breaks only when added with our section.
        block = b"\n\n" + GUIDE
        new = old.replace(block if block in old else GUIDE, b"", 1)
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
            if new or old != GUIDE:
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
