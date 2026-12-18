#!/bin/sh
set -eu
cd "$(dirname "$0")"
sh build.sh
/usr/bin/python3 tests/integration.py
/usr/bin/python3 tests/agent_cli.py
/usr/bin/python3 tests/lifecycle.py
/usr/bin/python3 tests/browser.py
/usr/bin/python3 tests/admission.py
/usr/bin/python3 tests/coverage.py
/usr/bin/python3 tests/jev.py
/usr/bin/python3 tests/protection.py
/usr/bin/python3 tests/install.py
/usr/bin/python3 -I tests/tuning.py
unset SDKROOT
/usr/bin/xcrun --sdk macosx swiftc -target arm64-apple-macosx13.0 menu/Model.swift tests/MenuChecks.swift -o build/menu-checks
build/menu-checks
/usr/bin/xcrun --sdk macosx swiftc -swift-version 5 -target arm64-apple-macosx13.0 menu/Jev.swift menu/JevLearning.swift tests/JevChecks.swift -o build/jev-checks
build/jev-checks
