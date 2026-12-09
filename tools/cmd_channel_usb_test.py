"""Hardware test of the command channel over the USB companion interface.

Needs the firmware built from env heltec_v4_companion_radio_usb_cmd and pyserial:
    %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe cmd_channel_usb_test.py COM3

Nothing in this test is transmitted over LoRa: commands on the command channel are
executed locally, and the only other send uses a channel index that does not exist.
"""

import json
import re
import struct
import sys
import time

import serial

CMD_APP_START = 1
CMD_SEND_CHANNEL_TXT_MSG = 3
CMD_GET_DEVICE_TIME = 5
CMD_SET_DEVICE_TIME = 6
CMD_SYNC_NEXT_MESSAGE = 10
CMD_REBOOT = 19
CMD_DEVICE_QUERY = 22
CMD_GET_CHANNEL = 31

RESP_OK = 0
RESP_ERR = 1
RESP_SELF_INFO = 5
RESP_CURR_TIME = 9
RESP_NO_MORE_MESSAGES = 10
RESP_DEVICE_INFO = 13
RESP_CHANNEL_MSG_RECV = 8      # older layout, used until the app has introduced itself
RESP_CHANNEL_MSG_RECV_V3 = 17
RESP_CHANNEL_INFO = 18
PUSH_MSG_WAITING = 0x83

# every answer the module can give to "next message, please"
MESSAGE_RESPONSES = {7, RESP_CHANNEL_MSG_RECV, RESP_NO_MORE_MESSAGES, 16, RESP_CHANNEL_MSG_RECV_V3, 27}

APP_PROTOCOL_VERSION = 3
CHANNEL_NAME = "NodeCmd"

# The module's USB port holds back data that ends on a full 64-byte packet until it sends
# something more (the firmware writes a frame's 3-byte header and its body separately, and no
# empty packet follows a full one). A body of exactly 64 bytes, or 61 when both go out
# together, therefore stays in the module: seen on 2026-12-09 with the answer to "app start",
# which is 64 bytes long for some node names. Asking for the time is harmless and makes the
# module send a short frame, which brings the held data along.
NUDGE_AFTER_SILENCE = 0.6     # seconds without any frame while one is awaited
NUDGE_AFTER_STUMP = 0.3       # seconds a frame has stayed incomplete
CUT_FRAME_AFTER = 1.5         # seconds after which an incomplete frame is given up
SENDER_PREFIX = "node: "


