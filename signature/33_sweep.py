#!/usr/bin/env python3
"""Stage 33: lowering the noise 1.79x made classification WORSE (9/10 -> 7/10).

A stable per-device signature should separate BETTER as noise falls.  It did
not, which points at one of:
  (a) the 9/10 was partly luck at n=10
  (b) the smoothing width W=33 (picked by eye) is now wrong for the lower noise
  (c) the signature is not stationary within a packet, so extra symbols dilute it

Sweep W for both estimators and permutation-test every result.
"""
import numpy as np, os, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *
rng = np.random.default_rng(7)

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

Hpre, Hall, Hdat = {}, {}, {}
for i in pk:
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]
    corr = lambda s0: y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)
    acc, n, bref = np.zeros(NSYM, complex), 0, None
    for k in range(1, pre-1):
        w = corr(off+k*NSYM)
        if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
        acc += w*np.conj(ref); n += 1
    hp = acc/n; Hpre[i] = hp
    aref = float(np.abs(hp[G:-G]).mean())
    start = off + (sfd+2)*NSYM + NSYM//4
    dacc, nd, j = np.zeros(NSYM, complex), 0, 0
    while start+(j+1)*NSYM <= len(y):
        w = corr(start+j*NSYM)
        m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
        s = (int(m.argmax())-bref) % N
        h = np.roll(w, s*OSR)*np.conj(ref)
        amp = float(np.abs(h[G:-G]).mean())/aref
        if m.max()/m.mean() >= 3.0 and 0.70 < amp < 1.45:
            dacc += h*np.exp(-1j*np.angle(np.vdot(hp, h))); nd += 1
        j += 1
    hd = dacc/max(nd, 1)                      # dacc is a SUM; this is the mean
    Hdat[i] = hd
    Hall[i] = (hp*n + dacc)/(n+nd)            # weight each by its symbol count


def feats(H, W):
    ker = np.ones(W)/W
    out = {}
    for i in pk:
        m = 20*np.log10(np.abs(H[i][G:-G])); m -= m.mean()
        out[i] = np.convolve(m, ker, mode='valid')
    return out


def loo(Fv, lb):
    gg = {}
    for p in pk: gg.setdefault(lb[p], []).append(p)
    h = 0
    for p in pk:
        d = {g: float(np.sqrt(np.mean((Fv[p]-np.mean([Fv[q] for q in ps if q != p], axis=0))**2)))
             for g, ps in gg.items() if [q for q in ps if q != p]}
        h += min(d, key=d.get) == lb[p]
    return h


def permp(Fv, obs, NP=4000):
    sizes = [len(v) for v in G3.values()]; names = list(G3)
    cnt = 0
    for _ in range(NP):
        perm = rng.permutation(pk); lb = {}; k = 0
        for g, nn in zip(names, sizes):
            for p in perm[k:k+nn]: lb[p] = g
            k += nn
        cnt += loo(Fv, lb) >= obs
    return cnt/NP


print("   W    preamble only          data only             preamble+data")
print("        LOO   margin  p        LOO   margin  p        LOO   margin  p")
for W in (5, 11, 17, 33, 65, 129, 257):
    row = f"  {W:3d}  "
    for H in (Hpre, Hdat, Hall):
        Fv = feats(H, W)
        o = loo(Fv, lab)
        sa = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] == lab[q]]
        di = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] != lab[q]]
        row += f"  {o:2d}/10  {np.mean(di)/np.mean(sa):.2f}x  {permp(Fv,o):.4f} "
    print(row)
