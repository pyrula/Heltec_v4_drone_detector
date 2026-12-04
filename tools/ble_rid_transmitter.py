"""Test transmitter: broadcasts Remote ID of a made-up drone over Bluetooth 4 from this PC.

For checking the detector without a real drone (requirement T-02). The identifier starts
with "TEST" and the script stops by itself; run it only for the duration of a test.

    python ble_rid_transmitter.py --check                 compare the encoder with the reference vectors
    python ble_rid_transmitter.py --seconds 30            broadcast for 30 s
    python ble_rid_transmitter.py --lat 52.2297 --lon 21.0122 --seconds 60

Messages follow ASTM F3411 (Open Drone ID): Basic ID, Location, System and Operator ID,
one per advertisement, cycled. The drone flies a 150 m circle around the given point.
"""

import argparse
import math
import re
import struct
import sys
import time
from pathlib import Path

PROTOCOL_VERSION = 2
MESSAGE_SIZE = 25

BASIC_ID, LOCATION, SYSTEM, OPERATOR_ID = 0x0, 0x1, 0x4, 0x5


def header(message_type):
    return bytes([(message_type << 4) | PROTOCOL_VERSION])


def encode_altitude(meters):
    return 0 if meters is None else int(round((meters + 1000.0) / 0.5))


def encode_basic_id(identifier, id_type=1, ua_type=2):
    """id_type 1 = serial number, ua_type 2 = helicopter or multirotor."""
    body = bytes([(id_type << 4) | ua_type]) + identifier.encode("ascii")[:20].ljust(20, b"\0") + bytes(3)
    return header(BASIC_ID) + body


def encode_location(lat, lon, alt_baro=None, alt_geo=None, height=None, height_above_ground=True,
                    speed=0.0, vertical_speed=0.0, direction=0.0, status=2, timestamp=None,
                    accuracies=(0, 0, 0, 0, 0)):
    """status 2 = airborne. Speeds in m/s, direction in degrees, timestamp in seconds after the hour."""
    direction = int(round(direction)) % 360
    east = direction >= 180
    direction_byte = direction - 180 if east else direction

    if speed <= 255 * 0.25:
        speed_byte, coarse = int(round(speed / 0.25)), False
    else:
        speed_byte, coarse = int(round((speed - 255 * 0.25) / 0.75)), True

    flags = (status << 4) | (int(height_above_ground) << 2) | (int(east) << 1) | int(coarse)
    horizontal, vertical, baro, speed_accuracy, time_accuracy = accuracies
    timestamp_field = 0xFFFF if timestamp is None else int(round(timestamp * 10))
    return header(LOCATION) + struct.pack(
        "<BBBbiiHHHBBHBB",
        flags, direction_byte, speed_byte, int(round(vertical_speed / 0.5)),
        int(round(lat * 1e7)), int(round(lon * 1e7)),
        encode_altitude(alt_baro), encode_altitude(alt_geo), encode_altitude(height),
        (vertical << 4) | horizontal, (baro << 4) | speed_accuracy,
        timestamp_field, time_accuracy, 0,
    )


def encode_system(operator_lat, operator_lon, operator_alt_geo=None, location_type=0, classification=1,
                  category_eu=1, class_eu=2, timestamp=0, area_count=1, area_radius=0):
    """location_type 0 = take-off point. classification 1 = EU, category 1 = open, class 2 = C1."""
    return header(SYSTEM) + struct.pack(
        "<BiiHBHHBHIB",
        (classification << 2) | location_type,
        int(round(operator_lat * 1e7)), int(round(operator_lon * 1e7)),
        area_count, area_radius // 10, encode_altitude(None), encode_altitude(None),
        (category_eu << 4) | class_eu,
        encode_altitude(operator_alt_geo), timestamp, 0,
    )


def encode_operator_id(identifier, id_type=0):
    return header(OPERATOR_ID) + bytes([id_type]) + identifier.encode("ascii")[:20].ljust(20, b"\0") + bytes(3)


def service_data(message, counter):
    """Payload of the Bluetooth "service data" element: UUID 0xFFFA, application code, counter, message."""
    assert len(message) == MESSAGE_SIZE
    return struct.pack("<H", 0xFFFA) + bytes([0x0D, counter & 0xFF]) + message


