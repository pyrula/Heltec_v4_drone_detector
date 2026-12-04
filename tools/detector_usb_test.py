"""Hardware test of detector stage A (scan engine) over the USB companion interface.

Needs the firmware built from env heltec_v4_companion_radio_usb_det:
    %USERPROFILE%\\.platformio\\penv\\Scripts\\python.exe detector_usb_test.py COM3 [soak_seconds]

The test only listens: detection never transmits, and the commands are local.
It resets the module twice (autostart check) and leaves detection off, autostart off.
"""

import json
import re
import sys
import time

from cmd_channel_usb_test import (
    CHANNEL_NAME,
    PUSH_MSG_WAITING,
    SENDER_PREFIX,
    Checks,
    Companion,
    read_channels,
    run_command,
)


class Session:
    """The command channel of one connected module."""

    def __init__(self, device):
        self.device = device
        self.foreign = []
        self.channel_idx = None

    def connect(self):
        max_channels = self.device.introduce()
        channels = read_channels(self.device, max_channels)
        matching = [idx for idx, (name, _) in channels.items() if name == CHANNEL_NAME]
        if len(matching) != 1:
            raise RuntimeError(f"expected one {CHANNEL_NAME} channel, found {matching}")
        if not self.device.verify_channel(matching[0], CHANNEL_NAME):
            raise RuntimeError("could not confirm the command channel slot")
        self.channel_idx = matching[0]

    def texts(self, messages):
        result = []
        for message in messages:
            if message.get("kind") == "channel" and message.get("channel_idx") == self.channel_idx:
                text = message["text"]
                result.append(text[len(SENDER_PREFIX):] if text.startswith(SENDER_PREFIX) else text)
            else:
                self.foreign.append(message)
        return result

    def command(self, text, expected_messages=1, timeout=4.0):
        started = time.time()
        _, answers = run_command(self.device, self.channel_idx, text, expected_messages, timeout)
        return "\n".join(self.texts(answers)), time.time() - started

    def waiting_messages(self):
        return self.texts(self.device.drain_messages())


def number(pattern, text):
    match = re.search(pattern, text)
    return int(match.group(1)) if match else None


def scan_numbers(status):
    return {
        "wifi_frames": number(r"wifi: (\d+) frames", status),
        "beacons": number(r"(\d+) beacons", status),
        "wifi_rate": number(r"beacons, (\d+)/s", status),
        "ble_adverts": number(r"ble: (\d+) adverts", status),
        "ble_rate": number(r"adverts, (\d+)/s", status),
    }


def heap_free_k(session):
    status, _ = session.command("status", expected_messages=2)
    return number(r"heap free (\d+) k", status), number(r"rx (\d+) \(", status), status