class Companion:
    def __init__(self, port):
        self.serial = serial.Serial()
        self.serial.port = port
        self.serial.baudrate = 115200
        self.serial.timeout = 0.05
        self.serial.write_timeout = 2.0   # never block forever if the firmware stops reading
        self.serial.dtr = False   # keep the ESP32-S3 USB reset lines idle while opening
        self.serial.rts = False
        self.serial.open()
        self.buffer = b""
        self.pushes = []
        # Seconds to wait for the answer to a request. The module pauses for up to about 5 s
        # while it rewrites its contact file, and an answer that arrives after we gave up
        # puts every later request out of step.
        self.default_timeout = 8.0
        self.cut_frames = 0          # frames the module did not finish
        self.nudges = 0              # times held-back data had to be asked out
        self.flush_stale_input()

    def flush_stale_input(self):
        """Discards what the module sent while nobody was reading.

        Frames pushed while the port was closed sit in the module's USB buffer, sometimes
        cut in half, and come out when the port opens. The protocol has no checksum, so
        such a fragment would otherwise be taken for the start of a frame.
        """
        quiet_since = time.time()
        deadline = quiet_since + 3.0
        while time.time() - quiet_since < 0.4 and time.time() < deadline:
            if self.serial.read(4096):
                quiet_since = time.time()
        self.buffer = b""

    def close(self):
        self.serial.close()

    def send(self, payload):
        self.serial.write(b"<" + struct.pack("<H", len(payload)) + bytes(payload))
        self.serial.flush()

    def take_frame(self):
        """A complete frame from what has been read so far, or None. Reads nothing."""
        while True:
            start = self.buffer.find(b">")
            if start < 0:
                self.buffer = b""
                return None
            self.buffer = self.buffer[start:]
            if len(self.buffer) < 3:
                return None
            (length,) = struct.unpack_from("<H", self.buffer, 1)
            if length == 0 or length > 176:   # not a frame header, skip this byte
                self.buffer = self.buffer[1:]
                continue
            if len(self.buffer) < 3 + length:
                return None
            frame = self.buffer[3:3 + length]
            self.buffer = self.buffer[3 + length:]
            if frame[0] == RESP_CURR_TIME:    # the answer to a nudge, of no interest to anyone
                continue
            return frame

    def nudge(self):
        """Makes the module send a short frame, which brings out data its USB port held back."""
        self.nudges += 1
        self.send([CMD_GET_DEVICE_TIME])

    def read_frame(self, timeout):
        started = time.time()
        deadline = started + timeout
        incomplete_since = None
        nudged = False
        while True:
            frame = self.take_frame()
            if frame is not None:
                return frame
            now = time.time()
            # A header whose body does not follow within a moment is held back by the USB
            # port; if asking it out does not help, it was not a header or the frame was cut.
            if self.buffer:
                if incomplete_since is None:
                    incomplete_since = now
                elif now - incomplete_since > CUT_FRAME_AFTER:
                    self.buffer = self.buffer[1:]
                    self.cut_frames += 1
                    incomplete_since = None
                    continue
                elif now - incomplete_since > NUDGE_AFTER_STUMP and not nudged:
                    self.nudge()
                    nudged = True
            else:
                incomplete_since = None
                if not nudged and now - started > NUDGE_AFTER_SILENCE and now < deadline:
                    self.nudge()
                    nudged = True
            if now > deadline:
                return None
            self.buffer += self.serial.read(512)

    def settle_input(self):
        """Before a request: deal with what arrived since the last one.

        Over USB the module now and then cuts a frame short (seen on 2026-12-02 with the
        large packet-log pushes). Left in the buffer, such a stump would take the first
        bytes of the next answer for its missing end and that answer would be lost. So a
        frame that is still incomplete after a moment is asked out (see NUDGE_AFTER_STUMP)
        and, if that does not complete it, discarded here, before anything new is asked.
        Pushes are kept; stale answers are dropped.
        """
        incomplete_since = time.time()
        nudged = False
        while True:
            waiting = self.serial.in_waiting
            if waiting:
                self.buffer += self.serial.read(waiting)
            frame = self.take_frame()
            if frame is not None:
                if frame[0] >= 0x80:
                    self.pushes.append(frame)
                continue
            if not self.buffer:
                return
            waited = time.time() - incomplete_since
            if waited > CUT_FRAME_AFTER:
                self.buffer = self.buffer[1:]   # give up on this header
                self.cut_frames += 1
                incomplete_since = time.time()
                continue
            if waited > NUDGE_AFTER_STUMP and not nudged:
                self.nudge()
                nudged = True
            time.sleep(0.02)

    def read_response(self, timeout=None, expected=None):
        """Next frame that is not an unsolicited push (pushes are remembered).

        With 'expected' (a set of response codes) anything else is skipped as noise.
        """
        if timeout is None:
            timeout = self.default_timeout
        deadline = time.time() + timeout
        while time.time() < deadline:
            frame = self.read_frame(deadline - time.time())
            if frame is None:
                return None
            if frame[0] >= 0x80:
                self.pushes.append(frame)
                continue
            if expected is not None and frame[0] not in expected:
                continue
            return frame
        return None

    def request(self, payload, timeout=None, expected=None):
        self.settle_input()
        self.send(payload)
        return self.read_response(timeout, expected)

    def wait_for_push(self, code, timeout):
        deadline = time.time() + timeout
        while time.time() < deadline:
            for index, push in enumerate(self.pushes):
                if push[0] == code:
                    del self.pushes[index]
                    return True
            frame = self.read_frame(min(0.2, max(0.0, deadline - time.time())))
            if frame is not None and frame[0] >= 0x80:
                self.pushes.append(frame)
        return False

    def next_message(self):
        """One queued message as a dict, or None when the queue is empty."""
        frame = self.request([CMD_SYNC_NEXT_MESSAGE], expected=MESSAGE_RESPONSES)
        if frame is None:
            raise RuntimeError("no answer to CMD_SYNC_NEXT_MESSAGE")
        if frame[0] == RESP_NO_MORE_MESSAGES:
            return None
        if frame[0] == RESP_CHANNEL_MSG_RECV_V3:
            (timestamp,) = struct.unpack_from("<I", frame, 7)
            return {
                "kind": "channel",
                "channel_idx": frame[4],
                "path_len": frame[5],
                "txt_type": frame[6],
                "timestamp": timestamp,
                "text": frame[11:].decode("utf-8", errors="replace"),
            }
        if frame[0] == RESP_CHANNEL_MSG_RECV:
            (timestamp,) = struct.unpack_from("<I", frame, 4)
            return {
                "kind": "channel",
                "channel_idx": frame[1],
                "path_len": frame[2],
                "txt_type": frame[3],
                "timestamp": timestamp,
                "text": frame[8:].decode("utf-8", errors="replace"),
            }
        return {"kind": "other", "code": frame[0], "raw": frame.hex()}

    def reset_device(self, boot_wait=6.0):
        """Restarts the module with the companion protocol's own reboot command (what the
        app's "reboot" button sends). Pulsing the USB reset line does not restart this board.
        """
        self.send(bytes([CMD_REBOOT]) + b"reboot")
        time.sleep(boot_wait)
        self.flush_stale_input()
        self.pushes.clear()

    def introduce(self):
        """What the app does on connect. Returns the number of channel slots."""
        info = self.request([CMD_DEVICE_QUERY, APP_PROTOCOL_VERSION], expected={RESP_DEVICE_INFO})
        if info is None or info[0] != RESP_DEVICE_INFO:
            raise RuntimeError("device does not answer the protocol query")
        self.request([CMD_APP_START] + [0] * 7 + list(b"cmdtest"), expected={RESP_SELF_INFO})
        self.request([CMD_SET_DEVICE_TIME] + list(struct.pack("<I", int(time.time()))), expected={RESP_OK, RESP_ERR})
        return info[3]

    def drain_messages(self):
        messages = []
        while True:
            message = self.next_message()
            if message is None:
                return messages
            messages.append(message)

    def verify_channel(self, channel_idx, name):
        """True only when the module itself confirms that this slot holds the named channel."""
        frame = self.request([CMD_GET_CHANNEL, channel_idx], expected={RESP_CHANNEL_INFO, RESP_ERR})
        if frame is None or frame[0] != RESP_CHANNEL_INFO or frame[1] != channel_idx:
            return False
        return frame[2:34].split(b"\0")[0].decode("utf-8", errors="replace") == name

    def send_channel_text(self, channel_idx, text):
        payload = bytes([CMD_SEND_CHANNEL_TXT_MSG, 0, channel_idx])
        payload += struct.pack("<I", int(time.time())) + text.encode("utf-8")
        return self.request(payload, expected={RESP_OK, RESP_ERR})


