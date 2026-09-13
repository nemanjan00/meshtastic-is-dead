#!/usr/bin/env python3
"""Stage 27: does the classification depend on how H(f) is normalised?

Three normalisations were in use (RMS in stage 5, geometric mean in the
classifier's smag(), arithmetic mean in the plots).  They differ only at second
order in the ripple, but |H| also carries an SNR-dependent noise bias:

    E[|H|^2] = |H_true|^2 + sigma^2          magnitude biased HIGH
    E[log|H|] < log E[|H|]                   log biased LOW (Jensen)

Both depend on the packet's SNR, so if the radios differ in SNR the bias alone
could shape the response.  Groups here are 19.1-20.8 dB, close but not equal.

sigma^2 is measured, not assumed: split the preamble, and since each half has
twice the variance of the full average, Var(H_A - H_B) = 4 sigma^2.

Variants compared, all feeding the SAME leave-one-out classifier:
  geo   20log10|H| - mean          (current)
  ari   |H| / mean|H|
  rms   |H| / sqrt(mean|H|^2)
  deb   sqrt(max(|H|^2 - sigma^2, 0)) / mean   -- noise-debiased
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
snr = {r["i"]: r["snr"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw); G, W = 24, 33
ref = chirp(NSYM, SF, BW, FS, up=True)
ker = np.ones(W)/W

G3 = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G3.items() for p in ps}
pk = sorted(lab)


def raw_H(i, ks=None):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, cfo = r["off"], r["pre"], cfor[i]
    kk = ks if ks is not None else range(1, pre-1)
    acc, n = np.zeros(NSYM, complex), 0
    for k in kk:
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg); n += 1
    return acc/max(n, 1)


H, S2 = {}, {}
for i in pk:
    r = sync[i]; ks = list(range(1, r["pre"]-1)); h = len(ks)//2
    H[i] = raw_H(i)
    d = raw_H(i, ks[:h]) - raw_H(i, ks[h:])
    S2[i] = float(np.mean(np.abs(d[G:-G])**2)/4.0)      # noise power on the full average


def feat(i, mode):
    h = H[i][G:-G]
    a = np.abs(h)
    if mode == "geo":
        m = 20*np.log10(a); m -= m.mean()
    elif mode == "ari":
        m = a/a.mean(); m = 20*np.log10(m)
    elif mode == "rms":
        m = a/np.sqrt(np.mean(a**2)); m = 20*np.log10(m)
    elif mode == "deb":
        p = np.maximum(a**2 - S2[i], 1e-12)
        m = np.sqrt(p); m = 20*np.log10(m/m.mean())
    return np.convolve(m, ker, mode='valid')


def loo(Fv):
    hits = 0
    for p in pk:
        d = {}
        for g, ps in G3.items():
            rest = [q for q in ps if q != p]
            if not rest: continue
            d[g] = float(np.sqrt(np.mean((Fv[p]-np.mean([Fv[q] for q in rest], axis=0))**2)))
        hits += min(d, key=d.get) == lab[p]
    return hits


print("  per-packet noise power sigma^2 on |H| (and equivalent dB):")
for i in pk:
    print(f"    #{i:2d} snr={snr[i]:5.1f} dB   sigma={np.sqrt(S2[i]):.5f}   "
          f"=> {20*np.log10(1+np.sqrt(S2[i])/np.abs(H[i][G:-G]).mean()):.4f} dB bias")

print("\n  normalisation      LOO accuracy (A/B/C)   same-radio   diff-radio   ratio")
for mode in ("geo", "ari", "rms", "deb"):
    Fv = {i: feat(i, mode) for i in pk}
    sa = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk)
          for q in pk[a+1:] if lab[p] == lab[q]]
    di = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk)
          for q in pk[a+1:] if lab[p] != lab[q]]
    print(f"  {mode:<18} {loo(Fv):2d}/{len(pk)}                {np.mean(sa):.4f}      "
          f"{np.mean(di):.4f}      {np.mean(di)/np.mean(sa):.2f}x")

print("\n  max pairwise difference between normalisations (same packet):")
for a, m1 in enumerate(("geo", "ari", "rms", "deb")):
    for m2 in ("geo", "ari", "rms", "deb")[a+1:]:
        d = max(np.sqrt(np.mean((feat(i, m1)-feat(i, m2))**2)) for i in pk)
        print(f"    {m1} vs {m2}: {d:.5f} dB")
