#!/bin/sh
# Install only the optional login menu. Never unload the DevQ scheduler.
set -eu
umask 077
cd "$(dirname "$0")/.."
label=local.devq.menu
domain="gui/$(/usr/bin/id -u)"
target="$HOME/Applications/DevQ.app"
plist="$HOME/Library/LaunchAgents/$label.plist"
if [ ! -x "$HOME/.local/bin/devq" ] || [ ! -e "$HOME/.local/state/devq/policy" ]; then
    echo "Install the DevQ scheduler first with sh install.sh." >&2
    exit 1
fi
if [ -e "$target" ] || [ -L "$target" ] || [ -e "$plist" ] || [ -L "$plist" ]; then
    echo "Existing DevQ menu installation found. Nothing changed." >&2
    exit 1
fi
sh menu/build.sh
mkdir -p "$HOME/Applications" "$HOME/Library/LaunchAgents"
/usr/bin/ditto build/DevQ.app "$target"
/usr/bin/codesign --verify --strict "$target"
/usr/bin/python3 - "$target" "$plist" "$label" <<'PY'
import sys, plistlib
app, file, label=sys.argv[1:]
with open(file, 'xb') as f:
    plistlib.dump(dict(Label=label,ProgramArguments=[app+'/Contents/MacOS/DevQ'],
                       LimitLoadToSessionType='Aqua',RunAtLoad=True), f)
PY
/usr/bin/plutil -lint "$plist"
/bin/launchctl bootstrap "$domain" "$plist"
echo "DevQ menu installed. Click the Q in the menu bar."
