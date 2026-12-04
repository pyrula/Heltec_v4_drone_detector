"""Resets the ESP32-S3 over its USB serial lines, shows the boot log, then tries the
companion protocol query a few times."""

import struct
import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM3"
listen_secs = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0

link = serial.Serial()
link.port = port
link.baudrate = 115200
link.timeout = 0.2
link.write_timeout = 2.0   # a firmware without the USB interface never reads: do not block
link.dtr = False
link.rts = False
link.open()

link.rts = True    # pull EN low (DTR stays released, so the chip boots the application)
time.sleep(0.2)
link.rts = False

started = time.time()
raw = b""
while time.time() - started < listen_secs:
    raw += link.read(512)
print(f"{len(raw)} bytes in the first {listen_secs:.0f} s after reset:")
print(raw.decode("utf-8", errors="replace"))

for attempt in range(4):
    link.write(b"<" + struct.pack("<H", 2) + bytes([22, 3]))
    link.flush()
    time.sleep(1.0)
    answer = link.read(512)
    print(f"query {attempt + 1}: {len(answer)} bytes: {answer[:80]!r}")
    if answer:
        break

link.close()