class Checks:
    def __init__(self):
        self.results = []

    def check(self, name, passed, detail=""):
        self.results.append((name, bool(passed), detail))
        print(("PASS  " if passed else "FAIL  ") + name + (f"  [{detail}]" if detail else ""))

    def failed(self):
        return [name for name, passed, _ in self.results if not passed]


def read_channels(device, max_channels):
    channels = {}
    for idx in range(max_channels):
        frame = device.request([CMD_GET_CHANNEL, idx], expected={RESP_CHANNEL_INFO, RESP_ERR})
        if frame is None or frame[0] != RESP_CHANNEL_INFO:
            continue
        if frame[1] != idx:
            # An answer for another slot means requests and answers are out of step. Never
            # guess: a wrong slot number would send test commands out over the radio.
            raise RuntimeError(f"channel list out of step: asked for slot {idx}, got {frame[1]}")
        name = frame[2:34].split(b"\0")[0].decode("utf-8", errors="replace")
        secret = frame[34:50]
        if name or any(secret):
            channels[idx] = (name, secret)
    return channels


def run_command(device, channel_idx, text, expected_messages=1, timeout=4.0):
    """Sends one command and returns the list of answer texts."""
    response = device.send_channel_text(channel_idx, text)
    accepted = response is not None and response[0] == RESP_OK
    answers = []
    deadline = time.time() + timeout
    while accepted and len(answers) < expected_messages and time.time() < deadline:
        device.wait_for_push(PUSH_MSG_WAITING, 0.3)
        answers.extend(device.drain_messages())
    return accepted, answers


