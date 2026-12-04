#!/bin/bash
# Regenerates the Remote ID test vectors with the reference implementation.
# Run inside WSL. Needs third_party/opendroneid-core-c (tools/fetch_opendroneid.ps1 or a git clone).
set -e

HERE="$(cd "$(dirname "$0")" && pwd)"
REFERENCE="$HERE/../../third_party/opendroneid-core-c/libopendroneid"
OUTPUT="$HERE/../../firmware/test/test_remote_id/rid_test_vectors.h"

mkdir -p /tmp/rid_vectors "$(dirname "$OUTPUT")"
gcc -std=gnu11 -Wall -DODID_DISABLE_PRINTF -I "$REFERENCE" \
  "$HERE/gen_vectors.c" "$REFERENCE/opendroneid.c" "$REFERENCE/wifi.c" \
  -lm -o /tmp/rid_vectors/gen_vectors

/tmp/rid_vectors/gen_vectors > "$OUTPUT"
echo "written: $OUTPUT ($(wc -l < "$OUTPUT") lines)"
