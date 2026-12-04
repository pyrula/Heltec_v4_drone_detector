# Shared by the scripts that compile the module on a PC (source it, do not run it).
# Sets ROOT (the project folder), HOST_SOURCES (the hardware-independent sources, as
# paths from ROOT), TEST_SOURCES and GTEST, and fetches googletest when it is missing.

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

HOST_SOURCES=""
while read -r line; do
  line="${line%$'\r'}"   # a checkout on Windows may have given the list Windows line ends
  case "$line" in
    ""|\#*) ;;
    *) HOST_SOURCES="$HOST_SOURCES firmware/src/$line" ;;
  esac
done < "$ROOT/firmware/host_sources.txt"

TEST_SOURCES="$(cd "$ROOT" && ls firmware/test/*/*.cpp | tr '\n' ' ')"

GTEST_VERSION=v1.17.0
GTEST="third_party/googletest/googletest"
if [ ! -f "$ROOT/$GTEST/src/gtest-all.cc" ]; then
  echo "Fetching googletest $GTEST_VERSION into third_party/googletest ..."
  git clone --quiet --depth 1 --branch "$GTEST_VERSION" https://github.com/google/googletest.git \
    "$ROOT/third_party/googletest" || { echo "Could not fetch googletest (is git installed here?)"; exit 1; }
fi
