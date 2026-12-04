"""Hardware check: the channels survive saves into both copies of their file and a restart.

Needs the firmware in the usb variant:
    %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe tools\\channel_save_check.py COM3

Reads all channels, writes the first one back unchanged twice (each time the module saves
its channel file, into the other copy), restarts the module with its own reboot command and
compares the channels with what was read before. Nothing is changed; secrets are not printed.
"""

import re
import sys

from cmd_channel_usb_test import RESP_ERR, RESP_OK, Companion, read_channels
from detector_usb_test import Session

CMD_SET_CHANNEL = 32


def saves_line(session):
    answer, _ = session.command("status", 2, timeout=12.0)
    found = re.search(r"saves: (.*)", answer)
    return found.group(1) if found else "?"


def main():
    device = Companion(sys.argv[1])
    try:
        session = Session(device)
        max_channels = device.introduce()
        session.connect()
        session.waiting_messages()
        before = read_channels(device, max_channels)
        print(f"channels before: {len(before)}: " + ", ".join(name for name, _ in before.values()))
        print("saves:", saves_line(session))

        first_idx = min(before)
        name, secret = before[first_idx]
        frame = bytes([CMD_SET_CHANNEL, first_idx]) + name.encode("utf-8").ljust(32, b"\0") + bytes(secret)
        for _ in range(2):
            answer = device.request(frame, expected={RESP_OK, RESP_ERR})
            if answer is None or answer[0] != RESP_OK:
                print("FAIL: the module did not take the channel back")
                return 1
            print("saves:", saves_line(session))

        device.reset_device()
        session.connect()
        after = read_channels(device, max_channels)
        print("after the restart, saves:", saves_line(session))
        same = after == before
        print("RESULT:", "channels unchanged" if same else f"FAIL: channels differ ({len(before)} before, {len(after)} after)")
        return 0 if same else 1
    finally:
        device.close()


if __name__ == "__main__":
    sys.exit(main())
