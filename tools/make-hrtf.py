#!/usr/bin/env python3
"""Builds engine/data/hrtf.bin, the headphone virtualizer's filters, from the SADIE II
database (University of York, Apache-2.0): the KU100 dummy head, subject D1.

    python3 tools/make-hrtf.py DIR

DIR is the extracted D1 folder of D1.zip from https://zenodo.org/records/12092466
(D1/D1_BRIR_WAV and D1/D1_HRIR_WAV). Needs numpy and scipy; the engine build only needs
the committed hrtf.bin.

Each preset is four filters per sample rate, from each virtual speaker to each ear:
  studio  the measured room responses (BRIRs) of the SADIE II listening room for speakers
          at +-45 degrees: a dry, treated room
  room    speakers at +-30 degrees in a synthetic living room: the direct sound and the wall
          reflections (image sources up to 60 ms) use the measured head responses (HRIRs)
          for their directions, followed by a diffuse tail with the head's own diffuse-field
          spectrum and interaural coherence
  live    the same room with more reflective walls, reflections up to 80 ms and a longer
          tail: about 3.5 dB more room sound against the direct sound
  warm    live, equalised to the head's diffuse field instead of a flat centre
Studio, room and live are equalised so a centred (mono) source keeps its tonal balance: a
third-octave smoothed correction makes the centre response flat, and the same correction
goes on all four filters so the spatial cues stay intact. Warm flattens the head's average
over all directions instead. The KU100's responses are already close to that (within half
a dB), so a centred source keeps the colouring a real speaker in front of you has at the
ears: darker, 2 to 5 dB less above 6 kHz.

File format (little endian):
  "OTVZ", u32 version (1), u32 count
  count x { u32 preset, u32 rate, u32 taps, u32 offset }   offset in floats from the data start
  float32 data: per entry LL, LR, RL, RR (speaker -> ear), taps each
"""
import os
import re
import struct
import sys

import numpy as np
from scipy import signal
from scipy.io import wavfile

PRESETS = {"studio": 1, "room": 2, "live": 3, "warm": 4}
RATES = {44100: "44K_16bit", 48000: "48K_24bit"}
LF_HZ = 150.0  # below this, a clean direct arrival replaces the room's bass
LENGTH_S = {"studio": 0.100, "room": 0.200, "live": 0.200, "warm": 0.200}
PRE = 8  # samples kept before the earliest onset
C = 343.0


def load_wav(path):
    fs, x = wavfile.read(path)
    if x.dtype == np.int16:
        x = x / 32768.0
    elif x.dtype == np.int32:
        x = x / 2147483648.0
    return fs, np.asarray(x, dtype=np.float64)


def onset(h, frac=0.2):
    return int(np.argmax(np.abs(h) >= frac * np.max(np.abs(h))))


def name_dir(name):
    m = re.fullmatch(r"azi_(-?[\d,]+)_ele_(-?[\d,]+)\.wav", name)
    return float(m.group(1).replace(",", ".")), float(m.group(2).replace(",", "."))


def unit(az, el):
    """SADIE convention: azimuth counterclockwise from the front (90 = left), elevation up.
    Returns (x right, y front, z up)."""
    a, e = np.radians(az), np.radians(el)
    return np.array([-np.sin(a) * np.cos(e), np.cos(a) * np.cos(e), np.sin(e)])


class Grid:
    def __init__(self, folder):
        names = sorted(n for n in os.listdir(folder) if n.endswith(".wav"))
        self.dirs, self.h = [], []
        for n in names:
            fs, x = load_wav(os.path.join(folder, n))
            self.fs = fs
            self.dirs.append(name_dir(n))
            self.h.append(x)
        self.h = np.array(self.h)  # (n, taps, 2)
        self.v = np.array([unit(a, e) for a, e in self.dirs])

    def nearest(self, v):
        return self.h[int(np.argmax(self.v @ (v / np.linalg.norm(v))))]

    def at(self, az, el):
        return self.nearest(unit(az, el))

    def diffuse(self, nfft):
        """Diffuse-field power per ear and interaural coherence, weighting each direction by
        the solid angle its grid row covers (cos elevation on a lat-long grid)."""
        H = np.fft.rfft(self.h, nfft, axis=1)
        w = np.cos(np.radians([e for _, e in self.dirs]))
        w = np.maximum(w, 0.02)
        pl = np.einsum("n,nf->f", w, np.abs(H[:, :, 0]) ** 2) / w.sum()
        pr = np.einsum("n,nf->f", w, np.abs(H[:, :, 1]) ** 2) / w.sum()
        x = np.einsum("n,nf->f", w, (H[:, :, 0] * np.conj(H[:, :, 1])).real) / w.sum()
        return 0.5 * (pl + pr), np.clip(x / np.sqrt(pl * pr), -1.0, 1.0)


