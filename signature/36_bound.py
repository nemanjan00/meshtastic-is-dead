#!/usr/bin/env python3
"""Stage 36: how big COULD an S21 device term be and still have escaped us?

The data-symbol estimator is CFO-immune (stage 35) and noise-limited, so it
gives a clean upper bound on any real hardware term in the in-band response.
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
N = 2**SF
ref = chirp(NSYM, SF, BW, FS, up=True); ker = np.ones(W)/W
smag = lambda h: np.convolve((lambda m: m-m.mean())(20*np.log10(np.abs(h[G:-G]))), ker, mode='valid')
G3 = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G3.items() for p in ps}
pk = sorted(lab)


def data_est(i, parity=None):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]
    corr = lambda s0: y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)
    acc, n, bref = np.zeros(NSYM, complex), 0, None
    for k in range(1, pre-1):
        w = corr(off+k*NSYM)
        if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
        acc += w*np.conj(ref); n += 1
    hp = acc/n; aref = float(np.abs(hp[G:-G]).mean())
    start = off + (sfd+2)*NSYM + NSYM//4
    dacc, nd, j = np.zeros(NSYM, complex), 0, 0
    while start+(j+1)*NSYM <= len(y):
        if parity is None or j % 2 == parity:
            w = corr(start+j*NSYM)
            m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
            s = (int(m.argmax())-bref) % N
            h = np.roll(w, s*OSR)*np.conj(ref)
            if m.max()/m.mean() >= 3.0 and 0.70 < np.abs(h[G:-G]).mean()/aref < 1.45:
                dacc += h*np.exp(-1j*np.angle(np.vdot(hp, h))); nd += 1
        j += 1
    return dacc/max(nd, 1), nd


F, noise = {}, {}
for i in pk:
    h, nd = data_est(i)
    e, _ = data_est(i, 0); o, _ = data_est(i, 1)
    F[i] = smag(h)
    noise[i] = float(np.std(smag(e)-smag(o))/2.0)     # noise on the full data average

sa = [float(np.sqrt(np.mean((F[p]-F[q])**2))) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] == lab[q]]
di = [float(np.sqrt(np.mean((F[p]-F[q])**2))) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] != lab[q]]
nz = float(np.mean(list(noise.values())))
print(f"  data-only estimator (CFO-immune, {len(pk)} packets, 3 radios)")
print(f"    measurement noise per packet     {nz:.5f} dB")
print(f"    expected distance if pure noise  {nz*np.sqrt(2):.5f} dB")
print(f"    same-radio pairs    n={len(sa):2d}     {np.mean(sa):.5f} +- {np.std(sa)/np.sqrt(len(sa)):.5f} dB")
print(f"    different-radio     n={len(di):2d}     {np.mean(di):.5f} +- {np.std(di)/np.sqrt(len(di)):.5f} dB")

excess = np.mean(di)**2 - np.mean(sa)**2
se = 2*np.sqrt((np.mean(di)*np.std(di)/np.sqrt(len(di)))**2 + (np.mean(sa)*np.std(sa)/np.sqrt(len(sa)))**2)
print(f"\n    excess variance (diff^2 - same^2) = {excess:+.3e} +- {se:.1e}")
hi = excess + 1.64*se
print(f"    device term:  point estimate "
      f"{np.sqrt(max(excess,0)):.5f} dB,  95% upper bound {np.sqrt(max(hi,0)):.5f} dB")
print(f"\n  for scale: CFO separates the same radios at 27-43 Hz on a 1.77 Hz floor "
      f"= 15-24 sigma")
