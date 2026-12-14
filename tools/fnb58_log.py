"""Logs voltage and current of a FNIRSI FNB58 to a CSV file, about 100 samples a second.

Usage: fnb58_log.py OUTPUT.csv [HOURS]
Columns: unix time of the sample, volts, amps. Stops after HOURS (default 3), on Ctrl+C, or when a file
named OUTPUT.csv.stop appears.

The meter keeps sending for a moment after the last keep-alive. Whoever opened it must read those packets:
a meter whose packets nobody takes freezes (its buttons stop working) until it is restarted. So this
program always drains the meter before it lets go of it, and it is stopped with the stop file, not killed.
"""
import os
import sys
import time

import hid

VENDOR, PRODUCT = 0x2E3C, 0x5558
SAMPLE_PERIOD = 0.01
COMMAND_GAP = 0.1


def command(code, checksum):
    return bytes([0x00, 0xAA, code]) + bytes(61) + bytes([checksum])     # leading 0x00: HID report number


def open_meter():
    found = hid.enumerate(VENDOR, PRODUCT)
    if not found:
        return None
    device = hid.device()
    device.open_path(found[0]["path"])
    for code, checksum in ((0x81, 0x8E), (0x82, 0x96), (0x82, 0x96)):
        device.write(command(code, checksum))
        time.sleep(COMMAND_GAP)
    return device


def drain(device, quiet_seconds=1.5, limit_seconds=6.0):
    """Reads what the meter still sends after the last keep-alive, until it has been quiet for a while."""
    started = last_packet = time.time()
    taken = 0
    while time.time() - last_packet < quiet_seconds and time.time() - started < limit_seconds:
        try:
            packet = device.read(64, 200)
        except OSError:
            break
        if packet:
            taken += 1
            last_packet = time.time()
    return taken


def main():
    output = sys.argv[1]
    hours = float(sys.argv[2]) if len(sys.argv) > 2 else 3.0
    stop_file = output + ".stop"
    os.makedirs(os.path.dirname(os.path.abspath(output)), exist_ok=True)
    started = last_keepalive = last_flush = time.time()
    count = 0
    device = None
    with open(output, "a", encoding="ascii", newline="\n") as log:
        if log.tell() == 0:
            log.write("time,volts,amps\n")
        try:
            while time.time() - started < hours * 3600 and not os.path.exists(stop_file):
                if device is None:
                    try:
                        device = open_meter()
                    except OSError:
                        device = None
                    if device is None:
                        time.sleep(2)
                        continue
                    last_keepalive = time.time()
                    print(time.strftime("%H:%M:%S"), "meter connected", flush=True)
                try:
                    packet = device.read(64, 1000)
                    now = time.time()
                    if now - last_keepalive >= 1.0:
                        device.write(command(0x83, 0x9E))
                        last_keepalive = now
                except OSError:
                    print(time.strftime("%H:%M:%S"), "meter lost", flush=True)
                    device.close()
                    device = None
                    continue
                if packet and packet[1] == 0x04:
                    for index in range(4):
                        offset = 2 + 15 * index
                        volts = int.from_bytes(bytes(packet[offset:offset + 4]), "little") / 100000
                        amps = int.from_bytes(bytes(packet[offset + 4:offset + 8]), "little") / 100000
                        log.write(f"{now - (3 - index) * SAMPLE_PERIOD:.3f},{volts:.5f},{amps:.5f}\n")
                        count += 1
                if now - last_flush >= 1.0:
                    log.flush()
                    last_flush = now
        except KeyboardInterrupt:
            pass
        finally:
            if device is not None:
                drained = drain(device)
                device.close()
                print(time.strftime("%H:%M:%S"), f"meter released after draining {drained} packets", flush=True)
    if os.path.exists(stop_file):
        os.remove(stop_file)
    print(f"{count} samples in {time.time() - started:.0f} s -> {output}")


main()
