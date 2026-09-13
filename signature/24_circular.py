#!/usr/bin/env python3
"""Stage 24: is the response/CFO link circular?

H(f) is computed as y*conj(chirp)*exp(-2j*pi*cfo*t), using each packet's own
CFO.  The class labels ARE the CFO groups.  So if |H| is sensitive to the value
of cfo, packets with similar CFO would get similar responses *by construction*
and the 9/10 would be an artifact -- a subtler version of the section-11 bug.

Between-group CFO separations here are 27-33 Hz, and section 11 showed a 33 Hz
CFO ERROR wrecks the response.  So this has to be measured, not argued.

Test: recompute each packet's response with its CFO deliberately offset by
delta, and see how far the response moves.  Compare that to the real
between-group distance (0.043 dB) and the same-radio distance (0.020 dB).
"""
import numpy as np, os, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

raw, fs_raw = S.open_capture()
sync = {r["i"]: r for r in json.load(open(f"{OUT}/sync.json"))}
cfor = {r["i"]: r["cfo"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw); G, W = 24, 33
ref = chirp(NSYM, SF, BW, FS, up=True)


def resp(y, off, pre, cfo):
    acc, n = np.zeros(NSYM, complex), 0
    for k in range(1, pre-1):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg); n += 1
    h = acc/max(n, 1)
    m = 20*np.log10(np.abs(h[G:-G])); m -= m.mean()
    return np.convolve(m, np.ones(W)/W, mode='valid')


PK = [13, 15, 8, 10, 12, 14, 3, 5, 9, 11]
DELTAS = [1, 2, 5, 10, 20, 30, 50]
print("response movement caused purely by mis-setting the CFO\n")
print("  delta[Hz]   RMS response shift [dB]   vs same-radio 0.0205   vs between-radio 0.0429")
cache = {}
for i in PK:
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]
    cache[i] = (y, r["off"], r["pre"], cfor[i])

base = {i: resp(*cache[i]) for i in PK}
for d in DELTAS:
    sh = []
    for i in PK:
        y, off, pre, c = cache[i]
        sh.append(np.sqrt(np.mean((resp(y, off, pre, c+d)-base[i])**2)))
    m = float(np.mean(sh))
    print(f"  {d:6d}     {m:10.4f}              {m/0.0205:6.2f}x           {m/0.0429:6.2f}x")

# the real question: is the CFO estimate itself good enough that residual error
# cannot manufacture group structure?
sem = {r["i"]: r["sem_up"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
print(f"\n  per-packet CFO uncertainty (median sem) = {np.median([sem[i] for i in PK]):.2f} Hz")
print(f"  between-group CFO separation            = 27-33 Hz")
print("\n  -> the artifact scales with CFO ERROR, and our error is ~1-2 Hz, not 30 Hz.")
print("     Read the 1-2 Hz row above: that is the most the CFO route can contribute.")
