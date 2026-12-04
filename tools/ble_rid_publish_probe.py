"""Checks whether this PC can broadcast a Bluetooth 4 Remote ID test advertisement.

Remote ID over Bluetooth 4 is a "service data" section (type 0x16) for UUID 0xFFFA.
Windows restricts what an application may advertise, so this only finds out whether
the system accepts such a section. It advertises for 3 seconds with a test identifier.
"""

import struct
import time

from winrt.windows.devices.bluetooth.advertisement import (
    BluetoothLEAdvertisementDataSection,
    BluetoothLEAdvertisementPublisher,
    BluetoothLEAdvertisementPublisherStatus,
)
from winrt.windows.storage.streams import DataWriter

SERVICE_DATA = 0x16


def basic_id_message(serial):
    """ASTM F3411 Basic ID message: 25 bytes."""
    header = (0x0 << 4) | 0x2            # message type 0 (Basic ID), protocol version 2
    id_and_ua_type = (1 << 4) | 2        # ID type 1 (serial number), UA type 2 (multirotor)
    return bytes([header, id_and_ua_type]) + serial.encode().ljust(20, b"\0") + bytes(3)


def try_publish(payload, label):
    writer = DataWriter()
    writer.write_bytes(payload)
    publisher = BluetoothLEAdvertisementPublisher()
    try:
        section = BluetoothLEAdvertisementDataSection(SERVICE_DATA, writer.detach_buffer())
        publisher.advertisement.data_sections.append(section)
        publisher.start()
    except Exception as error:   # the system refuses the section
        print(f"{label}: refused - {error}")
        return
    time.sleep(3)
    status = BluetoothLEAdvertisementPublisherStatus(publisher.status)
    print(f"{label}: payload {len(payload)} bytes, publisher status {status.name}")
    publisher.stop()


message = basic_id_message("TEST-NOT-A-DRONE")
counter = 1
full = struct.pack("<H", 0xFFFA) + bytes([0x0D, counter]) + message
try_publish(full, "full Remote ID service data")
try_publish(full[:10], "short service data (control)")
