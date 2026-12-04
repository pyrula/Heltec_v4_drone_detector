"""Measures how long the detector needs to notice the test transmitter.

One trial: the transmitter starts, the detector's count of decoded Remote ID frames is
polled twice a second, and the time until it first increases is reported.

    python detect_latency.py <detector port> <transmitter port> <mode> [channel] [timeout]

mode: beacon (WiFi beacons only), nan (WiFi NAN only), ble (Bluetooth only)
"""

import re
import sys
import time

import serial

from cmd_channel_usb_test import Companion
from detector_usb_test import Session

detector_port, transmitter_port, mode = sys.argv[1], sys.argv[2], sys.argv[3]
channel = int(sys.argv[4]) if len(sys.argv) > 4 else 6
timeout = float(sys.argv[5]) if len(sys.argv) > 5 else 20.0

MODES = {
    "beacon": ("on", "off", "off"),
    "nan": ("off", "on", "off"),
    "ble": ("off", "off", "on"),
}
wifi, nan, ble = MODES[mode]


def transmitter(commands):
    link = serial.Serial()
    link.port = transmitter_port
    link.baudrate = 115200
    link.timeout = 0.3
    link.write_timeout = 2.0
    link.dtr = False
    link.rts = False
    link.open()
    try:
        for command in commands:
            link.write((command + "\n").encode())
            link.flush()
            # "start" brings the WiFi radio up before it answers: allow a moment
            deadline = time.time() + 3.0
            answer = ""
            while time.time() < deadline and "\n" not in answer:
                answer += link.read(200).decode("utf-8", errors="replace")
            answer = answer.strip()
            if not answer or answer.startswith("ERROR"):
                raise RuntimeError(f"transmitter: {command!r} -> {answer or 'no answer'}")
    finally:
        link.close()


def decoded_count(session):
    status, _ = session.command("det")
    match = re.search(r"rid: (\d+) decoded", status)
    if not match:
        raise RuntimeError(f"unexpected detector status: {status!r}")
    return int(match.group(1))


device = Companion(detector_port)
try:
    session = Session(device)
    session.connect()
    session.waiting_messages()

    transmitter(["stop", f"set wifi {wifi}", f"set nan {nan}", f"set ble {ble}", f"set channel {channel}"])
    session.command("det off")
    session.command("det on")
    time.sleep(1.0)
    baseline = decoded_count(session)

    transmitter([f"start {int(timeout) + 3}"])
    started = time.time()
    latency = None
    while time.time() - started < timeout:
        time.sleep(0.4)
        if decoded_count(session) > baseline:
            latency = time.time() - started
            break
    transmitter(["stop"])

    label = f"{mode}" + (f" on channel {channel}" if mode == "beacon" else "")
    if latency is None:
        print(f"{label}: NOT detected within {timeout:.0f} s")
    else:
        print(f"{label}: first frame decoded after {latency:.1f} s")
except RuntimeError as error:
    print(f"NO ANSWER: {error}")
    sys.exit(2)
finally:
    device.close()
