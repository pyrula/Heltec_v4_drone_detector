"""How well the C5 hears the access points around: its own search, then every channel that has
one, parked on for a while, with each access point's beacons counted against those it sent.

    c5_reception.py COM13 LOG.txt [SECONDS_PER_CHANNEL] [extra channels ...]
"""
import datetime
import re
import sys
import time

import serial


def clock():
    return datetime.datetime.now().strftime("%H:%M:%S")


def main():
    port_name, log_path = sys.argv[1], sys.argv[2]
    seconds = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    extra = [int(value) for value in sys.argv[4:]]
    port = serial.Serial()
    port.port = port_name
    port.baudrate = 115200
    port.timeout = 0.2
    port.dtr = False
    port.rts = False
    port.open()
    with open(log_path, "a", encoding="utf-8") as out:
        def say(text):
            print(text, flush=True)
            out.write(text + "\n")
            out.flush()

        def run(command, end_marker, limit):
            say(f"{clock()} > {command}")
            port.write((command + "\n").encode())
            port.flush()
            rows, pending = [], b""
            deadline = time.time() + limit
            while time.time() < deadline:
                pending += port.read(256)
                while b"\n" in pending:
                    row, pending = pending.split(b"\n", 1)
                    text = row.decode("utf-8", errors="replace").strip()
                    if not text or text.startswith("t="):
                        continue
                    say(f"{clock()}   {text}")
                    rows.append(text)
                    if text.startswith(end_marker) or text.startswith("ERR"):
                        return rows
            say(f"{clock()}   (no end within {limit} s)")
            return rows

        run("quiet on", "OK", 3)
        run("wifi off", "OK", 5)
        run("ble off", "OK", 5)
        found = run("scan", "SCAN end", 40)
        channels = sorted({int(match.group(1)) for match in (re.search(r"ch (\d+) rssi", row) for row in found) if match} | set(extra))
        say(f"channels to park on: {channels}")
        for channel in channels:
            run(f"park {channel} {seconds}", "PARK end", seconds + 10)
        run("quiet off", "OK", 3)
    port.close()


main()
