"""Sends commands, resets the module over the USB lines, waits, then sends more commands.

    python reboot_check.py COM3 "det on" -- 11 -- "det"
                                before    wait   after the reboot
"""

import sys
import time

from cmd_channel_usb_test import Companion
from detector_usb_test import Session

port = sys.argv[1]
arguments = sys.argv[2:]
first_split = arguments.index("--")
second_split = arguments.index("--", first_split + 1)
before = arguments[:first_split]
wait_seconds = float(arguments[first_split + 1])
after = arguments[second_split + 1:]


def run(session, commands):
    for text in commands:
        answer, seconds = session.command(text, 2 if text == "status" else 1)
        print(f"> {text}  ({seconds:.2f} s)\n  " + (answer.replace("\n", "\n  ") or "NO ANSWER"))
        if not answer:
            sys.exit(2)


device = Companion(port)
try:
    session = Session(device)
    session.connect()
    session.waiting_messages()
    run(session, before)

    print("-- reset --")
    device.reset_device()
    device.flush_stale_input()
    session.connect()
    time.sleep(wait_seconds)
    print(f"unsolicited messages in the first {wait_seconds:.0f} s:", session.waiting_messages())
    run(session, after)
except RuntimeError as error:
    print(f"NO ANSWER: {error}")
    sys.exit(2)
finally:
    device.close()
