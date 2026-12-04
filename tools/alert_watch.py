"""Runs commands on the detector, then prints every message it sends for a while.

    python alert_watch.py COM3 <seconds> [command ...] [tx:COM5:start 20]

The commands run first; after that the script only listens, so alerts show up with the
time (seconds since the last command) at which they arrived.

An argument "tx:<port>:<command>" is sent to the test transmitter at the moment the
listening starts, so the times are measured from the start of the transmission.
"""

import sys
import time

import serial

from cmd_channel_usb_test import PUSH_MSG_WAITING, Companion
from detector_usb_test import Session

port = sys.argv[1]
seconds = float(sys.argv[2])
commands = [argument for argument in sys.argv[3:] if not argument.startswith("tx:")]
transmitter_orders = [argument[3:].split(":", 1) for argument in sys.argv[3:] if argument.startswith("tx:")]


def order_transmitter(tx_port, command):
    link = serial.Serial()
    link.port = tx_port
    link.baudrate = 115200
    link.timeout = 0.3
    link.write_timeout = 2.0
    link.dtr = False
    link.rts = False
    link.open()
    try:
        link.write((command + "\n").encode())
        link.flush()
    finally:
        link.close()

device = Companion(port)
try:
    session = Session(device)
    session.connect()
    for text in session.waiting_messages():
        print("(waiting) " + text.replace("\n", "\n          "))

    for command in commands:
        answer, _ = session.command(command, 2 if command == "status" else 1)
        print(f"> {command}\n  " + (answer.replace("\n", "\n  ") or "NO ANSWER"))
        if not answer:
            sys.exit(2)

    for tx_port, command in transmitter_orders:
        order_transmitter(tx_port, command)
        print(f"transmitter {tx_port}: {command}")
    started = time.time()
    while time.time() - started < seconds:
        device.wait_for_push(PUSH_MSG_WAITING, 0.5)
        try:
            for text in session.waiting_messages():
                print(f"[{time.time() - started:5.1f} s] " + text.replace("\n", "\n          "))
        except RuntimeError as error:
            # The module does not answer over USB while MeshCore writes its contact file
            # (seconds): the message stays in its queue and is fetched at the next try.
            print(f"[{time.time() - started:5.1f} s] (no answer for a moment: {error})")
            time.sleep(2.0)
except RuntimeError as error:
    print(f"NO ANSWER: {error}")
    sys.exit(2)
finally:
    device.close()
