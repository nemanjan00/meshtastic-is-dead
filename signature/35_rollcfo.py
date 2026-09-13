#!/usr/bin/env python3
"""Stage 35: does the ROLL immunise the data symbols against CFO error?

Mechanism: a residual CFO error df leaves exp(j*2*pi*df*t_local) across each
symbol.  For preamble symbols that ramp is IDENTICAL every symbol, so it
accumulates coherently and distorts |H| -- the stage-11/24 mechanism, measured
at 0.010 dB per Hz.  For a data symbol the ramp gets circularly shifted by
s*OSR, and s is essentially random per symbol, so across 40 symbols the
distortion averages away.

If that is right then:
  * the data-only estimate is much LESS sensitive to CFO error than the preamble
  * and the preamble-only classification, which tracks CFO groups, is that
    artifact rather than a hardware signature

Measure the sensitivity of each estimator to injected CFO error.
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

PK = [13, 15, 8, 10, 12, 14, 3, 5, 9, 11]


def estimates(i, dcfo):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd = r["off"], r["pre"], r["sfd"]
    c = cfor[i] + dcfo
    corr = lambda s0: y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)
    acc, n, bref = np.zeros(NSYM, complex), 0, None
    for k in range(1, pre-1):
        w = corr(off+k*NSYM)
        if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
        acc += w*np.conj(ref); n += 1
    hp = acc/n
    aref = float(np.abs(hp[G:-G]).mean())
    start = off + (sfd+2)*NSYM + NSYM//4
    dacc, nd, j = np.zeros(NSYM, complex), 0, 0
    while start+(j+1)*NSYM <= len(y):
        w = corr(start+j*NSYM)
        m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
        s = (int(m.argmax())-bref) % N
        h = np.roll(w, s*OSR)*np.conj(ref)
        if m.max()/m.mean() >= 3.0 and 0.70 < np.abs(h[G:-G]).mean()/aref < 1.45:
            dacc += h*np.exp(-1j*np.angle(np.vdot(hp, h))); nd += 1
        j += 1
    return hp, dacc/max(nd, 1)


print("  sensitivity of each estimator to injected CFO error [dB per test]")
print("  dcfo[Hz]   preamble-only shift   data-only shift   ratio")
base = {i: estimates(i, 0.0) for i in PK}
for d in (1, 2, 5, 10, 20, 30):
    sp, sd = [], []
    for i in PK:
        hp, hd = estimates(i, d)
        sp.append(np.sqrt(np.mean((smag(hp)-smag(base[i][0]))**2)))
        sd.append(np.sqrt(np.mean((smag(hd)-smag(base[i][1]))**2)))
    print(f"  {d:6d}      {np.mean(sp):.5f} dB          {np.mean(sd):.5f} dB     "
          f"{np.mean(sp)/max(np.mean(sd),1e-9):6.1f}x")

print("\n  per-Hz sensitivity:")
hp1, hd1 = zip(*[estimates(i, 1.0) for i in PK])
p1 = np.mean([np.sqrt(np.mean((smag(hp1[k])-smag(base[i][0]))**2)) for k, i in enumerate(PK)])
d1 = np.mean([np.sqrt(np.mean((smag(hd1[k])-smag(base[i][1]))**2)) for k, i in enumerate(PK)])
print(f"    preamble {p1:.5f} dB/Hz    data {d1:.5f} dB/Hz")
print(f"\n  CFO uncertainty 1.77 Hz  ->  preamble artifact {1.77*p1:.4f} dB, "
      f"data artifact {1.77*d1:.4f} dB")
print(f"  observed between-radio distance (preamble) 0.0399 dB, (data) ~equal to same-radio")
