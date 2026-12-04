#!/bin/bash
# Long runs of the randomised test (the unit tests only do a short one).
# Builds firmware/test/test_detector_fuzz as a program of its own, with the sanitizers,
# and runs it with several seeds.
# Usage: run_fuzz.sh [iterations per part, default 200000] [seeds, default "1 2 3 4"]
set -e
. "$(dirname "$0")/../../../scripts/host_env.sh"
cd "$ROOT"

ITERATIONS="${1:-200000}"
SEEDS="${2:-1 2 3 4}"
OUT="${TMPDIR:-/tmp}/heltec_detector_fuzz"
mkdir -p "$OUT"

# shellcheck disable=SC2086
g++ -std=c++17 -O1 -g -Wall -DDETECTOR_FUZZ_STANDALONE \
  -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer \
  -fsanitize=float-cast-overflow,float-divide-by-zero \
  firmware/test/test_detector_fuzz/test_detector_fuzz.cpp $HOST_SOURCES \
  -o "$OUT/fuzz"

export ASAN_OPTIONS=detect_stack_use_after_return=1:strict_string_checks=1:detect_leaks=1
export UBSAN_OPTIONS=print_stacktrace=1
for seed in $SEEDS; do
  "$OUT/fuzz" "$seed" "$ITERATIONS"
done
