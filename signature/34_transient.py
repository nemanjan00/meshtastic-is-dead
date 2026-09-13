#!/usr/bin/env python3
"""Stage 34: why is the signature only in the preamble?

Data symbols are the same hardware sweeping the same band through the same
channel.  If the discriminant were S21 it would be in every symbol.  It is not.

The preamble's distinguishing feature is that it sits at the START of the burst.
Anything still settling there -- transmitter PA ramp, or the receiver's own AGC
reacting to the step in input power -- imprints an amplitude trend on the early
symbols.  A trend WITHIN a symbol maps straight onto a |H(f)| tilt, because the
chirp makes time and frequency the same axis.  And AGC settling depends on the
size of the power step, which differs per radio because each is at a different
distance -- so it would masquerade as a per-device signature and then vanish by
the time the data symbols arrive.

Test: per-symbol tilt as a function of symbol index, across preamble into data.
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
cfor = {r["i"]: r["cfo"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw); G = 24
N = 2**SF
ref = chirp(NSYM, SF, BW, FS, up=True)
G3 = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G3.items() for p in ps}
pk = sorted(lab)


def tilt(h):
    a = np.abs(h[G:-G]); a = a/a.mean()
    n = len(a)//5
    return float(a[-n:].mean()-a[:n].mean())


print("per-symbol tilt through the burst (preamble symbols 0..P-1, then data)")
print("  pkt grp   sym0    sym1    sym2    sym3    sym5    sym8   sym11  | data mean")
traj = {}
for i in pk:
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]
    corr = lambda s0: y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)
    bref = int(np.abs(fold(np.fft.fft(corr(off+NSYM)*np.conj(ref)))).argmax())
    tp = [tilt(corr(off+k*NSYM)*np.conj(ref)) for k in range(pre-1)]
    start = off + (sfd+2)*NSYM + NSYM//4
    td, j = [], 0
    aref = np.abs((lambda: np.mean([corr(off+k*NSYM)*np.conj(ref) for k in range(1, pre-1)], axis=0))()[G:-G]).mean()
    while start+(j+1)*NSYM <= len(y):
        w = corr(start+j*NSYM)
        m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
        s = (int(m.argmax())-bref) % N
        h = np.roll(w, s*OSR)*np.conj(ref)
        if m.max()/m.mean() >= 3.0 and 0.70 < np.abs(h[G:-G]).mean()/aref < 1.45:
            td.append(tilt(h))
        j += 1
    traj[i] = (tp, td)
    sel = [0, 1, 2, 3, 5, 8, 11]
    print(f"  #{i:2d}  {lab[i]}  " + "  ".join(f"{tp[k]:+.4f}" if k < len(tp) else "   -   " for k in sel)
          + f"  | {np.mean(td):+.4f}")

print("\ngroup means (does the group ordering live in the early symbols?):")
for name, sel in (("sym 0-2", slice(0, 3)), ("sym 3-6", slice(3, 7)),
                  ("sym 7-12", slice(7, 13)), ("data", None)):
    line = f"  {name:<9}"
    for g, ps in G3.items():
        v = [np.mean(traj[p][0][sel]) if sel else np.mean(traj[p][1]) for p in ps]
        line += f"   {g}: {np.mean(v):+.4f}"
    print(line)

plt.figure(figsize=(11, 5))
col = {"A": "tab:blue", "B": "tab:orange", "C": "tab:green"}
for i in pk:
    tp, td = traj[i]
    plt.plot(range(len(tp)), tp, 'o-', ms=3, color=col[lab[i]], lw=1)
    plt.plot(range(len(tp), len(tp)+len(td)), td, '.', ms=2, color=col[lab[i]], alpha=.4)
plt.axvline(len(traj[pk[0]][0])-0.5, color='k', ls='--', lw=.8)
plt.xlabel("symbol index (preamble, then data)"); plt.ylabel("in-band tilt (linear)")
plt.title("tilt vs position in the burst - colour = radio"); plt.grid(alpha=.3)
plt.tight_layout(); plt.savefig(f"{OUT}/transient.png", dpi=115)
print(f"\nwrote {OUT}/transient.png")
