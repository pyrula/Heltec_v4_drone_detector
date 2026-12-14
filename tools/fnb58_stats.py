"""Statistics of a stretch of a FNB58 log.

Usage: fnb58_stats.py LOG.csv START END [LABEL]
START and END are unix times, or negative numbers for "seconds before the end of the log".
"""
import sys

import numpy as np


def main():
    path, start, end = sys.argv[1], float(sys.argv[2]), float(sys.argv[3])
    label = sys.argv[4] if len(sys.argv) > 4 else ""
    data = np.genfromtxt(path, delimiter=",", skip_header=1, invalid_raise=False)
    data = data[~np.isnan(data).any(axis=1)]
    last = data[-1, 0]
    if start <= 0:
        start = last + start
    if end <= 0:
        end = last + end
    part = data[(data[:, 0] >= start) & (data[:, 0] <= end)]
    amps, volts = part[:, 2] * 1000, part[:, 1]
    seconds = part[-1, 0] - part[0, 0]
    one_second = amps[: len(amps) // 100 * 100].reshape(-1, 100).mean(axis=1)
    print(f"{label}: {len(part)} samples over {seconds:.0f} s ({len(part) / max(seconds, 1):.0f}/s)")
    print(f"  current mean {amps.mean():.1f} mA, median {np.median(amps):.1f}, min {amps.min():.1f}, "
          f"p95 {np.percentile(amps, 95):.1f}, p99 {np.percentile(amps, 99):.1f}, max {amps.max():.1f} mA")
    print(f"  one-second means: min {one_second.min():.1f}, max {one_second.max():.1f} mA")
    print(f"  voltage mean {volts.mean():.3f} V, min {volts.min():.3f} V; power mean {(amps * volts).mean():.0f} mW")


main()
