#!/usr/bin/env python3
"""Stage 1: file survey + burst detection.

Capture: SDR# style int16 stereo WAV, I=ch0 Q=ch1, fs=2.4 MS/s, fc=870.111264 MHz.
Writes out/bursts.npy  (start,stop sample indices) and out/env_1ms.npy.
"""
import numpy as np, wave, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from lib.paths import capture, outdir
PATH = capture()
OUT  = outdir(PATH)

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

    # --- 1 ms power envelope, CHANNEL-FILTERED -------------------------------
    # Detecting on wideband power throws away the 2.4 MHz / 250 kHz processing
    # gain (~9.8 dB), which is the difference between seeing a distant node and
    # not.  Mix the channel to DC and low-pass before taking the envelope.
    # Chunked, with an overlap discarded each side for filter transients.
    from lib.lora import F_OFF
    from scipy import signal as sps
    h = sps.firwin(257, 150e3/(fs/2)).astype(np.float32)
    D = fs // 1000
    n = (N // D) * D
    CH, OV = 12_000_000, 4096
    env = np.empty(n//D, dtype=np.float64)
    pos = 0
    while pos < n:
        a0 = max(0, pos-OV); b0 = min(n, pos+CH+OV)
        s_ = raw[a0:b0].astype(np.float32)
        z = (s_[:, 0] + 1j*s_[:, 1])*np.exp(-2j*np.pi*F_OFF*np.arange(a0, b0)/fs)
        z = sps.lfilter(h, 1.0, z)[pos-a0 + 128: pos-a0 + 128 + min(CH, n-pos)]
        m = (len(z)//D)*D
        env[pos//D: pos//D + m//D] = (np.abs(z[:m])**2).reshape(-1, D).mean(axis=1)
        pos += CH
    env = env[:n//D]
    np.save(f"{OUT}/env_1ms.npy", env)
    edb = 10*np.log10(env + 1e-12)
    floor = np.median(edb)
    print(f"floor={floor:.1f} dB  max={edb.max():.1f} dB  peak SNR~{edb.max()-floor:.1f} dB")

    # --- burst segmentation --------------------------------------------------
    thr = floor + float(os.environ.get("THR", 4.0))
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
