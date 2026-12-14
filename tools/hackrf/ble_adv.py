"""Bluetooth LE advertising packets as radio samples for a HackRF.

Builds the Remote ID advertisements of the made-up test drone (the same frames the firmware's
'det selftest' uses, read from firmware/src/detector/RemoteIdSamples.h), wraps each into a
legacy advertising packet (ADV_NONCONN_IND) and modulates it as the radio would send it: GFSK,
1 Mbit/s, modulation index 0.5, BT 0.5. The result is a file of 8-bit I/Q samples (signed,
I and Q in turn, 8 Msps): the format of the HackRF, which a program that drives one can
transmit. tools/README.md tells how it was done with Universal Radio Hacker.

The signal sits 2 MHz above the centre the HackRF is tuned to, so that the carrier leakage of
the HackRF does not fall into the channel: tune the HackRF to (channel frequency - 2 MHz).

  python ble_adv.py check                      builds a packet, demodulates it again, compares
  python ble_adv.py make --out FILE [options]  writes the sample file
  python ble_adv.py mayhem --out FILE          writes the advertisements, CUT SHORT by a byte, as a
                                               list for the "BLE TX" app of the PortaPack Mayhem
                                               firmware (folder BLETX of its SD card)

Mayhem's BLE TX app (2.4.0) takes at most 30 bytes of advertisement data and 32 lines; a Remote ID
advertisement has 31. So the list for it holds frames that lack their last byte: a detector must
receive them, count them as damaged and raise no alert.

Needs numpy.
"""

import argparse
import re
import sys
from pathlib import Path

import numpy as np

SAMPLE_RATE = 8_000_000
SAMPLES_PER_BIT = 8
OFFSET_HZ = 2_000_000              # where the signal sits above the tuned centre
ACCESS_ADDRESS = 0x8E89BED6        # of every advertising packet
CRC_INIT = 0x555555
ADV_NONCONN_IND = 0x02
TX_ADDRESS_RANDOM = 0x40
CHANNEL_HZ = {37: 2_402_000_000, 38: 2_426_000_000, 39: 2_480_000_000}
TEST_ADDRESS = bytes([0xC2, 0x45, 0x6D, 0xFF, 0xDD, 0x01])   # made up; "static random" by its top bits
AMPLITUDE = 100                    # of 127

SAMPLES_HEADER = Path(__file__).resolve().parents[2] / "firmware" / "src" / "detector" / "RemoteIdSamples.h"


def sample_frames():
    """The advertisement payloads of the test drone: name -> bytes."""
    text = SAMPLES_HEADER.read_text(encoding="utf-8")
    frames = {}
    for name in ("BLE_BASIC_ID", "BLE_LOCATION"):
        match = re.search(name + r"\[\]\s*=\s*\{(.*?)\};", text, re.S)
        if not match:
            raise ValueError(f"{name} not found in {SAMPLES_HEADER}")
        frames[name] = bytes(int(value, 16) for value in re.findall(r"0x([0-9A-Fa-f]{2})", match.group(1)))
    return frames


def reverse_bits(value):
    return int(f"{value:08b}"[::-1], 2)


def crc24(data):
    """The CRC of the link layer, as the three bytes that follow the PDU on the air."""
    state = [(CRC_INIT >> 16) & 0xFF, (CRC_INIT >> 8) & 0xFF, CRC_INIT & 0xFF]
    for byte in data:
        for _ in range(8):
            top = state[0] >> 7
            state[0] = ((state[0] << 1) & 0xFF) | (state[1] >> 7)
            state[1] = ((state[1] << 1) & 0xFF) | (state[2] >> 7)
            state[2] = (state[2] << 1) & 0xFF
            if top != (byte & 1):
                state[2] ^= 0x5B
                state[1] ^= 0x06
            byte >>= 1
    return bytes(reverse_bits(value) for value in state)


def whiten(data, channel):
    """Data whitening (and its undoing: the same operation) for an advertising channel."""
    register = reverse_bits(channel) | 2
    out = bytearray(data)
    for index in range(len(out)):
        mask = 1
        while mask < 0x100:
            if register & 0x80:
                register ^= 0x11
                out[index] ^= mask
            register = (register << 1) & 0xFF
            mask <<= 1
    return bytes(out)


