#!/usr/bin/env python3
"""Stage 20: locate the averaging artifact.

Per-symbol |H| is identical across packets (stage 19), but |coherent mean| is
not.  So the per-symbol PHASE must vary with symbol index k in a way that
depends on position within the symbol n -- that is the only thing that can make
the coherent sum cancel unevenly across the band.  Find it.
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
sync = {r["i"]: r for r in json.load(open(f"{OUT}/sync.json"))}
cfor = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw); G = 24
ref = chirp(NSYM, SF, BW, FS, up=True)


def symbols(i, cfo):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre = r["off"], r["pre"]
    out = []
    for k in range(1, pre-1):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        out.append(seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg))
    return np.array(out)


print("coherent vs incoherent average, and the effect of which CFO is used\n")
print("  pkt   cfo(stage4)  cfo(robust)   tilt_incoh   tilt_coh@s4  tilt_coh@robust")
for i in sorted(sync):
    c4, cr = sync[i]["cfo_hz"], cfor[i]["cfo"]
    res = {}
    for tag, c in (("s4", c4), ("rb", cr)):
        Hk = symbols(i, c)
        coh = np.abs(Hk.mean(axis=0))[G:-G]; coh /= coh.mean()
        inc = np.abs(Hk).mean(axis=0)[G:-G];  inc /= inc.mean()
        n = len(coh)//5
        res[tag] = (inc[-n:].mean()-inc[:n].mean(), coh[-n:].mean()-coh[:n].mean())
    print(f"  #{i:2d}  {c4:10.2f}  {cr:11.2f}   {res['rb'][0]:+10.4f}   "
          f"{res['s4'][1]:+10.4f}   {res['rb'][1]:+10.4f}")

# --- where does the phase go? -----------------------------------------------
fig, ax = plt.subplots(2, 3, figsize=(16, 8))
for col, i in enumerate([0, 4, 8]):
    Hk = symbols(i, cfor[i]["cfo"])
    ph = np.unwrap(np.angle(Hk), axis=1)
    ph = ph - ph[:, [0]]
    for k in range(len(ph)):
        ax[0, col].plot(ph[k][G:-G], lw=.8)
    ax[0, col].set_title(f"#{i}: per-symbol phase across the band (rel. to band start)")
    coh = np.abs(Hk.mean(axis=0))[G:-G]; coh /= coh.mean()
    inc = np.abs(Hk).mean(axis=0)[G:-G];  inc /= inc.mean()
    ax[1, col].plot(inc, label="incoherent mean |H_k|", lw=1.5)
    ax[1, col].plot(coh, label="|coherent mean H_k|", lw=1.5)
    ax[1, col].legend(fontsize=8); ax[1, col].set_ylim(0.6, 1.4)
    ax[1, col].set_title(f"#{i}")
    for r in (0, 1): ax[r, col].grid(alpha=.3)
plt.tight_layout(); plt.savefig(f"{OUT}/diag_phase.png", dpi=115)
print(f"\nwrote {OUT}/diag_phase.png")