def smooth_power(p, fs, frac=1 / 3):
    """Fractional-octave smoothing of a power spectrum on an rfft grid."""
    n = len(p)
    f = np.arange(n) * fs / (2 * (n - 1))
    out = np.empty(n)
    k = 2 ** (frac / 2)
    c = np.concatenate([[0], np.cumsum(p)])
    for i in range(n):
        lo = int(np.floor(f[i] / k / f[1])) if i else 0
        hi = int(np.ceil(f[i] * k / f[1])) if i else 1
        lo, hi = max(lo, 0), min(max(hi, lo + 1), n)
        out[i] = (c[hi] - c[lo]) / (hi - lo)
    return out


def minphase(mag, nfft):
    """Minimum-phase impulse response with the given magnitude (rfft grid), by cepstrum."""
    logm = np.log(np.maximum(mag, 1e-9))
    cep = np.fft.irfft(logm, nfft)
    w = np.zeros(nfft)
    w[0] = 1
    w[1 : nfft // 2] = 2
    w[nfft // 2] = 1
    return np.fft.irfft(np.exp(np.fft.rfft(cep * w)), nfft)


def flatten(p, fs, nfft):
    """Minimum-phase correction that flattens the third-octave smoothed power spectrum p:
    limited to +-10 dB, rolled off to 0 dB below 40 Hz and above 18 kHz so it doesn't chase
    the band edges, and normalised so 500-2000 Hz ends up at 0 dB."""
    ps = smooth_power(p, fs)
    f = np.arange(len(p)) * fs / nfft
    ref = np.sqrt(np.mean(ps[(f > 500) & (f < 2000)]))
    corr_db = np.clip(-10 * np.log10(ps / ref**2), -10, 10)
    edge = np.ones_like(f)
    edge[f < 40] = 0
    band = (f >= 40) & (f < 80)
    edge[band] = 0.5 - 0.5 * np.cos(np.pi * (f[band] - 40) / 40)
    hi = (f > 16000) & (f <= 18000)
    edge[hi] = 0.5 + 0.5 * np.cos(np.pi * (f[hi] - 16000) / 2000)
    edge[f > 18000] = 0
    # Hold the correction at its 80 Hz / 16 kHz values outside the band, then taper to 0 dB.
    i80, i16 = np.searchsorted(f, 80), np.searchsorted(f, 16000)
    corr_db[:i80] = corr_db[i80]
    corr_db[i16:] = corr_db[i16]
    corr_db *= edge
    # Then normalise so 500-2000 Hz lands at 0 dB.
    corr = 10 ** (corr_db / 20) / ref
    eq = minphase(corr, nfft)[:2048]
    eq *= np.concatenate([np.ones(1536), 0.5 + 0.5 * np.cos(np.pi * np.arange(512) / 512)])
    return eq, corr_db


def centre_eq(f4, fs):
    """Correction that flattens the centre response: a mono source reaches the left ear
    through LL + RL and the right ear through LR + RR."""
    nfft = 1 << int(np.ceil(np.log2(f4.shape[1] * 2)))
    nfft = max(nfft, 16384)
    LL, LR, RL, RR = (np.fft.rfft(h, nfft) for h in f4)
    return flatten(0.5 * (np.abs(LL + RL) ** 2 + np.abs(LR + RR) ** 2), fs, nfft)


def diffuse_eq(grid, fs):
    """Correction that flattens the head's diffuse-field response (all directions)."""
    nfft = 16384
    return flatten(grid.diffuse(nfft)[0], fs, nfft)


def centre_level(f4, fs):
    """RMS of the centre response over 500-2000 Hz."""
    nfft = 16384
    f = np.arange(nfft // 2 + 1) * fs / nfft
    c = np.fft.rfft(f4[0], nfft) + np.fft.rfft(f4[2], nfft)
    return np.sqrt(np.mean(np.abs(c[(f > 500) & (f < 2000)]) ** 2))


def lf_replace(f4, fs):
    """Below LF_HZ the head barely shapes the sound, but a room adds modes (and the measuring
    speaker rolls off): replace each filter's bass with a single arrival at its onset, at the
    filter's own level just above the crossover. Linkwitz-Riley 4th order, so the two
    halves sum flat."""
    sos_lp = signal.butter(2, LF_HZ, "low", fs=fs, output="sos")
    sos_hp = signal.butter(2, LF_HZ, "high", fs=fs, output="sos")
    nfft = 1 << 16
    f = np.arange(nfft // 2 + 1) * fs / nfft
    band = (f > 1.5 * LF_HZ) & (f < 3.5 * LF_HZ)
    out = []
    for h in f4:
        g = np.sqrt(np.mean(np.abs(np.fft.rfft(h, nfft)[band]) ** 2))
        d = np.zeros_like(h)
        d[onset(h)] = g
        lf = signal.sosfilt(sos_lp, signal.sosfilt(sos_lp, d))
        hf = signal.sosfilt(sos_hp, signal.sosfilt(sos_hp, h))
        out.append(lf + hf)
    return np.array(out)


def finish(f4, fs, length_s, eq=None):
    """Bass replacement, EQ (the centre EQ unless eq gives another), trim the common leading
    delay, truncate with a fade-out."""
    f4 = lf_replace(f4, fs)
    eq, corr_db = centre_eq(f4, fs) if eq is None else eq
    f4 = np.array([np.convolve(h, eq) for h in f4])
    start = max(min(onset(h) for h in f4) - PRE, 0)
    n = int(round(length_s * fs))
    f4 = f4[:, start : start + n]
    if f4.shape[1] < n:
        f4 = np.pad(f4, ((0, 0), (0, n - f4.shape[1])))
    fade = int(0.25 * n)
    f4[:, n - fade :] *= 0.5 + 0.5 * np.cos(np.pi * np.arange(fade) / fade)
    # Centred sound at the same level as with the centre EQ.
    return f4 / centre_level(f4, fs), corr_db


def drr(h, fs):
    o = onset(h)
    d = o + int(0.0025 * fs)
    return 10 * np.log10(np.sum(h[:d] ** 2) / max(np.sum(h[d:] ** 2), 1e-30))


# ---- presets ----


def studio(root, fs):
    """Measured BRIRs at +-45 degrees. The direct sound (to 2.5 ms after the onset) of both
    speakers comes from the left speaker, mirrored, so the centre doesn't drift; the room
    part after it is each speaker's own measurement, so the room stays decorrelated between
    the ears. The right speaker's room part is matched to the left's energy."""
    folder = os.path.join(root, "D1_BRIR_WAV", RATES[fs])
    _, l = load_wav(os.path.join(folder, "azi_45,0_ele_0,0.wav"))
    _, r = load_wav(os.path.join(folder, "azi_315,0_ele_0,0.wav"))
    n = len(l)
    cut = min(onset(l[:, 0]), onset(r[:, 1])) + int(0.0025 * fs)
    xf = int(0.001 * fs)
    w = np.ones(n)
    w[cut + xf :] = 0
    w[cut : cut + xf] = 0.5 + 0.5 * np.cos(np.pi * np.arange(xf) / xf)
    room_l, room_r = l * (1 - w)[:, None], r * (1 - w)[:, None]
    room_r *= np.sqrt(np.sum(room_l**2) / np.sum(room_r**2))
    direct = l * w[:, None]
    LL, LR = direct[:, 0] + room_l[:, 0], direct[:, 1] + room_l[:, 1]
    RL, RR = direct[:, 1] + room_r[:, 0], direct[:, 0] + room_r[:, 1]
    return np.array([LL, LR, RL, RR])


ROOM = dict(size=(5.2, 6.4, 2.7), ears=(2.45, 2.9, 1.2), dist=2.0, angle=30.0,
            refl=dict(x0=0.56, x1=0.60, y0=0.52, y1=0.60, z0=0.38, z1=0.52),
            early_s=0.060, rt60=[(125, 0.42), (250, 0.40), (500, 0.36), (1000, 0.34),
                                 (2000, 0.31), (4000, 0.27), (8000, 0.22), (16000, 0.17)],
            tail_in=(0.015, 0.045), drr_db=4.0)
LIVE = dict(ROOM, refl=dict(x0=0.72, x1=0.75, y0=0.70, y1=0.75, z0=0.55, z1=0.70), early_s=0.080,
            rt60=[(125, 0.50), (250, 0.48), (500, 0.44), (1000, 0.42), (2000, 0.38), (4000, 0.33),
                  (8000, 0.27), (16000, 0.20)], tail_in=(0.020, 0.060), drr_db=0.0)


def image_sources(src, size, refl, max_dist):
    """Allen-Berkley image sources: (position, amplitude product of the wall reflections,
    number of reflections)."""
    out = []
    nmax = [int(np.ceil(max_dist / (2 * s))) + 1 for s in size]
    keys = (("x0", "x1"), ("y0", "y1"), ("z0", "z1"))
    for nx in range(-nmax[0], nmax[0] + 1):
        for ny in range(-nmax[1], nmax[1] + 1):
            for nz in range(-nmax[2], nmax[2] + 1):
                for qx in (0, 1):
                    for qy in (0, 1):
                        for qz in (0, 1):
                            pos, g, order = [], 1.0, 0
                            for s, n, q, (k0, k1), size_i in zip(src, (nx, ny, nz), (qx, qy, qz), keys, size):
                                pos.append((1 - 2 * q) * s + 2 * n * size_i)
                                a, b = abs(n - q), abs(n)
                                g *= refl[k0] ** a * refl[k1] ** b
                                order += a + b
                            out.append((np.array(pos), g, order))
    return out


def room(fs, grid, seed, P):
    ears = np.array(P["ears"])
    n = int(round(LENGTH_S["room"] * fs)) + 4096
    taps = grid.h.shape[1]
    hrir_lead = onset(grid.at(0, 0)[:, 0])
    f4 = []
    rng = np.random.default_rng(seed)
    nfft = 1 << int(np.ceil(np.log2(n)))
    df_pow, coh = grid.diffuse(nfft)
    for side in (+1, -1):  # left speaker (+azimuth), then right
        a = np.radians(side * P["angle"])
        spk = ears + P["dist"] * np.array([-np.sin(a), np.cos(a), 0.0])
        out = np.zeros((n, 2))
        damp = np.array([0.82, 0.18])
        direct_d = P["dist"]
        for pos, g, order in image_sources(spk, P["size"], P["refl"], P["early_s"] * C + direct_d):
            v = pos - ears
            d = np.linalg.norm(v)
            if d > P["early_s"] * C + direct_d:
                continue
            if order == 0:
                # Direct sound: the right speaker gets the left one's response, mirrored, so a
                # centred source stays exactly centred.
                h = grid.at(P["angle"], 0) if side > 0 else grid.at(P["angle"], 0)[:, ::-1]
                out[: taps] += h
                continue
            h = grid.nearest(v) * (g * direct_d / d)
            for _ in range(order):
                h = np.apply_along_axis(lambda c: np.convolve(c, damp)[:taps], 0, h)
            t = int(round((d - direct_d) / C * fs))
            out[t : t + taps] += h
        # Diffuse tail: noise with the head's diffuse-field spectrum, interaural coherence and
        # a decay per octave band, faded in after the early reflections.
        n1, n2 = rng.standard_normal(nfft), rng.standard_normal(nfft)
        N1, N2 = np.fft.rfft(n1), np.fft.rfft(n2)
        shape = np.sqrt(df_pow)
        TL = N1 * shape
        TR = (coh * N1 + np.sqrt(1 - coh**2) * N2) * shape
        f = np.arange(len(TL)) * fs / nfft
        t = np.arange(nfft) / fs
        tail = np.zeros((nfft, 2))
        centres = [c for c, _ in P["rt60"]]
        for i, (fc, rt) in enumerate(P["rt60"]):
            # Octave bands with raised-cosine crossovers on log frequency; they sum to one.
            lf = np.log2(np.maximum(f, 1e-3) / fc)
            m = np.zeros_like(f)
            m[np.abs(lf) < 1] = 0.5 + 0.5 * np.cos(np.pi * lf[np.abs(lf) < 1])
            if i == 0:
                m[f < fc] = 1
            if i == len(centres) - 1:
                m[f > fc] = 1
            env = np.exp(-6.91 * t / rt)
            tail[:, 0] += np.fft.irfft(TL * m, nfft) * env
            tail[:, 1] += np.fft.irfft(TR * m, nfft) * env
        t0, t1 = P["tail_in"]
        fade = np.clip((t - t0) / (t1 - t0), 0, 1)
        tail *= (0.5 - 0.5 * np.cos(np.pi * fade))[:, None]
        tail = tail[:n]
        # Tail level: total direct-to-reverberant ratio (ipsilateral ear) at the target.
        ip = 0 if side > 0 else 1
        o = onset(out[:, ip])
        dcut = o + int(0.0025 * fs)
        e_direct = np.sum(out[:dcut, ip] ** 2)
        e_early = np.sum(out[dcut:, ip] ** 2)
        e_tail = np.sum(tail[hrir_lead:, ip] ** 2)
        want = e_direct / 10 ** (P["drr_db"] / 10)
        g = np.sqrt(max(want - e_early, 0.1 * want) / e_tail)
        print("  room %s speaker: early reflections alone DRR %+.1f dB" % ("left" if side > 0 else "right",
              10 * np.log10(e_direct / e_early)))
        out += np.roll(tail, hrir_lead, axis=0) * g
        f4.append(out[:, 0])
        f4.append(out[:, 1])
    return np.array(f4)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = sys.argv[1]
    if os.path.isdir(os.path.join(root, "D1")):
        root = os.path.join(root, "D1")
    entries, blobs = [], []
    for fs in sorted(RATES):
        grid = Grid(os.path.join(root, "D1_HRIR_WAV", RATES[fs]))
        assert grid.fs == fs, (grid.fs, fs)
        for name, pid in PRESETS.items():
            if name == "studio":
                raw = studio(root, fs)
            else:
                raw = room(fs, grid, fs, ROOM if name == "room" else LIVE)
            f4, corr_db = finish(raw, fs, LENGTH_S[name], diffuse_eq(grid, fs) if name == "warm" else None)
            f4 = f4.astype(np.float32)
            itd = (onset(f4[1]) - onset(f4[0])) / fs * 1e6
            print("%-6s %5d Hz: %5d taps, DRR %+.1f dB, ITD %3.0f us, ILD %+.1f dB, EQ %+.1f..%+.1f dB, "
                  "L1 %.2f" % (name, fs, f4.shape[1], drr(f4[0].astype(np.float64), fs), itd,
                               10 * np.log10(np.sum(f4[0] ** 2) / np.sum(f4[1] ** 2)),
                               corr_db.min(), corr_db.max(), np.abs(f4[0]).sum() + np.abs(f4[2]).sum()))
            entries.append((pid, fs, f4.shape[1]))
            blobs.append(f4)
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "engine", "data", "hrtf.bin")
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(b"OTVZ" + struct.pack("<II", 1, len(entries)))
        off = 0
        for (pid, fs, taps) in entries:
            f.write(struct.pack("<IIII", pid, fs, taps, off))
            off += 4 * taps
        for b in blobs:
            f.write(b.astype("<f4").tobytes())
    print("wrote", os.path.relpath(out), os.path.getsize(out), "bytes")


if __name__ == "__main__":
    main()