def advertising_packet(payload, channel, address=TEST_ADDRESS):
    """The bytes of one packet in the order they go on the air (each byte lowest bit first)."""
    if len(payload) > 31:
        raise ValueError("an advertisement holds at most 31 bytes")
    pdu = bytes([ADV_NONCONN_IND | TX_ADDRESS_RANDOM, 6 + len(payload)]) + address[::-1] + payload
    body = whiten(pdu + crc24(pdu), channel)
    return bytes([0xAA]) + ACCESS_ADDRESS.to_bytes(4, "little") + body


def to_bits(data):
    return np.unpackbits(np.frombuffer(data, dtype=np.uint8), bitorder="little")


def gaussian_taps(bt=0.5, span_bits=4):
    time = np.arange(-span_bits * SAMPLES_PER_BIT // 2, span_bits * SAMPLES_PER_BIT // 2 + 1) / SAMPLES_PER_BIT
    sigma = np.sqrt(np.log(2)) / (2 * np.pi * bt)
    taps = np.exp(-(time ** 2) / (2 * sigma ** 2))
    return taps / taps.sum()


def modulate(packet):
    """Complex samples of one packet, at the offset frequency, with a short quiet lead-in and tail."""
    levels = np.repeat(to_bits(packet).astype(np.float64) * 2 - 1, SAMPLES_PER_BIT)
    shaped = np.convolve(levels, gaussian_taps(), mode="same")
    phase = np.cumsum(shaped) * (np.pi / 2) / SAMPLES_PER_BIT       # index 0.5: a quarter turn per bit
    samples = np.exp(1j * phase)
    ramp = np.linspace(0, 1, SAMPLES_PER_BIT)                       # no hard edges
    samples[:SAMPLES_PER_BIT] *= ramp
    samples[-SAMPLES_PER_BIT:] *= ramp[::-1]
    quiet = np.zeros(4 * SAMPLES_PER_BIT, dtype=np.complex128)
    samples = np.concatenate([quiet, samples, quiet])
    shift = np.exp(2j * np.pi * OFFSET_HZ * np.arange(len(samples)) / SAMPLE_RATE)
    return samples * shift


def demodulate(samples):
    """The bits of a clean signal made by modulate() - a check of the modulator, not a receiver."""
    baseband = samples * np.exp(-2j * np.pi * OFFSET_HZ * np.arange(len(samples)) / SAMPLE_RATE)
    step = np.angle(baseband[1:] * np.conj(baseband[:-1]))
    active = np.flatnonzero(np.abs(baseband) > 0.5)
    first = active[0] - SAMPLES_PER_BIT // 2 + 1                    # the lead-in ramp takes half a bit
    count = (active[-1] - first) // SAMPLES_PER_BIT + 1
    bits = np.zeros(count, dtype=np.uint8)
    for index in range(count):
        start = first + index * SAMPLES_PER_BIT
        bits[index] = 1 if step[start:start + SAMPLES_PER_BIT].sum() > 0 else 0
    return bits


def find_packet(bits, channel):
    """Looks for the access address in a row of bits; the PDU when its CRC is right, else None."""
    address_bits = to_bits(ACCESS_ADDRESS.to_bytes(4, "little"))
    for start in range(0, len(bits) - 32 - 16):
        if not np.array_equal(bits[start:start + 32], address_bits):
            continue
        rest = bits[start + 32:]
        rest = rest[:len(rest) // 8 * 8]
        body = whiten(np.packbits(rest, bitorder="little").tobytes(), channel)
        length = body[1] & 0x3F
        if len(body) < 2 + length + 3:
            continue
        pdu = body[:2 + length]
        if crc24(pdu) == body[2 + length:2 + length + 3]:
            return pdu
    return None


def build_file(channel, period_ms, seconds):
    """Samples for 'seconds' of the test drone: its two messages in turn, one every 'period_ms'."""
    frames = list(sample_frames().values())
    period = SAMPLE_RATE * period_ms // 1000
    total = SAMPLE_RATE * seconds
    out = np.zeros(total, dtype=np.complex128)
    count = 0
    for position in range(0, total - period + 1, period):
        burst = modulate(advertising_packet(frames[count % len(frames)], channel))
        out[position:position + len(burst)] = burst
        count += 1
    interleaved = np.empty(2 * total, dtype=np.int8)
    interleaved[0::2] = np.round(out.real * AMPLITUDE).astype(np.int8)
    interleaved[1::2] = np.round(out.imag * AMPLITUDE).astype(np.int8)
    return interleaved, count


MAYHEM_MAX_BYTES = 30
MAYHEM_MAX_LINES = 32


def cut_short(payload):
    """The advertisement without its last byte, with the length of its one element put right."""
    return bytes([payload[0] - 1]) + payload[1:-1]


def mayhem_list(pairs=15, repeats=30):
    """Lines for Mayhem's BLE TX app: address, advertisement, packet type, how many times."""
    address = TEST_ADDRESS.hex().upper()
    lines = []
    for _ in range(pairs):
        for payload in sample_frames().values():
            short = cut_short(payload)
            assert len(short) <= MAYHEM_MAX_BYTES
            lines.append(f"{address} {short.hex().upper()} DISCOVERY {repeats} ")
    assert len(lines) <= MAYHEM_MAX_LINES
    return "\r\n".join(lines) + "\r\n"


def check():
    failures = 0
    for name, payload in sample_frames().items():
        for channel in CHANNEL_HZ:
            packet = advertising_packet(payload, channel)
            pdu = find_packet(demodulate(modulate(packet)), channel)
            good = pdu is not None and pdu[8:] == payload and pdu[2:8] == TEST_ADDRESS[::-1]
            wrong_channel = find_packet(demodulate(modulate(packet)), 37 if channel != 37 else 38)
            if not good or wrong_channel is not None:
                failures += 1
            print(f"{name:13} channel {channel}: {len(packet)} bytes on the air, "
                  f"{'comes back intact' if good else 'DOES NOT COME BACK'}; "
                  f"{'rejected' if wrong_channel is None else 'ACCEPTED'} with another channel's whitening")
    samples = modulate(advertising_packet(sample_frames()["BLE_BASIC_ID"], 37))
    spectrum = np.abs(np.fft.fftshift(np.fft.fft(samples, 1 << 16))) ** 2
    frequency = np.fft.fftshift(np.fft.fftfreq(1 << 16, 1 / SAMPLE_RATE))
    inside = spectrum[np.abs(frequency - OFFSET_HZ) <= 1_000_000].sum() / spectrum.sum()
    print(f"power within 1 MHz of the channel centre: {100 * inside:.1f} %")
    if inside < 0.99:
        failures += 1
    print("check passed" if failures == 0 else f"check FAILED ({failures})")
    return 1 if failures else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check")
    make = commands.add_parser("make")
    make.add_argument("--out", required=True)
    make.add_argument("--channel", type=int, choices=sorted(CHANNEL_HZ), default=37)
    make.add_argument("--period-ms", type=int, default=100)
    make.add_argument("--seconds", type=int, default=1)
    mayhem = commands.add_parser("mayhem")
    mayhem.add_argument("--out", required=True)
    arguments = parser.parse_args()

    if arguments.command == "check":
        return check()
    if arguments.command == "mayhem":
        target = Path(arguments.out)
        target.write_bytes(mayhem_list().encode("ascii"))
        print(f"{target}: {target.stat().st_size:,} B")
        return 0
    samples, count = build_file(arguments.channel, arguments.period_ms, arguments.seconds)
    target = Path(arguments.out)
    target.parent.mkdir(parents=True, exist_ok=True)
    samples.tofile(target)
    print(f"{target}: {count} packets, {arguments.seconds} s at {SAMPLE_RATE / 1e6:.0f} Msps, {target.stat().st_size:,} B")
    print(f"tune the HackRF to {CHANNEL_HZ[arguments.channel] - OFFSET_HZ} Hz (channel {arguments.channel} "
          f"is {CHANNEL_HZ[arguments.channel]} Hz)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
