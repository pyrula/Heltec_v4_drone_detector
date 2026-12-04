"""Sends several commands to the module's command channel in one short session.

Arguments after the port are commands; "wait:N" pauses N seconds between them.
Stops with a clear message at the first command that gets no answer.

    python run_commands.py COM3 "det on" wait:10 "det" "det ch"
"""

import sys
import time

from cmd_channel_usb_test import Companion
from detector_usb_test import Session

port = sys.argv[1]
steps = sys.argv[2:]

device = Companion(port)
try:
    session = Session(device)
    session.connect()
    waiting = session.waiting_messages()
    if waiting:
        print("waiting messages:", waiting)

    for step in steps:
        if step.startswith("wait:"):
            time.sleep(float(step[5:]))
            continue
        expected = 2 if step in ("status", "help") else 1
        answer, seconds = session.command(step, expected)
        if not answer:
            print(f"> {step}\n  NO ANSWER after {seconds:.1f} s - stopping")
            sys.exit(2)
        print(f"> {step}  ({seconds:.2f} s)\n  " + answer.replace("\n", "\n  "))
except RuntimeError as error:
    print(f"NO ANSWER: {error}")
    sys.exit(2)
finally:
    device.close()
