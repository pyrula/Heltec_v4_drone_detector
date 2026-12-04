"""Measures how long the module takes to accept and answer commands, with long timeouts.

    python time_commands.py COM3 "ping" "det" "det autostart off"
"""

import struct
import sys
import time

from cmd_channel_usb_test import PUSH_MSG_WAITING, Companion, read_channels

port = sys.argv[1]
commands = sys.argv[2:]

device = Companion(port)
try:
    time.sleep(1.0)
    device.serial.reset_input_buffer()
    device.buffer = b""
    max_channels = device.introduce()
    channels = read_channels(device, max_channels)
    channel_idx = [idx for idx, (name, _) in channels.items() if name == "NodeCmd"][0]
    if not device.verify_channel(channel_idx, "NodeCmd"):
        raise RuntimeError("could not confirm the command channel slot")
    device.drain_messages()

    for text in commands:
        started = time.time()
        device.send(bytes([3, 0, channel_idx]) + struct.pack("<I", int(time.time())) + text.encode())
        device.read_response(40.0)
        accepted = time.time() - started
        device.wait_for_push(PUSH_MSG_WAITING, 40.0)
        ready = time.time() - started
        device.send([10])
        frame = device.read_response(40.0)
        answer = frame[11:].decode(errors="replace") if frame and frame[0] == 17 else repr(frame)
        print(f"{text!r}: accepted {accepted:.2f} s, answer ready {ready:.2f} s, fetched {time.time() - started:.2f} s")
        print("    " + answer.replace("\n", " | "))
finally:
    device.close()