def check_against_reference():
    """Encodes the values of the reference test scenario and compares byte for byte."""
    vectors = Path(__file__).resolve().parent.parent / "firmware/test/test_remote_id/rid_test_vectors.h"
    text = vectors.read_text(encoding="utf-8")

    def reference(name):
        block = re.search(r"static const uint8_t " + name + r"\[\] = \{([^}]*)\}", text).group(1)
        return bytes(int(value, 16) for value in re.findall(r"0x([0-9A-F]{2})", block))

    ours = {
        "S1_BASIC_SERIAL": encode_basic_id("TEST1234567890ABCDEF"),
        "S1_LOCATION": encode_location(52.2296756, 21.0122287, alt_baro=185.5, alt_geo=210.0, height=84.5,
                                       speed=12.5, vertical_speed=-1.5, direction=215, status=2,
                                       timestamp=1234.5, accuracies=(10, 4, 4, 3, 1)),
        "S1_SYSTEM": encode_system(52.2310000, 21.0050000, operator_alt_geo=120.0, timestamp=250000000),
        "S1_OPERATOR_ID": encode_operator_id("POL1234567890ABC"),
        "S2_LOCATION": encode_location(-33.9248685, -70.6482700, alt_geo=2850.5, height_above_ground=False,
                                       speed=100.0, vertical_speed=5.0, direction=45, status=1),
    }
    all_equal = True
    for name, message in ours.items():
        expected = reference(name)
        equal = message == expected
        all_equal = all_equal and equal
        print(("same   " if equal else "DIFFERS") + f" {name}")
        if not equal:
            print("   ours     ", message.hex(" "))
            print("   reference", expected.hex(" "))
    advert = bytes([0x1E, 0x16]) + service_data(ours["S1_LOCATION"], 22)
    equal = advert == reference("S1_BLE_LOCATION")
    print(("same   " if equal else "DIFFERS") + " S1_BLE_LOCATION (whole advertisement)")
    return all_equal and equal


def broadcast(args):
    from winrt.windows.devices.bluetooth.advertisement import (
        BluetoothLEAdvertisementDataSection,
        BluetoothLEAdvertisementPublisher,
        BluetoothLEAdvertisementPublisherStatus,
    )
    from winrt.windows.storage.streams import DataWriter

    def publish(payload, seconds):
        writer = DataWriter()
        writer.write_bytes(payload)
        publisher = BluetoothLEAdvertisementPublisher()
        publisher.advertisement.data_sections.append(BluetoothLEAdvertisementDataSection(0x16, writer.detach_buffer()))
        publisher.start()
        time.sleep(seconds)
        status = BluetoothLEAdvertisementPublisherStatus(publisher.status)
        publisher.stop()
        return status.name

    radius_m = 150.0
    speed_mps = 8.0
    started = time.time()
    counter = 0
    statuses = set()
    print(f"broadcasting {args.id} for {args.seconds:.0f} s around {args.lat:.5f},{args.lon:.5f}", flush=True)

    while time.time() - started < args.seconds:
        elapsed = time.time() - started
        angle = elapsed * speed_mps / radius_m                 # position on the circle, radians
        north = radius_m * math.cos(angle)
        east = radius_m * math.sin(angle)
        lat = args.lat + north / 111320.0
        lon = args.lon + east / (111320.0 * math.cos(math.radians(args.lat)))
        course = (math.degrees(angle) + 90.0) % 360.0          # tangent to the circle, clockwise

        now = time.gmtime()
        messages = [
            encode_basic_id(args.id),
            encode_location(lat, lon, alt_geo=args.alt + 60.0, height=60.0, speed=speed_mps, direction=course,
                            timestamp=now.tm_min * 60 + now.tm_sec),
            encode_system(args.lat, args.lon, operator_alt_geo=args.alt,
                          timestamp=int(time.time()) - 1546300800),   # seconds since 2019-01-01
            encode_operator_id("TEST-OPERATOR"),
        ]
        for message in messages:
            counter += 1
            statuses.add(publish(service_data(message, counter), args.dwell))
    print(f"done: {counter} messages sent, publisher status seen: {sorted(statuses)}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--check", action="store_true", help="compare the encoder with the reference vectors and exit")
    parser.add_argument("--seconds", type=float, default=30.0)
    parser.add_argument("--id", default="TEST-LAPTOP-0001")
    parser.add_argument("--lat", type=float, default=52.2297)
    parser.add_argument("--lon", type=float, default=21.0122)
    parser.add_argument("--alt", type=float, default=110.0, help="ground altitude in metres")
    parser.add_argument("--dwell", type=float, default=0.35, help="seconds each message stays on air")
    args = parser.parse_args()

    if args.check:
        sys.exit(0 if check_against_reference() else 1)
    if not args.id.startswith("TEST"):
        sys.exit("the identifier of the test transmitter must start with TEST")
    broadcast(args)


if __name__ == "__main__":
    main()
