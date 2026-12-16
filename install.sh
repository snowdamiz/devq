#!/bin/sh
# Per-user install. --stage tests the same file layout in an empty directory.
set -eu
umask 077
stage=no
case "$#" in
  0) target="$HOME" ;;
  2) [ "$1" = --stage ] && [ -d "$2" ] || exit 2
     target=$(cd "$2" && pwd -P)
     [ "$target" != "$HOME" ] && [ "$target" != / ] || exit 2
     stage=yes ;;
  *) echo 'Usage: sh install.sh [--stage empty-directory]' >&2; exit 2 ;;
esac
cd "$(dirname "$0")"
if [ "$(/usr/bin/id -u)" = 0 ]; then
  echo 'Run from your Mac login without sudo.' >&2
  exit 1
fi
share="$target/.local/share/devq"
state="$target/.local/state/devq"
cli="$target/.local/bin/devq"
plist="$target/Library/LaunchAgents/local.devq.agent.plist"
for entry in "$share" "$state" "$cli" "$plist"; do
  if [ -e "$entry" ] || [ -L "$entry" ]; then
    echo "Existing installation or data at $entry. Nothing changed." >&2
    exit 1
  fi
done
sh build.sh
mkdir -p "$(dirname "$cli")" "$(dirname "$plist")" "$share" "$state"
cp -R src tests menu build.sh install.sh test.sh devq history.py agents.py tune.py "$share/"
mkdir -p "$share/docs"
cp docs/README.md "$share/docs/"
cp docs/README.md "$share/README.md"
/usr/bin/install -m 700 build/devqd "$share/devqd"
/usr/bin/install -m 700 devq "$cli"
"$share/devqd" defaults > "$state/policy"
/usr/bin/python3 - "$share" "$state" "$plist" <<'PY'
import plistlib
import sys
share, state, plist = sys.argv[1:]
with open(plist, "xb") as stream:
    plistlib.dump(dict(
        Label="local.devq.agent",
        ProgramArguments=[share + "/devqd", "serve"],
        WorkingDirectory=state, StandardErrorPath=state + "/errors.log",
        KeepAlive=True, RunAtLoad=True, ThrottleInterval=5, ExitTimeOut=8,
        ProcessType="Interactive", LimitLoadToSessionType="Aqua",
    ), stream)
PY
/usr/bin/plutil -lint "$plist"
(cd "$state" && "$share/devqd" validate)
if [ "$stage" = yes ]; then
  echo 'Staged files only. Nothing was started.'
  exit 0
fi
"$cli" on
tries=0
until [ -s "$state/status" ]; do
  tries=$((tries+1))
  if [ "$tries" -gt 60 ]; then
    echo "Check $state/errors.log and run $cli status." >&2
    exit 1
  fi
  sleep .2
done
"$cli" status
