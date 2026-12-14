"""Packs the detector unit's program into the image the Heltec's firmware carries.

    python unit_image.py <build folder of firmware/unit_c5> <boot_app0.bin> <image to write>

A Heltec with this image built in writes the program into a unit that holds none or another
build of it (firmware/src/unit_link/UnitFlasher.h describes the format): the pieces a fresh
ESP32-C5 needs, each compressed, with the MD5 digest the chip's bootloader is asked to
confirm after writing.

The build of the program is told apart by the first 8 bytes of the SHA-256 of its ELF file,
which the build puts into the application itself: the unit reads them there and says them
when the Heltec calls.
"""

import hashlib
import struct
import sys
import zlib
from pathlib import Path

MAGIC = b"DUI1"
BUILD_ID_SIZE = 8
ELF_DIGEST_OFFSET = 0xB0   # in the application: its descriptor follows the two headers

# where the pieces go in the flash of an ESP32-C5
PIECES = [
    (0x2000, "bootloader.bin"),
    (0x8000, "partitions.bin"),
    (0xE000, None),            # boot_app0.bin: which application to start
    (0x10000, "firmware.bin"),
]


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    build_dir, boot_app0, out_path = Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3])

    pieces = []
    for address, name in PIECES:
        path = build_dir / name if name else boot_app0
        if not path.is_file():
            sys.exit(f"unit_image: {path} is missing (build the unit first: scripts\\unit_build.cmd)")
        pieces.append((address, path.name, path.read_bytes()))

    application = pieces[-1][2]
    build = application[ELF_DIGEST_OFFSET:ELF_DIGEST_OFFSET + BUILD_ID_SIZE]
    if len(build) != BUILD_ID_SIZE or build == bytes(BUILD_ID_SIZE):
        sys.exit("unit_image: the application carries no digest of its ELF file")

    table = b""
    packed_data = b""
    for address, name, data in pieces:
        packed = zlib.compress(data, 9)
        table += struct.pack("<III", address, len(data), len(packed)) + hashlib.md5(data).digest()
        packed_data += packed
        print(f"  {name:16s} at 0x{address:06X}: {len(data):9,d} bytes, {len(packed):9,d} compressed")

    image = MAGIC + bytes([len(pieces), 0, 0, 0]) + build + table + packed_data
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(image)
    print(f"Unit image: {out_path}  ({len(image):,d} bytes, build {build.hex()})")


if __name__ == "__main__":
    main()
