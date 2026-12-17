#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ "$(/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null || true)" != 1 ]; then
  echo 'DevQ requires an Apple silicon Mac.' >&2
  exit 1
fi
mkdir -p build
compile_devq() { /usr/bin/clang -std=gnu11 -O2 -Wall -Wextra -Werror -mmacosx-version-min=13.0 "$@"; }
set -- -arch arm64
compile_devq "$@" src/devq.c src/power.m -framework Foundation -framework IOKit -o build/devqd
compile_devq "$@" -DLAB tests/worker.c -o build/worker
compile_devq "$@" -DLAB src/devq.c -o build/devqd-lab
compile_devq "$@" -Wno-unused-function tests/checks.c -o build/checks
build/checks