def main():
    port = sys.argv[1] if len(sys.argv) > 1 else "COM3"
    soak_seconds = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    report_path = sys.argv[3] if len(sys.argv) > 3 else None
    checks = Checks()
    report = {}
    device = Companion(port)
    session = Session(device)

    try:
        time.sleep(0.5)
        device.serial.reset_input_buffer()
        session.connect()
        session.foreign.extend(device.drain_messages())

        # make the starting point known, whatever an earlier run left behind
        session.command("det off")
        session.command("det wifi on")
        session.command("det ble on")
        session.command("det autostart off")

        heap_idle, rx_start, _ = heap_free_k(session)
        status, _ = session.command("det")
        checks.check("detection is off with default settings",
                     status == "detect OFF, autostart off\nradios: wifi on, ble on", status.replace("\n", " | "))

        help_text, _ = session.command("help", expected_messages=2)
        checks.check("help lists the det commands (S-07)",
                     "det - detection state" in help_text and "det autostart on|off" in help_text)

        # --- start
        answer, _ = session.command("det on")
        checks.check("det on starts WiFi and Bluetooth listening (S-01)",
                     answer == "Detect ON: wifi scanning, ble scanning", answer)

        time.sleep(20)
        status, _ = session.command("det")
        first = scan_numbers(status)
        print("      " + status.replace("\n", "\n      "))
        checks.check("status shows state, running time and counters (S-04)",
                     status.startswith("detect ON, autostart off, running ") and None not in first.values(), "")
        checks.check("WiFi frames are received (W-01)", (first["wifi_frames"] or 0) > 0,
                     f"{first['wifi_frames']} frames, {first['beacons']} beacons, {first['wifi_rate']}/s")
        checks.check("Bluetooth advertisements are received (W-03)", (first["ble_adverts"] or 0) > 0,
                     f"{first['ble_adverts']} adverts, {first['ble_rate']}/s")

        channels_text, _ = session.command("det ch")
        per_channel = {int(ch): count for ch, count in re.findall(r" (\d+):(\d+[kM]?)", channels_text)}
        active_channels = [ch for ch, count in per_channel.items() if count != "0"]
        print("      " + channels_text)
        checks.check("all 13 channels are reported", sorted(per_channel) == list(range(1, 14)))
        checks.check("frames arrive on several channels, so hopping works (W-01)", len(active_channels) >= 3,
                     f"channels with traffic: {active_channels}")

        heap_scan, _, status_text = heap_free_k(session)
        min_heap = number(r"min (\d+) k", status_text)
        checks.check("free memory stays above 40 kB while scanning (N-03)",
                     heap_scan is not None and min_heap is not None and min_heap > 40,
                     f"idle {heap_idle} k, scanning {heap_scan} k, lowest {min_heap} k")

        # --- responsiveness while scanning
        latencies = []
        for _ in range(10):
            answer, seconds = session.command("ping")
            if answer == "pong":
                latencies.append(seconds)
        checks.check("commands answer promptly while scanning (W-05, over USB)",
                     len(latencies) == 10 and max(latencies) < 2.0,
                     f"{len(latencies)}/10 answered, slowest {max(latencies) if latencies else 0:.2f} s")

        # --- soak: both radios must keep delivering
        samples = [first]
        stalled = []
        soak_started = time.time()
        while time.time() - soak_started < soak_seconds:
            time.sleep(10)
            status, _ = session.command("det")
            sample = scan_numbers(status)
            previous = samples[-1]
            if None in sample.values():
                stalled.append(f"unreadable status at {time.time() - soak_started:.0f} s: {status!r}")
            else:
                if sample["wifi_frames"] <= previous["wifi_frames"]:
                    stalled.append(f"wifi stalled at {time.time() - soak_started:.0f} s")
                if sample["ble_adverts"] <= previous["ble_adverts"]:
                    stalled.append(f"ble stalled at {time.time() - soak_started:.0f} s")
                samples.append(sample)
        wifi_rates = [sample["wifi_rate"] for sample in samples[1:]]
        ble_rates = [sample["ble_rate"] for sample in samples[1:]]
        checks.check(f"both radios keep receiving for {soak_seconds} s", not stalled and len(samples) > 1,
                     "; ".join(stalled) or f"wifi {min(wifi_rates)}-{max(wifi_rates)}/s, ble {min(ble_rates)}-{max(ble_rates)}/s")
        report["soak"] = {"seconds": soak_seconds, "wifi_rates": wifi_rates, "ble_rates": ble_rates}

        _, rx_end, _ = heap_free_k(session)
        report["lora_rx"] = {"before": rx_start, "after": rx_end}
        print(f"      LoRa packets received during the test: {rx_start} -> {rx_end}")

        # --- one radio off and on again (S-06)
        answer, _ = session.command("det wifi off")
        checks.check("det wifi off stops WiFi only", answer == "wifi off. Now: wifi off, ble scanning", answer)
        time.sleep(6)
        status, _ = session.command("det")
        checks.check("status shows WiFi off and Bluetooth still counting",
                     "wifi: off" in status and "ble: " in status and "adverts" in status, status.replace("\n", " | "))
        answer, _ = session.command("det ble off")
        checks.check("the last radio cannot be switched off", answer.startswith("At least one of wifi/ble"), answer)
        answer, _ = session.command("det wifi on")
        checks.check("det wifi on resumes WiFi", answer == "wifi on. Now: wifi scanning, ble scanning", answer)
        before = scan_numbers(session.command("det")[0])["wifi_frames"]
        time.sleep(6)
        after = scan_numbers(session.command("det")[0])["wifi_frames"]
        checks.check("WiFi frames arrive again after the restart", after is not None and before is not None and after > before,
                     f"{before} -> {after}")

        # --- stop
        answer, _ = session.command("det off")
        checks.check("det off stops detection (S-01)", answer == "Detect OFF", answer)
        time.sleep(2)
        heap_off, _, _ = heap_free_k(session)
        checks.check("memory is released when detection stops (N-04)",
                     heap_off is not None and heap_scan is not None and heap_off > heap_scan,
                     f"scanning {heap_scan} k -> off {heap_off} k")
        report["heap_k"] = {"idle_before": heap_idle, "scanning": heap_scan, "lowest": min_heap, "off_after": heap_off}

        # --- after a reboot: off by default (S-02), on with autostart (S-03)
        answer, _ = session.command("det on")
        device.reset_device()
        session.connect()
        time.sleep(11)
        unsolicited = session.waiting_messages()
        status, _ = session.command("det")
        checks.check("after a reboot detection is off, even if it was on before (S-02)",
                     status.startswith("detect OFF, autostart off") and not unsolicited,
                     status.replace("\n", " | ") + f" unsolicited: {unsolicited}")

        answer, _ = session.command("det autostart on")
        checks.check("det autostart on is accepted and saved (S-03)", answer == "Autostart on", answer)
        device.reset_device()
        session.connect()
        device.pushes.clear()
        pushed = device.wait_for_push(PUSH_MSG_WAITING, 14.0)
        unsolicited = session.waiting_messages()
        checks.check("with autostart, detection starts by itself after a reboot and says so (S-03)",
                     pushed and unsolicited == ["Detect started after reboot: wifi scanning, ble scanning"],
                     str(unsolicited))
        time.sleep(8)
        status, _ = session.command("det")
        after_boot = scan_numbers(status)
        checks.check("autostarted detection is really receiving",
                     status.startswith("detect ON, autostart on") and (after_boot["wifi_frames"] or 0) > 0
                     and (after_boot["ble_adverts"] or 0) > 0, status.replace("\n", " | "))

        # --- leave the module in its default state
        session.command("det autostart off")
        session.command("det off")
        device.reset_device()
        session.connect()
        time.sleep(11)
        status, _ = session.command("det")
        checks.check("module is left with detection off and autostart off",
                     status == "detect OFF, autostart off\nradios: wifi on, ble on" and not session.waiting_messages(),
                     status.replace("\n", " | "))
    finally:
        device.close()

    report["failed"] = checks.failed()
    report["checks"] = len(checks.results)
    report["foreign_messages"] = session.foreign
    if report_path:
        with open(report_path, "w", encoding="utf-8") as handle:
            json.dump(report, handle, indent=1)
    print(f"\n{len(checks.results) - len(checks.failed())} of {len(checks.results)} checks passed")
    print("messages that were not from the command channel:", len(session.foreign))
    return 1 if checks.failed() else 0


if __name__ == "__main__":
    sys.exit(main())
