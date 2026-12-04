"""Puts an ESP32-S3 (built-in USB serial/JTAG) into its ROM download mode and shows what
it prints. Every serial operation has a timeout, so a stalled port cannot hang this script.

Afterwards flash with esptool using "--before no_reset".
"""

import sys
import time

import serial

port = sys.argv[1] if len(sys.argv) > 1 else "COM3"
listen_secs = float(sys.argv[2]) if len(sys.argv) > 2 else 3.0

link = serial.Serial()
link.port = port
link.baudrate = 115200
link.timeout = 0.2
link.write_timeout = 1.0
link.dtr = False
link.rts = False
link.open()

# the sequence esptool uses for the USB serial/JTAG peripheral
link.rts = False
link.dtr = False
time.sleep(0.1)
link.dtr = True     # hold the boot-mode pin
link.rts = False
time.sleep(0.1)
link.rts = True     # reset
link.dtr = False
link.rts = True
time.sleep(0.1)
link.dtr = False
link.rts = False    # release reset: the ROM samples the boot-mode pin

started = time.time()
output = b""
while time.time() - started < listen_secs:
    chunk = link.read(256)
    if chunk:
        output += chunk
        print(f"[{time.time() - started:5.1f} s] {chunk.decode('utf-8', errors='replace').strip()}")
link.close()

text = output.decode("utf-8", errors="replace")
if not text.strip():
    print("(no output)")
print("DOWNLOAD MODE" if text.rstrip().endswith("waiting for download") else "not in download mode at the end")
