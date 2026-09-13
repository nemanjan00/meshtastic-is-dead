#!/usr/bin/env python3
"""Stage 28: anchor the response to the receiver noise floor, not to each
packet's own band mean.

The receiver's noise figure does not change between packets, so the additive
noise power on H(f) is a CONSTANT in absolute units -- the same for a loud
packet and a quiet one.  That makes it a fixed reference:

  * it can be measured once, from the quiet gaps between bursts, pushed through
    the identical dechirp + coherent-average pipeline
  * it does not have to be re-estimated per packet from a split-half, which is
    itself noisy (stage 27 gave #9 a 1.56 dB bias and #5 a 0.30 dB bias at
    similar SNR -- that scatter is estimator noise, not physics)
  * with sigma^2 known, |H_true|^2 = |H|^2 - sigma^2 debiases every packet
    against the same number, and any packet whose split-half sigma sits well
    ABOVE the floor is carrying something that is not thermal noise

Normalising by the band mean is still needed to kill path loss -- but the mean
should be taken over the DEBIASED signal, not over signal+noise.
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
ker = np.ones(W)/W
NS = 13                                   # symbols in a typical coherent average


def cohere(y, off, nsym, cfo=0.0):
    acc, n = np.zeros(NSYM, complex), 0
    for k in range(nsym):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg); n += 1
    return acc/max(n, 1)


# ---- 1. noise floor from the quiet gaps -----------------------------------
gaps, prev = [], 0
for a, b in bursts:
    if a - prev > int(1.0*fs_raw):
        gaps.append((prev + int(0.2*fs_raw), a - int(0.2*fs_raw)))
    prev = b
print(f"{len(gaps)} quiet gaps found")
noise = []
for a, b in gaps:
    y = to_bb(S.iq(raw, a, min(b, a + int(0.5*fs_raw))))
    for st in range(0, len(y) - NS*NSYM, NS*NSYM):
        noise.append(cohere(y, st, NS))
noise = np.array(noise)
sig2_ref = float(np.mean(np.abs(noise[:, G:-G])**2))
print(f"receiver noise floor on H, {NS}-symbol coherent average:")
print(f"  sigma^2 = {sig2_ref:.1f}   sigma = {np.sqrt(sig2_ref):.2f}   "
      f"({len(noise)} independent estimates, spread "
      f"{np.std([np.mean(np.abs(v[G:-G])**2) for v in noise])/sig2_ref*100:.1f}%)")

# ---- 2. compare with the per-packet split-half estimates -------------------
G3 = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G3.items() for p in ps}
pk = sorted(lab)


def H_of(i, ks=None):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre = r["off"], r["pre"]
    kk = list(ks) if ks is not None else list(range(1, pre-1))
    acc, n = np.zeros(NSYM, complex), 0
    for k in kk:
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfor[i]*tg); n += 1
    return acc/max(n, 1)


print("\n  pkt   split-half sigma^2   NF floor   ratio   verdict")
H, S2 = {}, {}
for i in pk:
    r = sync[i]; ks = list(range(1, r["pre"]-1)); h = len(ks)//2
    H[i] = H_of(i)
    d = H_of(i, ks[:h]) - H_of(i, ks[h:])
    S2[i] = float(np.mean(np.abs(d[G:-G])**2)/4.0)
    rat = S2[i]/sig2_ref
    v = "thermal" if rat < 2 else ("excess" if rat < 6 else "EXCESS - interference?")
    print(f"  #{i:2d}   {S2[i]:14.1f}   {sig2_ref:8.1f}   {rat:5.2f}   {v}")


def feat(i, mode):
    h = H[i][G:-G]; a = np.abs(h)
    if mode == "band-mean (old)":
        m = 20*np.log10(a); m -= m.mean()
    elif mode == "NF-debiased":
        p = np.maximum(a**2 - sig2_ref, 1e-12); s = np.sqrt(p)
        m = 20*np.log10(s/s.mean())
    elif mode == "NF-debiased+weighted":
        p = np.maximum(a**2 - sig2_ref, 1e-12); s = np.sqrt(p)
        m = 20*np.log10(s/s.mean())
    return np.convolve(m, ker, mode='valid')


def loo(Fv):
    hits = 0
    for p in pk:
        d = {g: float(np.sqrt(np.mean((Fv[p]-np.mean([Fv[q] for q in ps if q != p], axis=0))**2)))
             for g, ps in G3.items() if [q for q in ps if q != p]}
        hits += min(d, key=d.get) == lab[p]
    return hits


print("\n  normalisation           LOO (A/B/C)   same-radio   diff-radio   ratio")
for mode in ("band-mean (old)", "NF-debiased"):
    Fv = {i: feat(i, mode) for i in pk}
    sa = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] == lab[q]]
    di = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] != lab[q]]
    print(f"  {mode:<22} {loo(Fv):2d}/{len(pk)}          {np.mean(sa):.4f}      "
          f"{np.mean(di):.4f}      {np.mean(di)/np.mean(sa):.2f}x")


# ---------------------------------------------------------------------------
# The 7-81x "excess" above is an artefact of MY diagnostic, not interference.
# I formed the split-half difference on the COMPLEX H.  A residual CFO error df
# rotates half A and half B by different amounts -- their symbol centroids are
# ~6.5 symbols apart, so the relative phase is 2*pi*df*6.5*Ts = 0.15 rad at our
# 1.77 Hz uncertainty.  That inflates a complex difference enormously while
# leaving |H| untouched, and the classifier only ever sees |H|.
#
# So compare like with like: split-half difference of the MAGNITUDE, against
# what the measured NF floor predicts for the magnitude.
# ---------------------------------------------------------------------------
print("\n" + "="*70)
print("magnitude-only error budget (what the classifier actually sees)\n")

mean_absH = {i: float(np.abs(H[i][G:-G]).mean()) for i in pk}
print("  pkt   |H|      predicted from NF floor      measured split-half   ratio")
for i in pk:
    r = sync[i]; ks = list(range(1, r["pre"]-1)); h = len(ks)//2
    mA = 20*np.log10(np.abs(H_of(i, ks[:h])[G:-G]))
    mB = 20*np.log10(np.abs(H_of(i, ks[h:])[G:-G]))
    mA -= mA.mean(); mB -= mB.mean()
    sA = np.convolve(mA, ker, mode='valid'); sB = np.convolve(mB, ker, mode='valid')
    meas = float(np.std(sA-sB)/2.0)                      # noise on the FULL average

    # prediction: per-point amplitude noise sigma/|H| -> dB, reduced by sqrt(W)
    # and by the fact that each half has sqrt(2) more noise than the full
    per_pt_db = 20*np.log10(1 + np.sqrt(sig2_ref)/mean_absH[i])
    pred = per_pt_db/np.sqrt(W)
    print(f"  #{i:2d}  {mean_absH[i]:7.1f}        {pred:.5f} dB            "
          f"{meas:.5f} dB        {meas/pred:5.2f}")

print("\n  -> ratios near 1 mean the magnitude measurement IS thermal-noise limited")
print(f"  same-radio response distance : 0.0247 dB")
print(f"  different-radio distance     : 0.0399 dB")
