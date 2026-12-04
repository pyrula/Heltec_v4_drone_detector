"""Pings the module's command channel repeatedly and reports how long answers take.

Shows whether the firmware's main loop stalls from time to time, and which pushes
(e.g. 0x80/0x8A = advert heard, 0x88 = LoRa packet log) arrived just before a slow answer.

    python latency_watch.py COM3 [seconds]
"""

import struct
import sys
import time

from cmd_channel_usb_test import Companion, read_channels

port = sys.argv[1]
duration = float(sys.argv[2]) if len(sys.argv) > 2 else 60.0

device = Companion(port)
device.default_timeout = 90.0   # we want to see how long a stall lasts, not give up on it
try:
    time.sleep(1.0)
    device.serial.reset_input_buffer()
    device.buffer = b""
    max_channels = device.introduce()
    channels = read_channels(device, max_channels)
    channel_idx = [idx for idx, (name, _) in channels.items() if name == "NodeCmd"][0]
    if not device.verify_channel(channel_idx, "NodeCmd"):
        raise RuntimeError("could not confirm the command channel slot")
    device.drain_messages()

    latencies = []
    started = time.time()
    while time.time() - started < duration:
        device.pushes.clear()
        sent = time.time()
        device.send(bytes([3, 0, channel_idx]) + struct.pack("<I", int(time.time())) + b"ping")
        response = device.read_response(60.0)
        latency = time.time() - sent
        latencies.append(latency)
        if latency > 0.5 or response is None:
            kinds = sorted({f"0x{push[0]:02X}" for push in device.pushes})
            print(f"at {sent - started:5.1f} s: answer took {latency:.2f} s, pushes meanwhile: {kinds}")
        fetch_started = time.time()
        device.drain_messages()
        fetch_time = time.time() - fetch_started
        if fetch_time > 0.5:
            kinds = sorted({f"0x{push[0]:02X}" for push in device.pushes})
            print(f"at {fetch_started - started:5.1f} s: fetching the answer took {fetch_time:.2f} s, pushes meanwhile: {kinds}")
            latencies.append(fetch_time)
        time.sleep(0.3)

    latencies.sort()
    print(f"{len(latencies)} pings in {duration:.0f} s: median {latencies[len(latencies) // 2]:.2f} s, "
          f"slowest {latencies[-1]:.2f} s, over 0.5 s: {sum(1 for value in latencies if value > 0.5)}")
finally:
    device.close()
