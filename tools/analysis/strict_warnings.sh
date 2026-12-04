#!/bin/bash
# Compiles the hardware-independent sources of the module with a strict warning set (no
# linking). Output: one block of warnings per file; nothing printed for a clean file.
. "$(dirname "$0")/../../scripts/host_env.sh"
cd "$ROOT" || exit 1

FLAGS="-std=c++17 -fsyntax-only -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
       -Wcast-align -Wformat=2 -Wformat-truncation=2 -Wformat-overflow=2 -Wstringop-overflow=4
       -Wnull-dereference -Wdouble-promotion -Wduplicated-cond -Wduplicated-branches -Wlogical-op
       -Wuseless-cast -Wold-style-cast -Wimplicit-fallthrough=5 -Wswitch-enum -Wundef
       -Wunused -Wuninitialized -Wmaybe-uninitialized -Wfloat-equal -O2"

for source in $HOST_SOURCES; do
    echo "=== $source"
    # shellcheck disable=SC2086
    g++ $FLAGS "$source" 2>&1 | grep -E "warning:|error:" | sort | uniq -c | sort -rn
done
