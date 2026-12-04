"""Sends one command to the module's command channel over USB and prints the answer.

    python send_command.py COM3 "det"
"""

import sys

from cmd_channel_usb_test import Companion
from detector_usb_test import Session

port = sys.argv[1]
text = sys.argv[2]
expected_messages = int(sys.argv[3]) if len(sys.argv) > 3 else 1

device = Companion(port)
try:
    session = Session(device)
    session.connect()
    earlier = session.waiting_messages()
    if earlier:
        print("waiting messages:", earlier)
    answer, seconds = session.command(text, expected_messages)
    print(f"{answer}\n({seconds:.2f} s)")
finally:
    device.close()
