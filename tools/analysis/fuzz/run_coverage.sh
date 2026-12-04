#!/bin/bash
# Line coverage of the hardware-independent sources: (a) under the randomised test,
# (b) under the unit tests.
set -e
. "$(dirname "$0")/../../../scripts/host_env.sh"

summary() {
  for source in $HOST_SOURCES; do
    name="$(basename "$source" .cpp)"
    gcov -o "$1" "$1/$name.gcda" 2>/dev/null | grep -A1 "File '.*$name.cpp'" | tr '\n' ' ' | \
      sed -E "s/File '.*\/([A-Za-z0-9]+\.cpp)' Lines executed:([0-9.]+%) of ([0-9]+)/\1: \2 of \3 lines/"
    echo
  done
}

compile_sources() {
  for source in $HOST_SOURCES; do
    g++ -std=c++17 -O0 --coverage -c "$ROOT/$source" -o "$(basename "$source" .cpp).o"
  done
}

OUT="${TMPDIR:-/tmp}/heltec_detector_cov_fuzz"
rm -rf "$OUT" && mkdir -p "$OUT" && cd "$OUT"
compile_sources
g++ -std=c++17 -O0 -DDETECTOR_FUZZ_STANDALONE -c "$ROOT/firmware/test/test_detector_fuzz/test_detector_fuzz.cpp" -o fuzz_main.o
g++ --coverage ./*.o -o fuzz
./fuzz 5 200000 > /dev/null
echo "--- coverage under the randomised test"
summary "$OUT"

OUT="${TMPDIR:-/tmp}/heltec_detector_cov_tests"
rm -rf "$OUT" && mkdir -p "$OUT" && cd "$OUT"
compile_sources
TESTS=""
for test in $TEST_SOURCES; do
  TESTS="$TESTS $ROOT/$test"
done
# shellcheck disable=SC2086
g++ -std=c++17 -O0 -I "$ROOT/$GTEST/include" -I "$ROOT/$GTEST" $TESTS \
  "$ROOT/$GTEST/src/gtest-all.cc" "$ROOT/$GTEST/src/gtest_main.cc" ./*.o --coverage -pthread -o tests
./tests > tests.log 2>&1 || true
tail -3 tests.log
echo "--- coverage under the unit tests"
summary "$OUT"
