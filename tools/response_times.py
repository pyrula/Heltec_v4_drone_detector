"""Measures how quickly the module answers over USB, to find pauses of its main loop.

    python response_times.py COM3 <seconds> [interval seconds] [command ...]

Sends the cheapest protocol request (device query, no side effects) at a steady pace and
times every answer. A slow answer is printed at once, together with what the module
reported from the mesh shortly before (adverts heard, paths updated), because the
firmware rewrites its contact file 5 s after such an event.

Optional commands (for example "det on") are sent to the command channel first.
"""

import statistics
import sys
import time

from cmd_channel_usb_test import CMD_DEVICE_QUERY, APP_PROTOCOL_VERSION, RESP_DEVICE_INFO, Companion

port = sys.argv[1]
duration = float(sys.argv[2])
interval = float(sys.argv[3]) if len(sys.argv) > 3 else 0.25
commands = sys.argv[4:]

SLOW_SECONDS = 0.5
ANSWER_TIMEOUT = 20.0
PUSH_NAMES = {
    0x80: "advert of a known contact",
    0x81: "path updated",
    0x83: "message waiting",
    0x88: "packet log",
    0x8A: "advert of a new contact",
}


def clock():
    return time.strftime("%H:%M:%S")


device = Companion(port)

# Keep the latest raw bytes, to see what really arrived when an answer goes missing.
raw_log = bytearray()
original_read = device.serial.read


def logging_read(size=1):
    data = original_read(size)
    if data:
        raw_log.extend(data)
        del raw_log[:-600]
    return data


device.serial.read = logging_read

try:
    if commands:
        from detector_usb_test import Session

        session = Session(device)
        session.connect()
        for command in commands:
            answer = session.command(command)
            print(f"> {command}: {answer[0] if isinstance(answer, tuple) else answer}", flush=True)
    else:
        device.introduce()
    device.pushes.clear()

    latencies = []
    slow = []
    recent_pushes = []   # (time, code)
    push_counts = {}
    started = time.time()
    print(f"{clock()} probing every {interval} s for {duration:.0f} s", flush=True)

    while time.time() - started < duration:
        sent_at = time.time()
        raw_log.clear()
        frame = device.request([CMD_DEVICE_QUERY, APP_PROTOCOL_VERSION], timeout=ANSWER_TIMEOUT,
                               expected={RESP_DEVICE_INFO})
        answered_at = time.time()
        latency = answered_at - sent_at if frame is not None else None

        for push in device.pushes:
            recent_pushes.append((answered_at, push[0]))
            push_counts[push[0]] = push_counts.get(push[0], 0) + 1
        device.pushes.clear()
        recent_pushes = [(moment, code) for moment, code in recent_pushes if answered_at - moment < 12.0]

        if latency is None:
            print(f"{clock()} NO ANSWER within {ANSWER_TIMEOUT:.0f} s; received meanwhile {len(raw_log)} bytes: "
                  f"{bytes(raw_log[:120]).hex(' ')}", flush=True)
            print(f"    left unparsed: {device.buffer[:60].hex(' ')}", flush=True)
            slow.append(ANSWER_TIMEOUT)
        else:
            latencies.append(latency)
            if latency >= SLOW_SECONDS:
                slow.append(latency)
                before = [f"{PUSH_NAMES.get(code, hex(code))} {sent_at - moment:.1f} s before"
                          for moment, code in recent_pushes if moment <= sent_at and code != 0x88]
                during = [PUSH_NAMES.get(code, hex(code)) for moment, code in recent_pushes
                          if moment > sent_at and code != 0x88]
                print(f"{clock()} slow answer: {latency:.2f} s"
                      + (f" | earlier: {', '.join(before)}" if before else " | nothing reported earlier")
                      + (f" | arrived with it: {', '.join(during)}" if during else ""), flush=True)
        time.sleep(max(0.0, interval - (time.time() - sent_at)))

    total_time = time.time() - started
    print(f"{clock()} done: {len(latencies)} answers in {total_time:.0f} s")
    if latencies:
        ordered = sorted(latencies)
        print(f"  median {statistics.median(ordered) * 1000:.0f} ms, "
              f"99th percentile {ordered[int(len(ordered) * 0.99) - 1] * 1000:.0f} ms, "
              f"slowest {ordered[-1]:.2f} s")
    print(f"  slow answers (>= {SLOW_SECONDS} s): {len(slow)}, together {sum(slow):.1f} s "
          f"= {100 * sum(slow) / total_time:.1f}% of the time")
    print(f"  frames the module cut short: {device.cut_frames}")
    print("  reported by the module: "
          + (", ".join(f"{count} x {PUSH_NAMES.get(code, hex(code))}" for code, count in sorted(push_counts.items()))
             or "nothing"))
finally:
    device.close()
