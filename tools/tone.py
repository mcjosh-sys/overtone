#!/usr/bin/env python3
"""Write a stereo 48 kHz 16-bit WAV test tone.

Usage: tone.py OUT.wav [seconds] [freq_hz] [level_dbfs]
Defaults: 8 s, 1000 Hz, -60 dBFS (barely audible; enough for the engine's meters).
"""
import math
import struct
import sys
import wave


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    out = sys.argv[1]
    secs = float(sys.argv[2]) if len(sys.argv) > 2 else 8.0
    freq = float(sys.argv[3]) if len(sys.argv) > 3 else 1000.0
    level = float(sys.argv[4]) if len(sys.argv) > 4 else -60.0
    rate = 48000
    amp = 32767 * 10 ** (level / 20)
    frames = bytearray()
    for i in range(int(secs * rate)):
        s = int(round(amp * math.sin(2 * math.pi * freq * i / rate)))
        frames += struct.pack("<hh", s, s)
    with wave.open(out, "wb") as w:
        w.setnchannels(2)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(bytes(frames))


if __name__ == "__main__":
    main()
