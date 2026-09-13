#!/usr/bin/env python3
"""Stage 19: what is actually wrong with #4 and #8?

7 of 9 same-radio packets sit within 0.008 of each other; #8 is at 0.054 and #4
at 0.173.  A drifting channel would move all of them.  A discrete fault moves
some.  So look for one.

Tests, per packet:
  1. is the dechirped preamble a SINGLE tone?  a co-channel collision shows as a
     second peak in the folded dechirp spectrum
  2. is the tilt present in every symbol individually, or only after averaging?
  3. does the raw envelope do anything odd during the burst (AGC, clipping)?
"""
import numpy as np, os, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
cfor = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)
ref = chirp(NSYM, SF, BW, FS, up=True)
G = 24
N = 2**SF

print("test 1: second peak in the folded dechirp spectrum (collision check)")
print("  pkt   peak1    peak2   ratio[dB]  bin1  bin2   raw|max|  clip?")
percurve = {}
for r in sync:
    i = r["i"]; a, b = bursts[i]
    sl = raw[max(0, a-PAD): b+PAD]
    rawmax = int(np.abs(sl).max())
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre, cfo = r["off"], r["pre"], cfor[i]["cfo"]

    acc = np.zeros(N)
    curves = []
    for k in range(1, pre-1):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        m = np.abs(fold(np.fft.fft(seg*np.conj(ref))))
        acc += m
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        h = seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg)
        v = np.abs(h[G:-G]); curves.append(v/v.mean())
    percurve[i] = np.array(curves)

    b1 = int(acc.argmax()); p1 = acc[b1]
    mask = np.ones(N, bool); mask[(np.arange(N)-b1) % N < 4] = False
    mask[(b1-np.arange(N)) % N < 4] = False
    b2 = int(np.flatnonzero(mask)[acc[mask].argmax()]); p2 = acc[b2]
    flag = "  <-- ODD" if i in (4, 8) else ""
    print(f"  #{i:2d}  {p1:8.0f} {p2:8.0f}   {20*np.log10(p1/p2):6.1f}   "
          f"{b1:4d}  {b2:4d}    {rawmax:6d}   {'CLIP' if rawmax > 32000 else '-':>5}{flag}")

print("\ntest 2: is the tilt in every symbol, or only after averaging?")
print("  pkt   per-symbol tilt (first-fifth vs last-fifth of band), mean +- sd")
for i in sorted(percurve):
    C = percurve[i]
    n = C.shape[1]//5
    tl = C[:, -n:].mean(axis=1) - C[:, :n].mean(axis=1)
    print(f"  #{i:2d}   {tl.mean():+7.4f} +- {tl.std():.4f}   "
          f"per-symbol: {' '.join(f'{v:+.2f}' for v in tl[:10])}")

fig, ax = plt.subplots(1, 3, figsize=(16, 4.5), sharey=True)
for k, i in enumerate([0, 4, 8]):
    for c in percurve[i]:
        ax[k].plot(c, lw=.7, alpha=.8)
    ax[k].plot(percurve[i].mean(axis=0), 'k', lw=2.5)
    ax[k].set_title(f"#{i}: |H| of each preamble symbol (black = mean)")
    ax[k].grid(alpha=.3)
plt.tight_layout(); plt.savefig(f"{OUT}/diag_persymbol.png", dpi=115)
print(f"\nwrote {OUT}/diag_persymbol.png")
