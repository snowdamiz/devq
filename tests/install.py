"""Exercise a fresh per-user layout without registering a service."""
from pathlib import Path
import os
import plistlib
import subprocess as sp
import tempfile

with tempfile.TemporaryDirectory(prefix="devq-sandbox-") as tmp:
    home = Path(tmp).resolve() / "Example & Test"
    home.mkdir()
    args = ["sh", "install.sh", "--stage", str(home)]
    sp.run(args, check=True, stdout=sp.PIPE)
    state = home / ".local/state/devq"
    share = home / ".local/share/devq"
    cli = home / ".local/bin/devq"
    # The menu opens this local file even when the source checkout is gone.
    guide = Path("docs/README.md").read_bytes()
    assert (share / "README.md").read_bytes() == (share / "docs/README.md").read_bytes() == guide
    path = home / "Library/LaunchAgents/local.devq.agent.plist"
    cfg = plistlib.loads(path.read_bytes())
    assert cfg["WorkingDirectory"] == str(state)
    assert cfg["ProgramArguments"] == [str(share / "devqd"), "serve"]
    assert cfg["KeepAlive"] and cfg["RunAtLoad"]
    assert cfg["ProcessType"] == "Interactive"
    assert sp.check_output([share/"devqd", "defaults"]) == (state/"policy").read_bytes()
    assert (state.stat().st_mode & 0o077) == 0
    assert (cli.stat().st_mode & 0o777) == 0o700
    before = {p.name: p.read_bytes() for p in state.iterdir()}
    preview = sp.check_output([cli, "preview"], env=dict(os.environ, HOME=str(home)), text=True)
    assert "Preview" in preview and "Patterns 0" in preview
    assert any(f"Thermal {state}   Protection " in preview
               for state in ("nominal", "fair", "serious", "critical"))
    assert sp.run(args, stdout=sp.PIPE, stderr=sp.PIPE).returncode != 0
    assert before == {p.name: p.read_bytes() for p in state.iterdir()}
    print("PASS staged install, private modes, fresh defaults, read-only preview, overwrite guard")
    env = dict(os.environ, HOME=str(home))
    env.pop("CODEX_HOME", None)
    env.pop("CLAUDE_CONFIG_DIR", None)
    def agents(action, expected=0):
        r = sp.run([cli, "agents", action], env=env, capture_output=True, text=True)
        assert r.returncode == expected, r
        return r.stdout
    regular = home / ".codex/AGENTS.md"
    override = home / ".codex-t3/accounts/codex_test/AGENTS.override.md"
    rules = home / ".claude/CLAUDE.md"
    alternate = home / ".claude_work/CLAUDE.md"
    for f in [regular, override, rules, alternate]:
        f.parent.mkdir(parents=True)
    (alternate.parent/".claude.json").write_text("{}")
    legacy = Path("tests/guide-v1.txt").read_bytes()
    regular.write_bytes(b"original\n\n\n" + legacy)
    previous = Path("tests/guide-v2.txt").read_bytes()
    override.write_bytes(b"preserve\n\n" + previous)
    assert agents("status").count("update available") == 2
    assert agents("install").count("installed") == 4
    assert agents("install").count("installed") == 4
    for f in [regular, override, rules, alternate]:
        assert f.read_bytes().count(b"devq run") == 1
        assert b"devq why PID" in f.read_bytes()
        assert b"surviving workers" in f.read_bytes() and previous not in f.read_bytes()
    assert b"tool session ID" in regular.read_bytes() and legacy not in regular.read_bytes()
    print("PASS exact prior guidance upgraded with unrelated instructions preserved")
    assert regular.read_bytes().startswith(b"original\n\n\n<!-- devq")
    assert not (override.parent/"AGENTS.md").exists()
    assert agents("remove").count("removed") == 4
    assert regular.read_bytes()==b"original\n" and override.read_bytes()==b"preserve"
    assert not rules.exists() and not alternate.exists()
    rules.symlink_to(regular)
    assert "skipped link" in agents("install", 1)
    assert regular.read_bytes().count(b"devq run")==1
    edited=regular.read_bytes().replace(b"DevQ can",b"DevQ may")
    regular.write_bytes(edited)
    assert "skipped manually edited" in agents("remove", 1)
    assert regular.read_bytes()==edited
    print("PASS repeatable guidance installation, account overrides, exact removal and manual edit protection")
