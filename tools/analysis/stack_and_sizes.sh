#!/bin/bash
# Stack use of every function in the hardware-independent sources (as compiled for a PC:
# the ESP32 figures differ a little, the order of magnitude is the same), and the sizes
# of the main data structures.
. "$(dirname "$0")/../../scripts/host_env.sh"
cd "$ROOT" || exit 1
OUT="${TMPDIR:-/tmp}/heltec_detector_stack"
rm -rf "$OUT" && mkdir -p "$OUT"

for source in $HOST_SOURCES; do
    name=$(basename "$source" .cpp)
    g++ -std=c++17 -m32 -Os -fstack-usage -c "$source" -o "$OUT/$name.o" 2>/dev/null \
      || g++ -std=c++17 -Os -fstack-usage -c "$source" -o "$OUT/$name.o"
done

echo "--- largest stack frames (bytes)"
cat "$OUT"/*.su | awk -F'\t' '{ print $2 "\t" $1 }' | sort -rn | head -25

cat > "$OUT/sizes.cpp" <<'EOF'
#include <stdio.h>
#include "firmware/src/detector/DetectorModule.h"
#include "firmware/src/guard/GuardModule.h"
int main() {
  printf("Track %zu, LogEntry %zu, Frame %zu, Report %zu\n", sizeof(det::Track), sizeof(det::LogEntry),
         sizeof(det::Frame), sizeof(rid::Report));
  printf("DetectorModule %zu, Tracker %zu, CommandChannel %zu, Reply %zu, IgnoreList %zu\n",
         sizeof(det::DetectorModule), sizeof(det::Tracker), sizeof(cmdch::CommandChannel), sizeof(cmdch::Reply),
         sizeof(det::IgnoreList));
  printf("GuardModule %zu, KnownNetwork %zu, DisconnectReport %zu, NetworkReport %zu\n", sizeof(guard::GuardModule),
         sizeof(guard::KnownNetwork), sizeof(guard::DisconnectReport), sizeof(guard::NetworkReport));
  return 0;
}
EOF
echo "--- structure sizes (bytes)"
g++ -std=c++17 -I . "$OUT/sizes.cpp" -o "$OUT/sizes" && "$OUT/sizes"
