"""Tries the 'lora' commands on a module with the USB firmware.

    python lora_switch_usb_test.py COM3

What it does: switches LoRa off, checks that the module goes on answering promptly, asks it to
send a text on the first other channel (which must be refused: the answer is an error and a
notice arrives on the command channel), and switches LoRa on again.

The text is only ever sent while the module has confirmed that LoRa is off, so nothing goes on
the air because of this test. What it cannot check is the radio itself: whether current falls
(a USB meter shows that) and whether messages get through again after 'lora on' (a second
node shows that).
"""

import sys
import time

from cmd_channel_usb_test import PUSH_MSG_WAITING, RESP_ERR, Checks, Companion, sent_packets
from detector_usb_test import Session

PROMPT_SECONDS = 0.8      # an answer slower than this means the main loop was held up
PROBES = 12
PROBE_GAP_SECONDS = 1.2   # the probes span the module's check of the sleeping radio (every 5 s)


def main():
    port = sys.argv[1]
    checks = Checks()
    device = Companion(port)
    try:
        session = Session(device)
        session.connect()
        session.waiting_messages()

        state, _ = session.command("lora")
        print("before:", state)
        if "LoRa OFF" in state:
            session.command("lora on")

        status_before, _ = session.command("status", 2)
        answer, _ = session.command("lora off")
        off = "LoRa OFF" in answer
        checks.check("lora off is confirmed", off, answer)
        if not off:
            print("LoRa is not off: nothing more is tried")
            return 1

        slowest = 0.0
        for _ in range(PROBES):
            answer, seconds = session.command("lora")
            slowest = max(slowest, seconds)
            if "LoRa OFF" not in answer:
                checks.check("the module stays off", False, answer)
                break
            time.sleep(PROBE_GAP_SECONDS)
        checks.check(f"answers stay prompt while off (slowest {slowest:.2f} s)", slowest < PROMPT_SECONDS)

        status_off, _ = session.command("status", 2)
        checks.check("status shows LoRa off", "LoRa OFF" in status_off, status_off)

        other_channel = next((idx for idx in range(8) if idx != session.channel_idx and device.verify_channel(idx, "Public")), None)
        if other_channel is None:
            checks.check("a channel to try a message on (Public) exists", False)
        else:
            still_off, _ = session.command("lora")
            if "LoRa OFF" in still_off:
                frame = device.send_channel_text(other_channel, "lora switch test: must not be sent")
                checks.check("the app's message is answered with an error",
                             frame is not None and frame[0] == RESP_ERR, "no answer" if frame is None else f"code {frame[0]}")
                device.wait_for_push(PUSH_MSG_WAITING, 3.0)
                notices = session.waiting_messages()
                checks.check("a notice arrives on the command channel",
                             any("LoRa is OFF: message NOT sent" in text for text in notices), str(notices))
                status_after, _ = session.command("status", 2)
                checks.check("nothing was transmitted",
                             sent_packets(status_after) == sent_packets(status_before),
                             f"{sent_packets(status_before)} -> {sent_packets(status_after)}")

        state, _ = session.command("lora")
        print("while off:", state.replace("\n", " | "))

        answer, _ = session.command("lora on")
        checks.check("lora on is confirmed", answer.startswith("LoRa ON"), answer)
        status_on, _ = session.command("status", 2)
        checks.check("status shows the radio again", "noise" in status_on and "LoRa OFF" not in status_on, status_on)
    finally:
        device.close()
    if device.nudges:
        print(f"(the USB port held data back {device.nudges} times; asked out each time)")
    return 1 if checks.failed() else 0


if __name__ == "__main__":
    sys.exit(main())
