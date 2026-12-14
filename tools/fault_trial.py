"""Has the detector unit report a made-up fault of its self-test and prints what the detector says.

    fault_trial.py COM3 COM14 BITS SECONDS

Opens the detector first, then sends "fault BITS" to the unit's console (the unit restarts and
its self-test reports those faults once), and prints every message of the detector for SECONDS.
"""
import datetime
import sys
import time

import serial

from cmd_channel_usb_test import PUSH_MSG_WAITING, Companion
from detector_usb_test import Session

detector_port, unit_port, bits, seconds = sys.argv[1], sys.argv[2], sys.argv[3], float(sys.argv[4])


def stamp():
    return datetime.datetime.now().strftime("%H:%M:%S.%f")[:-4]


device = Companion(detector_port)
try:
    session = Session(device)
    session.connect()
    session.waiting_messages()

    unit = serial.Serial()
    unit.port = unit_port
    unit.baudrate = 115200
    unit.timeout = 0.2
    unit.dtr = False
    unit.rts = False
    unit.open()
    time.sleep(0.3)
    unit.write(f"fault {bits}\n".encode())
    unit.flush()
    time.sleep(0.2)
    unit.close()
    print(f"{stamp()} unit told: fault {bits}")

    started = time.time()
    while time.time() - started < seconds:
        device.wait_for_push(PUSH_MSG_WAITING, 0.3)
        for text in session.waiting_messages():
            print(f"{stamp()} " + text.replace("\n", " | "))
    answer, _ = session.command("unit", 1)
    print(f"{stamp()} > unit | " + answer.replace("\n", " | "))
finally:
    device.close()
