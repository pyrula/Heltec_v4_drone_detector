"""Reads what a HackRF says about itself over USB: board, firmware version, serial number.

Read-only: sends only the "read" vendor requests of the HackRF firmware. Needs the pyusb and
libusb-package modules (tools/.venv).

Usage: tools/.venv/Scripts/python.exe tools/hackrf/identify.py
"""

import sys

import libusb_package
import usb.core
import usb.util

HACKRF_IDS = [(0x1D50, 0x6089), (0x1D50, 0x604B), (0x1D50, 0xCC15)]
BOARD_NAMES = {
    0: "Jellybean",
    1: "Jawbreaker",
    2: "HackRF One (r1-r8)",
    3: "rad1o",
    4: "HackRF One (r9)",
    5: "HackRF Pro (Praline)",
}
REQUEST_BOARD_ID = 14
REQUEST_VERSION_STRING = 15
REQUEST_PART_ID_SERIAL = 18
REQUEST_BOARD_REV = 45
REQUEST_SUPPORTED_PLATFORM = 46
READ_FROM_DEVICE = usb.util.CTRL_IN | usb.util.CTRL_TYPE_VENDOR | usb.util.CTRL_RECIPIENT_DEVICE


def read(device, request, length):
    try:
        return bytes(device.ctrl_transfer(READ_FROM_DEVICE, request, 0, 0, length, timeout=1000))
    except usb.core.USBError as error:
        return error


def main():
    device = None
    for vendor, product in HACKRF_IDS:
        device = libusb_package.find(idVendor=vendor, idProduct=product)
        if device is not None:
            break
    if device is None:
        print("No HackRF found on USB")
        return 1

    print(f"USB id          {device.idVendor:04X}:{device.idProduct:04X}, device release {device.bcdDevice:04X}")
    for label, index in (("manufacturer", device.iManufacturer), ("product", device.iProduct),
                         ("serial", device.iSerialNumber)):
        try:
            print(f"{label:15} {usb.util.get_string(device, index) if index else '-'}")
        except (usb.core.USBError, ValueError) as error:
            print(f"{label:15} (not readable: {error})")

    board = read(device, REQUEST_BOARD_ID, 1)
    if isinstance(board, bytes) and board:
        print(f"board id        {board[0]} = {BOARD_NAMES.get(board[0], 'unknown')}")
    else:
        print(f"board id        (not readable: {board})")

    version = read(device, REQUEST_VERSION_STRING, 255)
    print(f"firmware        {version.decode('ascii', 'replace') if isinstance(version, bytes) else version}")

    revision = read(device, REQUEST_BOARD_REV, 1)
    print(f"board revision  {revision[0] if isinstance(revision, bytes) and revision else revision}")

    platform = read(device, REQUEST_SUPPORTED_PLATFORM, 4)
    print(f"platform bits   {platform.hex() if isinstance(platform, bytes) else platform}")

    part = read(device, REQUEST_PART_ID_SERIAL, 24)
    if isinstance(part, bytes) and len(part) == 24:
        words = [int.from_bytes(part[i:i + 4], "little") for i in range(0, 24, 4)]
        print(f"chip part id    {words[0]:08x} {words[1]:08x}")
    else:
        print(f"chip part id    (not readable: {part})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
