"""Hardware test: restarts the module in the middle of a save of its contacts and checks that
no contact is lost.

Needs the firmware in the usb variant:
    %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe tools\\save_interrupt_test.py COM3 0.3 0.6 0.9

The numbers say where in the save the restart should fall, as fractions of the time a save
takes (measured first). Default: 0.15 0.35 0.55 0.75 0.95.

    ... save_interrupt_test.py COM3 cleanup     only removes the test contact (after a broken-off run)

How it works: a contact named TEST-SAVE with a made-up key is added, which makes the module
save its contact list 5 s later (MeshCore's own delay). Renaming that contact causes the
next save. Each time the module is reset over the USB lines at the chosen moment - a reset
the firmware cannot see coming, like a power cut. After every restart the number of contacts
must not be smaller than at the last completed save, and the module should say that a save
was cut short. (The number may grow: the module adds contacts it hears on the air.) At the
end the test contact is removed again.
"""

import os
import re
import struct
import subprocess
import sys
import time

from cmd_channel_usb_test import RESP_ERR, RESP_OK, Companion
from detector_usb_test import Session

CMD_ADD_UPDATE_CONTACT = 9
CMD_REMOVE_CONTACT = 15
SAVE_DELAY = 5.0            # MeshCore: a changed contact list is saved this long after the change
ALERT_WAIT = 13.0           # the module tells about a cut save 10 s after its start
TEST_KEY = bytes([0x7E]) + b"TEST-SAVE made-up contact key.."   # 32 bytes, nobody's key
ESPTOOL = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "scripts", "esptool_s3.py")


def contact_frame(name):
    frame = bytes([CMD_ADD_UPDATE_CONTACT]) + TEST_KEY
    frame += bytes([1, 0, 0xFF])                  # type: chat, flags, path: unknown
    frame += bytes(64)                            # path
    frame += name.encode("ascii").ljust(32, b"\0")
    frame += struct.pack("<I", int(time.time()))  # last advert
    frame += struct.pack("<ii", 0, 0)             # position: none
    frame += struct.pack("<I", int(time.time()))  # last change
    return frame


def reset_like_a_power_cut(port):
    """Into the ROM bootloader and back out: the application is cut off wherever it is."""
    started = time.time()
    result = subprocess.run(
        [sys.executable, ESPTOOL, "--chip", "esp32s3", "--port", port, "--before", "default_reset",
         "--after", "hard_reset", "read_mac"],
        capture_output=True, text=True, timeout=30)
    if result.returncode != 0:
        raise RuntimeError("esptool could not reset the module:\n" + result.stdout[-400:] + result.stderr[-400:])
    return time.time() - started


class Module:
    def __init__(self, port):
        self.port = port
        self.device = None
        self.session = None

    def open(self, attempts=3):
        for attempt in range(attempts):
            try:
                self.device = Companion(self.port)
                self.session = Session(self.device)
                self.session.connect()
                return
            except (RuntimeError, OSError) as error:
                if self.device is not None:
                    self.device.close()
                    self.device = None
                if attempt == attempts - 1:
                    raise RuntimeError(f"the module does not answer after the restart: {error}")
                time.sleep(2.0)

    def close(self):
        if self.device is not None:
            self.device.close()
            self.device = None

    def status(self):
        try:
            answer, _ = self.session.command("status", 2, timeout=12.0)
        except RuntimeError:
            # the module pauses for seconds while it saves its contacts: once more
            time.sleep(6.0)
            self.session.waiting_messages()
            answer, _ = self.session.command("status", 2, timeout=12.0)
        contacts = re.search(r"contacts (\d+)", answer)
        saves = re.search(r"saves: (.*)", answer)
        took = re.search(r"saves: contacts \d+ \(copy \w, ([\d.]+) s", answer)
        return {
            "text": answer,
            "contacts": int(contacts.group(1)) if contacts else None,
            "saves": saves.group(1) if saves else "?",
            "took": float(took.group(1)) if took else None,
        }

    def change_contact(self, name):
        answer = self.device.request(contact_frame(name), expected={RESP_OK, RESP_ERR})
        if answer is None or answer[0] != RESP_OK:
            raise RuntimeError(f"the module did not take the test contact: {answer}")
        return time.time()

    def remove_contact(self):
        answer = self.device.request(bytes([CMD_REMOVE_CONTACT]) + TEST_KEY, expected={RESP_OK, RESP_ERR})
        return answer is not None and answer[0] == RESP_OK


