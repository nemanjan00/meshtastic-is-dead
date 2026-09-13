#!/usr/bin/env python3
"""Stage 1: file survey + burst detection.

Capture: SDR# style int16 stereo WAV, I=ch0 Q=ch1, fs=2.4 MS/s, fc=870.111264 MHz.
Writes out/bursts.npy  (start,stop sample indices) and out/env_1ms.npy.
"""
import numpy as np, wave, json, os

HERE = os.path.dirname(os.path.abspath(__file__))
OUT  = os.path.join(HERE, "out")
PATH = os.path.join(HERE, "..", "samples",
                   "baseband_870111264Hz_14-28-16_13-09-2026.wav")

def open_capture(path=PATH):
    w = wave.open(path, 'rb')
    fs, n, ch, sw = w.getframerate(), w.getnframes(), w.getnchannels(), w.getsampwidth()
    w.close()
    assert ch == 2 and sw == 2, (ch, sw)
    raw = np.memmap(path, dtype='<i2', mode='r', offset=44)[:2*n].reshape(-1, 2)
    return raw, fs

def iq(raw, a, b):
    """complex64 slice [a,b)"""
    s = raw[a:b].astype(np.float32)
    return s[:, 0] + 1j*s[:, 1]

if __name__ == "__main__":
    raw, fs = open_capture()
    N = raw.shape[0]
    print(f"fs={fs}  N={N}  dur={N/fs:.3f}s")

    # --- 1 ms power envelope -------------------------------------------------
    D = fs // 1000
    n = (N // D) * D
    b = raw[:n].astype(np.float32)
    env = (b[:, 0]**2 + b[:, 1]**2).reshape(-1, D).mean(axis=1)
    np.save(f"{OUT}/env_1ms.npy", env)
    edb = 10*np.log10(env + 1e-12)
    floor = np.median(edb)
    print(f"floor={floor:.1f} dB  max={edb.max():.1f} dB  peak SNR~{edb.max()-floor:.1f} dB")

    # --- burst segmentation --------------------------------------------------
    thr = floor + 6.0
    on = edb > thr
    d = np.diff(on.astype(np.int8))
    starts = np.flatnonzero(d == 1) + 1
    stops  = np.flatnonzero(d == -1) + 1
    if on[0]:  starts = np.r_[0, starts]
    if on[-1]: stops  = np.r_[stops, len(on)]
    # merge gaps < 5 ms, drop < 10 ms
    merged = []
    for s, e in zip(starts, stops):
        if merged and s - merged[-1][1] < 5:
            merged[-1][1] = e
        else:
            merged.append([s, e])
    bursts = np.array([[s, e] for s, e in merged if e - s >= 10], dtype=np.int64)
    print(f"{len(bursts)} bursts (>=10 ms, thr=floor+6dB)")
    for i, (s, e) in enumerate(bursts):
        seg = edb[s:e]
        print(f"  #{i:3d}  t={s/1000:8.3f}s  dur={e-s:5d} ms  peak={seg.max():5.1f} dB "
              f"snr={seg.max()-floor:5.1f} dB")
    np.save(f"{OUT}/bursts.npy", bursts * (fs//1000))
    json.dump({"fs": fs, "fc": 870111264, "n": int(N), "floor_db": float(floor)},
              open(f"{OUT}/capture.json", "w"), indent=2)
