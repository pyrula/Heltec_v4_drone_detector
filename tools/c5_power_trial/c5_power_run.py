"""Drives the C5 power trial over its serial port.

    c5_power_run.py COM13 check                 every command once, a few seconds each
    c5_power_run.py COM13 run SECONDS LOG.txt   the measurement: each state for SECONDS

The log gets one line per state with the clock times of its start and end (the meter's log is
cut by them), and everything the board printed.
"""
import datetime
import sys
import time

import serial

STATES = [
    ("1 base (nothing on)", []),
    ("2 wifi 5", ["wifi 5"]),
    ("3 wifi 5 + ble 20", ["ble 20"]),
    ("4 wifi both + ble 20", ["wifi both"]),
    ("5 wifi 24", ["ble off", "wifi 24"]),
    ("6 ble 100", ["wifi off", "ble 100"]),
    ("7a wifi 5 + ble 20, cpu 160", ["wifi 5", "ble 20", "cpu 160"]),
    ("7b wifi 5 + ble 20, cpu 80", ["cpu 80"]),
    ("8 all off again", ["wifi off", "ble off", "cpu 240"]),
]
SETTLE_SECONDS = 8      # left out of each state's window: the switch itself


def clock():
    return datetime.datetime.now().strftime("%H:%M:%S")


class Board:
    def __init__(self, port, out):
        self.serial = serial.Serial()
        self.serial.port = port
        self.serial.baudrate = 115200
        self.serial.timeout = 0.2
        self.serial.dtr = False      # the reset lines stay idle: opening the port must not restart the board
        self.serial.rts = False
        self.serial.open()
        self.out = out

    def say(self, text):
        print(text, flush=True)
        if self.out:
            self.out.write(text + "\n")
            self.out.flush()

    def listen(self, seconds):
        deadline = time.time() + seconds
        pending = b""
        while time.time() < deadline:
            pending += self.serial.read(256)
            while b"\n" in pending:
                row, pending = pending.split(b"\n", 1)
                text = row.decode("utf-8", errors="replace").strip()
                if text:
                    self.say(f"{clock()}   {text}")

    def command(self, text, wait=2.5):
        self.say(f"{clock()} > {text}")
        self.serial.write((text + "\n").encode())
        self.serial.flush()
        self.listen(wait)


def main():
    port, mode = sys.argv[1], sys.argv[2]
    if mode == "check":
        board = Board(port, None)
        board.listen(1.0)
        for text, wait in (("stat", 2), ("wifi 24", 6), ("stat", 2), ("wifi 5", 8), ("stat", 2), ("wifi both", 6), ("stat", 2),
                           ("ble 20", 8), ("stat", 2), ("ble 100", 6), ("stat", 2), ("cpu 80", 3), ("cpu 160", 3),
                           ("cpu 240", 3), ("wifi off", 3), ("ble off", 3), ("stat", 2)):
            board.command(text, wait)
        return
    seconds = float(sys.argv[3])
    with open(sys.argv[4], "a", encoding="utf-8") as out:
        board = Board(port, out)
        # a fresh start, so that the first state is the board with no radio ever switched on
        board.serial.rts = True
        time.sleep(0.2)
        board.serial.rts = False
        board.say(f"{clock()} reset")
        board.listen(4.0)
        board.command("stat")
        for name, commands in STATES:
            for text in commands:
                board.command(text)
            board.listen(SETTLE_SECONDS)
            start = clock()
            board.listen(seconds)
            board.say(f"STATE | {name} | {start} | {clock()}")
        board.say("DONE")


main()
