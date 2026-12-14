"""Measures how long the detector takes to raise an alert after the test transmitter starts.

    detect_trials.py COM3 COM16 TRIALS TIMEOUT "alert text" [--no-reset | --reset-guard] "set channel 149" ...

Before every trial the detector gets "det off", "det on" (forgets what it tracks; with
--reset-guard: "guard off", "guard on", which forgets the attacks it follows), then a
pause of random length, so that the transmitter's rhythm meets the detector's in a new way
each time. The time runs from the moment "start" is written to the transmitter's port to the
moment the alert reaches this PC. The transmitter is stopped after every trial.

The detector lets six alerts out per minute and holds a seventh back (cmdch::AlertBudget):
trials closer together than ten seconds would measure that wait, not the detection. So a
trial starts no sooner than MIN_GAP seconds after the alert before it.
"""
import datetime
import random
import statistics
import sys
import time

import serial

from cmd_channel_usb_test import PUSH_MSG_WAITING, Companion
from detector_usb_test import Session

detector_port = sys.argv[1]
transmitter_port = sys.argv[2]
trials = int(sys.argv[3])
timeout = float(sys.argv[4])
wanted = sys.argv[5]
settings = sys.argv[6:]
reset_detector = "--no-reset" not in settings
reset_word = "guard" if "--reset-guard" in settings else "det"
gap_override = [setting for setting in settings if setting.startswith("--gap=")]
settings = [setting for setting in settings
            if setting not in ("--no-reset", "--reset-guard") and not setting.startswith("--gap=")]


def stamp():
    return datetime.datetime.now().strftime("%H:%M:%S.%f")[:-4]


transmitter = serial.Serial()
transmitter.port = transmitter_port
transmitter.baudrate = 115200
transmitter.timeout = 0.2
transmitter.write_timeout = 2.0
transmitter.dtr = False
transmitter.rts = False
transmitter.open()


def tell_transmitter(command, listen=0.5):
    transmitter.write((command + "\n").encode())
    transmitter.flush()
    deadline = time.time() + listen
    answer = b""
    while time.time() < deadline:
        answer += transmitter.read(256)
    return answer.decode("utf-8", "replace").strip().replace("\r", "").replace("\n", " | ")


# (--gap=25: also longer than a hold of the radio and the pause after it, see detector/ChannelHold.h)
MIN_GAP = float(gap_override[0].split("=")[1]) if gap_override else 10.5

detector = Companion(detector_port)
times = []
missed = 0
last_alert = time.time()   # (a series before this one may just have ended with one)
try:
    time.sleep(0.3)
    transmitter.reset_input_buffer()
    tell_transmitter("stop")
    for setting in settings:
        print(f"{stamp()} transmitter > {setting}: {tell_transmitter(setting)}")

    session = Session(detector)
    session.connect()
    session.waiting_messages()
    for trial in range(1, trials + 1):
        wait = MIN_GAP - (time.time() - last_alert)
        if wait > 0:
            time.sleep(wait)
        if reset_detector:
            session.command(f"{reset_word} off")
            session.command(f"{reset_word} on")
        time.sleep(1.5 + random.random())
        session.waiting_messages()

        started = time.time()
        transmitter.write(f"start {int(timeout) + 2}\n".encode())
        transmitter.flush()
        found = None
        others = []
        while found is None and time.time() - started < timeout:
            detector.wait_for_push(PUSH_MSG_WAITING, 0.1)
            try:
                for text in session.waiting_messages():
                    if wanted in text and found is None:
                        found = (time.time() - started, text)
                    else:
                        others.append(text)
            except RuntimeError as error:
                others.append(f"(no answer for a moment: {error})")
                time.sleep(1.0)
        said = tell_transmitter("stop", 0.6)
        if found is None:
            missed += 1
            print(f"{stamp()} trial {trial}: NO ALERT within {timeout:.0f} s")
        else:
            times.append(found[0])
            last_alert = time.time()
            print(f"{stamp()} trial {trial}: {found[0]:5.1f} s  {found[1].splitlines()[0][:110]}")
        for text in others:
            print(f"             also: {text.splitlines()[0][:120]}")
        if trial == 1:
            print(f"             transmitter: {said[:200]}")
        time.sleep(1.0)
finally:
    try:
        tell_transmitter("stop", 0.3)
    finally:
        transmitter.close()
        detector.close()

ordered = sorted(times)
print("times [s]: " + ", ".join(f"{value:.1f}" for value in ordered))
if ordered:
    print(f"alerts {len(ordered)} of {trials}, median {statistics.median(ordered):.1f} s, "
          f"longest {ordered[-1]:.1f} s, missed {missed}")
else:
    print(f"alerts 0 of {trials}")
