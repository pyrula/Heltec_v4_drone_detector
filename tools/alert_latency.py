"""Measures the time from the start of a transmission to the detector's alert.

    python alert_latency.py <detector port> <transmitter port> <mode> <channel> <interval ms> <trials> [timeout]

mode: beacon (WiFi beacons only), nan (WiFi NAN only), ble (Bluetooth only), all
Each trial restarts detection (so the drone is new again) and prints its result at once.
"""

import json
import sys
import time
from pathlib import Path

import serial

from cmd_channel_usb_test import PUSH_MSG_WAITING, Companion
from detector_usb_test import Session

detector_port, transmitter_port, mode = sys.argv[1], sys.argv[2], sys.argv[3]
channel = int(sys.argv[4])
interval_ms = int(sys.argv[5])
trials = int(sys.argv[6])
timeout = float(sys.argv[7]) if len(sys.argv) > 7 else 15.0

MODES = {
    "beacon": ("on", "off", "off"),
    "nan": ("off", "on", "off"),
    "ble": ("off", "off", "on"),
    "all": ("on", "on", "on"),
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
            link.reset_input_buffer()
            link.write((command + "\n").encode())
            link.flush()
            deadline = time.time() + 3.0
            answer = ""
            while time.time() < deadline and "\n" not in answer:
                answer += link.read(200).decode("utf-8", errors="replace")
            if not answer.strip() or answer.strip().startswith("ERROR"):
                raise RuntimeError(f"transmitter: {command!r} -> {answer.strip() or 'no answer'}")
    finally:
        link.close()


ALERTS_PER_MINUTE = 6
ALERT_WINDOW_SECONDS = 62.0

# Alerts of earlier runs count towards the limit too, so their times are kept between runs.
HISTORY_FILE = Path(__file__).with_name(".alert_latency_history.json")

device = Companion(detector_port)
results = []
try:
    alert_moments = json.loads(HISTORY_FILE.read_text())
except (OSError, ValueError):
    alert_moments = []
try:
    session = Session(device)
    session.connect()
    session.waiting_messages()
    transmitter(["stop", f"set wifi {wifi}", f"set nan {nan}", f"set ble {ble}", f"set channel {channel}",
                 f"set interval {interval_ms}"])

    for trial in range(1, trials + 1):
        # The detector sends at most 6 alerts a minute; a trial started above that limit
        # would measure the limiter, not the scanner.
        recent = [moment for moment in alert_moments if time.time() - moment < ALERT_WINDOW_SECONDS]
        if len(recent) >= ALERTS_PER_MINUTE - 1:
            pause = ALERT_WINDOW_SECONDS - (time.time() - recent[-(ALERTS_PER_MINUTE - 1)])
            print(f"  waiting {pause:.0f} s (alert limit)", flush=True)
            time.sleep(pause)
        session.command("det off")
        session.command("det on")
        time.sleep(1.0)
        session.waiting_messages()
        device.pushes.clear()

        transmitter([f"start {int(timeout) + 2}"])
        started = time.time()
        latency = None
        while time.time() - started < timeout and latency is None:
            device.wait_for_push(PUSH_MSG_WAITING, 0.3)
            for text in session.waiting_messages():
                if text.startswith("DRONE"):
                    latency = time.time() - started
                    alert_moments.append(time.time())
        transmitter(["stop"])
        results.append(latency)
        print(f"trial {trial}: " + (f"alert after {latency:.1f} s" if latency is not None else f"NO alert within {timeout:.0f} s"),
              flush=True)

    session.command("det off")
    detected = [value for value in results if value is not None]
    label = mode + (f" ch {channel}" if mode == "beacon" else "") + f" every {interval_ms} ms"
    print(f"{label}: {len(detected)}/{len(results)} within {timeout:.0f} s"
          + (f", slowest {max(detected):.1f} s" if detected else ""))
except RuntimeError as error:
    print(f"NO ANSWER: {error}")
    sys.exit(2)
finally:
    device.close()
    HISTORY_FILE.write_text(json.dumps(alert_moments[-ALERTS_PER_MINUTE:]))
