#!/bin/sh
set -eu
cd "$(dirname "$0")"
sh build.sh
/usr/bin/python3 tests/integration.py
/usr/bin/python3 tests/install.py
