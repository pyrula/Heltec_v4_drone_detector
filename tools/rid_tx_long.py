"""Keeps the Remote ID test transmitter running longer than its 600 s limit per command.

    python rid_tx_long.py COM5 <total seconds>

Restarts the transmission in pieces of at most 600 s and writes one line per piece, with the
transmitter's own answer, so a log shows whether it really transmitted the whole time.
"""

import subprocess
import sys
import time
from pathlib import Path

port = sys.argv[1]
total_seconds = int(sys.argv[2])
PIECE_SECONDS = 600
rid_tx = str(Path(__file__).with_name("rid_tx.py"))


def transmitter(command):
    result = subprocess.run([sys.executable, rid_tx, port, command], capture_output=True, text=True, timeout=30)
    lines = [line.strip() for line in result.stdout.splitlines() if line.strip()]
    return lines[-1] if lines else "NO ANSWER"


remaining = total_seconds
while remaining > 0:
    piece = min(PIECE_SECONDS, remaining)
    print(time.strftime("%H:%M:%S"), transmitter(f"start {piece}"), flush=True)
    time.sleep(piece + 1)
    remaining -= piece
print(time.strftime("%H:%M:%S"), transmitter("status"), flush=True)
print(time.strftime("%H:%M:%S"), "finished", flush=True)
