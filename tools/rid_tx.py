"""Sends commands to the Remote ID test transmitter (second Heltec V4) and prints its answers.

    python rid_tx.py COM5 status
    python rid_tx.py COM5 "set lat 52.2297" "set lon 21.0122" "start 30"

Every serial operation has a timeout, so a module that does not answer cannot hang the script.
"""

import sys
import time

import serial

port = sys.argv[1]
commands = sys.argv[2:]

link = serial.Serial()
link.port = port
link.baudrate = 115200
link.timeout = 0.2
link.write_timeout = 2.0
link.dtr = False
link.rts = False
link.open()

try:
    time.sleep(0.3)
    link.reset_input_buffer()
    for command in commands:
        link.write((command + "\n").encode())
        link.flush()
        deadline = time.time() + 2.0
        answer = b""
        while time.time() < deadline:
            chunk = link.read(256)
            if chunk:
                answer += chunk
                deadline = min(deadline, time.time() + 0.4)   # answers are short: stop soon after the last byte
        text = answer.decode("utf-8", errors="replace").strip()
        print(f"> {command}\n  " + (text.replace("\n", "\n  ") if text else "NO ANSWER"))
        if not text:
            sys.exit(2)
finally:
    link.close()
