"""Logs the detector unit's console (its USB port) with the PC's clock; optionally types a word
into it after a while (e.g. "hang").

    unit_console.py COM14 SECONDS OUT.txt [WORD AFTER_SECONDS]
"""
import datetime
import sys
import time

import serial

name, seconds, out_path = sys.argv[1], float(sys.argv[2]), sys.argv[3]
word = sys.argv[4] if len(sys.argv) > 5 else None
word_at = time.time() + float(sys.argv[5]) if word else None
deadline = time.time() + seconds
port = None
pending = b""
with open(out_path, "w", encoding="utf-8") as out:
    def note(text):
        out.write(f"{datetime.datetime.now().strftime('%H:%M:%S.%f')[:-3]} {text}\n")
        out.flush()

    while time.time() < deadline:
        if port is None:
            try:
                port = serial.Serial()
                port.port = name
                port.baudrate = 115200
                port.timeout = 0.2
                port.dtr = False
                port.rts = False
                port.open()
                note("-- console open")
            except Exception:
                port = None
                time.sleep(0.3)
                continue
        try:
            if word and time.time() >= word_at:
                port.write((word + "\n").encode())
                note(f"-- typed: {word}")
                word = None
            pending += port.read(1024)
        except Exception:
            note("-- console closed (the unit restarted)")   # its USB port goes away with a restart
            try:
                port.close()
            except Exception:
                pass
            port = None
            pending = b""
            continue
        while b"\n" in pending:
            row, pending = pending.split(b"\n", 1)
            text = row.decode("utf-8", errors="replace").strip()
            if text:
                note(text)
