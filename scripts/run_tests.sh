#!/bin/bash
# Builds and runs the unit tests of the module on a PC: g++ with the address and
# undefined-behaviour sanitizers, googletest. No MeshCore and no hardware needed.
#
#   bash scripts/run_tests.sh              all tests
#   bash scripts/run_tests.sh 'Guard*'     only the tests whose name matches
#
# On Windows run it inside WSL (scripts\test.ps1 does that).
set -e
. "$(dirname "$0")/host_env.sh"
cd "$ROOT"

OUT="${TMPDIR:-/tmp}/heltec_detector_tests"
mkdir -p "$OUT"

# shellcheck disable=SC2086
g++ -std=c++17 -Wall -fsanitize=address,undefined \
  -I "$GTEST/include" -I "$GTEST" \
  $TEST_SOURCES $HOST_SOURCES \
  "$GTEST/src/gtest-all.cc" "$GTEST/src/gtest_main.cc" \
  -pthread -o "$OUT/run"

if [ -n "$1" ]; then
  "$OUT/run" --gtest_filter="$1"
else
  "$OUT/run"
fi