def cleanup(port):
    module = Module(port)
    module.open()
    module.session.waiting_messages()
    removed = module.remove_contact()
    time.sleep(SAVE_DELAY + 10.0)
    after = module.status()
    print(f"test contact {'removed' if removed else 'was not there'}: contacts {after['contacts']} | saves: {after['saves']}")
    module.close()
    return 0


def main():
    port = sys.argv[1]
    if sys.argv[2:] == ["cleanup"]:
        return cleanup(port)
    fractions = [float(value) for value in sys.argv[2:]] or [0.15, 0.35, 0.55, 0.75, 0.95]
    failures = 0

    module = Module(port)
    module.open()
    module.session.waiting_messages()
    before = module.status()
    print(f"before: contacts {before['contacts']} | saves: {before['saves']}")
    print("first line of status:", before["text"].splitlines()[0])

    # one undisturbed save: adds the test contact and tells how long a save takes
    module.change_contact("TEST-SAVE-00")
    time.sleep(SAVE_DELAY + 12.0)
    with_contact = module.status()
    expected = with_contact["contacts"]
    save_seconds = with_contact["took"]
    print(f"test contact added: contacts {expected} | saves: {with_contact['saves']}")
    if expected < before["contacts"] + 1 or not save_seconds:
        print("FAIL: the test contact was not added and saved as expected")
        module.remove_contact()
        module.close()
        return 1

    for number, fraction in enumerate(fractions, 1):
        changed_at = module.change_contact(f"TEST-SAVE-{number:02d}")
        module.close()
        reset_at = changed_at + SAVE_DELAY + fraction * save_seconds
        # esptool needs a moment from its start until it pulls the reset line
        time.sleep(max(0.0, reset_at - 0.45 - time.time()))
        reset_took = reset_like_a_power_cut(port)
        time.sleep(4.0)
        module.open()
        time.sleep(ALERT_WAIT)
        alerts = [text for text in module.session.waiting_messages() if "cut the last save short" in text]
        after = module.status()
        lost = after["contacts"] < expected
        failures += 1 if lost else 0
        print(f"{number}. restart at {fraction:.2f} of a save ({fraction * save_seconds:.1f} s into it): "
              f"contacts {after['contacts']} {'LOST SOME' if lost else 'all there'} | "
              f"cut save noticed: {'yes' if alerts else 'no'} | saves: {after['saves']} | reset took {reset_took:.1f} s")

        # an undisturbed save in between, so that the next restart hits the other copy
        module.change_contact(f"TEST-SAVE-{number:02d}b")
        time.sleep(SAVE_DELAY + save_seconds + 5.0)
        between = module.status()
        if between["contacts"] < expected:
            failures += 1
        expected = between["contacts"]
        save_seconds = between["took"] or save_seconds   # the first save also created the second file
        print(f"   then an undisturbed save: contacts {between['contacts']} | saves: {between['saves']}")

    # an undisturbed save again, then remove the test contact and check after an ordinary restart
    removed = module.remove_contact()
    time.sleep(SAVE_DELAY + save_seconds + 6.0)
    cleaned = module.status()
    print(f"test contact removed ({'ok' if removed else 'NOT REMOVED'}): contacts {cleaned['contacts']} | saves: {cleaned['saves']}")
    module.device.reset_device()
    module.session.connect()
    final = module.status()
    print(f"after an ordinary restart: contacts {final['contacts']} | saves: {final['saves']}")
    if final["contacts"] < before["contacts"]:
        print(f"FAIL: {before['contacts']} contacts before the test, {final['contacts']} after it")
        failures += 1
    module.close()

    print("RESULT:", "no contact lost" if failures == 0 else f"{failures} FAILURES")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
