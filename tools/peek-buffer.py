#!/usr/bin/env python3
"""Debug aid (run as root): sample a float32 buffer in another process.

Usage: peek-buffer.py PID HEXADDR [frames] [samples] [interval_s]
Prints the peak level (dBFS) of an interleaved stereo float buffer.
"""
import math
import struct
import sys
import time

pid, addr = int(sys.argv[1]), int(sys.argv[2], 16)
frames = int(sys.argv[3]) if len(sys.argv) > 3 else 1920
count = int(sys.argv[4]) if len(sys.argv) > 4 else 10
interval = float(sys.argv[5]) if len(sys.argv) > 5 else 0.05
with open(f"/proc/{pid}/mem", "rb", buffering=0) as m:
    for _ in range(count):
        m.seek(addr)
        data = m.read(frames * 8)
        vals = struct.unpack(f"<{frames * 2}f", data)
        peak = max(abs(v) for v in vals if v == v) if vals else 0.0
        nz = sum(1 for v in vals if v != 0.0)
        print(f"peak={20 * math.log10(peak) if peak > 0 else -999:.1f} dBFS nonzero={nz}/{len(vals)}")
        time.sleep(interval)