def sent_packets(status_text):
    match = re.search(r"tx (\d+),", status_text)
    return int(match.group(1)) if match else None


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "COM3"
    report_path = sys.argv[2] if len(sys.argv) > 2 else None
    checks = Checks()
    device = Companion(port)
    report = {"foreign_messages": []}

    try:
        time.sleep(0.5)
        device.serial.reset_input_buffer()

        info = device.request([CMD_DEVICE_QUERY, APP_PROTOCOL_VERSION])
        checks.check("device answers the protocol query", info is not None and info[0] == RESP_DEVICE_INFO)
        if info is None:
            return 1
        max_channels = info[3]
        print("      firmware code", info[1], "max channels", max_channels,
              [part.decode(errors="replace") for part in info[8:].split(b"\0") if part])

        self_info = device.request([CMD_APP_START] + [0] * 7 + list(b"cmdtest"))
        checks.check("app start accepted", self_info is not None and self_info[0] == RESP_SELF_INFO)

        device.request([CMD_SET_DEVICE_TIME] + list(struct.pack("<I", int(time.time()))))

        # messages that were already waiting belong to the user, keep them in the report
        report["foreign_messages"].extend(device.drain_messages())

        channels = read_channels(device, max_channels)
        print("      channels:", {idx: name for idx, (name, _) in channels.items()})
        matching = [idx for idx, (name, _) in channels.items() if name == CHANNEL_NAME]
        checks.check("exactly one command channel exists", len(matching) == 1, f"slots {matching}")
        if len(matching) != 1:
            return 1
        channel_idx = matching[0]
        secret = channels[channel_idx][1]
        checks.check("command channel has a non-zero key", any(secret))
        checks.check("Public channel is still in slot 0", channels.get(0, ("", b""))[0] == "Public")
        report["channel_idx"] = channel_idx
        report["channel_key_fingerprint"] = sum(secret) * 65537 % 1000003   # for the reboot check only

        def is_reply(message):
            return message.get("kind") == "channel" and message.get("channel_idx") == channel_idx

        def texts(messages):
            for message in messages:
                if not is_reply(message):
                    report["foreign_messages"].append(message)
            return [message["text"] for message in messages if is_reply(message)]

        # ping
        accepted, answers = run_command(device, channel_idx, "ping")
        checks.check("ping is accepted", accepted)
        checks.check("ping answers 'node: pong'", texts(answers) == [SENDER_PREFIX + "pong"], str(texts(answers)))
        if answers and is_reply(answers[0]):
            reply = answers[0]
            checks.check("answer is marked as not received over radio", reply["path_len"] == 0xFF)
            checks.check("answer is plain text", reply["txt_type"] == 0)
            checks.check("answer timestamp is current", abs(reply["timestamp"] - time.time()) < 10,
                         f"off by {reply['timestamp'] - time.time():.0f} s")

        # status
        accepted, answers = run_command(device, channel_idx, "Status", expected_messages=2)
        status_texts = texts(answers)
        status_before = "\n".join(text[len(SENDER_PREFIX):] for text in status_texts)
        print("      status:\n        " + status_before.replace("\n", "\n        "))
        checks.check("status answers in two messages", len(status_texts) == 2, f"{len(status_texts)} messages")
        checks.check("every message fits the 160 byte limit",
                     all(len(text.encode()) <= 160 for text in status_texts),
                     str([len(text.encode()) for text in status_texts]))
        checks.check("status shows battery, radio and counters",
                     all(word in status_before for word in ["bat ", "noise ", "rx ", "contacts ", "heap free"]))
        battery = re.search(r"bat ([\d.]+) V", status_before)
        checks.check("battery voltage is plausible",
                     battery is not None and 2.5 <= float(battery.group(1)) <= 5.5,
                     battery.group(1) + " V" if battery else "missing")

        # help, with a prefix and odd case
        accepted, answers = run_command(device, channel_idx, " /HELP ")
        help_text = "\n".join(texts(answers))
        checks.check("help lists all commands",
                     all(word in help_text for word in ["help - ", "ping - ", "status - ", "testalert "]),
                     help_text.replace("\n", " | "))

        # unknown command
        accepted, answers = run_command(device, channel_idx, "frobnicate 1 2")
        checks.check("unknown command is reported",
                     texts(answers) == [SENDER_PREFIX + "Unknown command 'frobnicate'. Send 'help'."],
                     str(texts(answers)))

        # bad argument
        accepted, answers = run_command(device, channel_idx, "testalert soon")
        checks.check("bad testalert argument shows usage",
                     len(answers) == 1 and "Usage: testalert" in texts(answers)[0], str(texts(answers)))

        # burst of commands without waiting for the answers
        for _ in range(6):
            device.send(bytes([CMD_SEND_CHANNEL_TXT_MSG, 0, channel_idx]) + struct.pack("<I", int(time.time())) + b"ping")
        accepted_count = 0
        for _ in range(6):
            response = device.read_response(2.0)
            if response is not None and response[0] == RESP_OK:
                accepted_count += 1
        checks.check("six commands in a burst are all accepted", accepted_count == 6, f"{accepted_count} accepted")
        burst = []
        deadline = time.time() + 4
        while len(burst) < 6 and time.time() < deadline:
            burst.extend(texts(device.drain_messages()))
            time.sleep(0.2)
        checks.check("six commands in a burst give six answers",
                     burst.count(SENDER_PREFIX + "pong") == 6, f"{burst.count(SENDER_PREFIX + 'pong')} pongs")
        device.pushes.clear()

        # alert raised by the firmware on its own
        accepted, answers = run_command(device, channel_idx, "testalert 3")
        checks.check("testalert confirms the delay", texts(answers) == [SENDER_PREFIX + "Test alert in 3 s"],
                     str(texts(answers)))
        started = time.time()
        device.pushes.clear()
        pushed = device.wait_for_push(PUSH_MSG_WAITING, 6.0)
        waited = time.time() - started
        alert = texts(device.drain_messages())
        checks.check("alert arrives unprompted with a push", pushed, f"after {waited:.1f} s")
        checks.check("alert comes after the requested delay", 2.0 <= waited <= 4.5, f"{waited:.1f} s")
        checks.check("alert text is correct",
                     alert == [SENDER_PREFIX + "ALERT: test (requested 3 s ago)"], str(alert))

        # a channel index that does not exist must take the normal path and fail there
        response = device.send_channel_text(200, "ping")
        checks.check("other channels are not intercepted",
                     response is not None and response[0] == RESP_ERR, response.hex() if response else "none")
        time.sleep(0.5)
        checks.check("no answer appears for other channels", texts(device.drain_messages()) == [])

        # nothing may have been transmitted by the commands
        accepted, answers = run_command(device, channel_idx, "status", expected_messages=2)
        status_after = "\n".join(text[len(SENDER_PREFIX):] for text in texts(answers))
        before, after = sent_packets(status_before), sent_packets(status_after)
        checks.check("commands were not transmitted over LoRa", before is not None and before == after,
                     f"tx counter {before} -> {after}")
        report["status"] = status_after
    finally:
        device.close()

    report["failed"] = checks.failed()
    report["checks"] = len(checks.results)
    if report_path:
        with open(report_path, "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=1)
    print(f"\n{len(checks.results) - len(checks.failed())} of {len(checks.results)} checks passed")
    print("messages that were not from the command channel:", len(report["foreign_messages"]))
    return 1 if checks.failed() else 0


if __name__ == "__main__":
    sys.exit(main())
