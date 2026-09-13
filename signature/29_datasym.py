#!/usr/bin/env python3
"""Stage 29: use the DATA symbols, not just the preamble.

The magnitude measurement is thermal-noise limited (stage 28), so the floor
falls as 1/sqrt(N) in the number of coherently averaged symbols.  We were using
13 preamble symbols and discarding 40-130 data symbols.

A LoRa data symbol of value s is the base upchirp cyclically time-shifted by s
chips:  x_s[n] = x_0[(n + s*OSR) mod NSYM].  So with

    rolled[m] = x_s[(m - s*OSR) mod NSYM] = x_0[m]

rolling the received symbol by +s*OSR samples puts its samples back into
*frequency* order, after which the ordinary dechirp recovers H(f) exactly as
for a preamble symbol.  s comes from the folded dechirp peak, taken RELATIVE to
the preamble's own peak bin so the common CFO/timing offset cancels.

Two details:
  * data starts 2.25 symbols after the SFD, so the grid is offset by NSYM/4
  * each symbol carries its own constant phase (CPM continuity plus the wrap),
    so every H_k is de-rotated against the preamble estimate before summing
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
ref = chirp(NSYM, SF, BW, FS, up=True)
ker = np.ones(W)/W


def load(i):
    a, b = bursts[i]
    return to_bb(S.iq(raw, max(0, a-PAD), b+PAD))


def preamble_H(y, off, pre, cfo):
    acc, n, bref = np.zeros(NSYM, complex), 0, None
    for k in range(1, pre-1):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        w = seg*np.exp(-2j*np.pi*cfo*tg)
        if bref is None:
            bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
        acc += w*np.conj(ref); n += 1
    return acc/max(n, 1), n, bref


def data_H(y, off, pre, sfd, cfo, bref, Href, qmin=3.0):
    """Coherently accumulate every usable data symbol.

    The gate that matters is AMPLITUDE, not dechirp quality.  The analysis
    window runs a little past the end of the packet, so the last one or two
    "data symbols" are mostly noise -- and they still score peak/mean ~13 and
    ~4, sailing through a qmin of 3.  Their |H| lands 0.9-6.7 dB off, and two
    such symbols out of forty are enough to double the error of the whole
    average.  Genuine symbols sit at |h| within a few percent of the preamble.
    """
    aref = float(np.abs(Href[G:-G]).mean())
    start = off + (sfd+2)*NSYM + NSYM//4          # data begins 2.25 symbols after SFD
    acc, used, rej = np.zeros(NSYM, complex), 0, 0
    j = 0
    while start + (j+1)*NSYM <= len(y):
        s0 = start + j*NSYM
        seg = y[s0:s0+NSYM]
        tg = (s0+np.arange(NSYM))/FS
        w = seg*np.exp(-2j*np.pi*cfo*tg)
        m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
        q = m.max()/m.mean()
        s = (int(m.argmax()) - bref) % N            # symbol value, common offset removed
        h = np.roll(w, s*OSR)*np.conj(ref)          # back into frequency order
        amp = float(np.abs(h[G:-G]).mean())/aref
        if q < qmin or not (0.70 < amp < 1.45):     # past packet end, weak, or collided
            rej += 1; j += 1; continue
        ph = np.angle(np.vdot(Href, h))             # de-rotate against the preamble
        acc += h*np.exp(-1j*ph); used += 1
        j += 1
    return acc/max(used, 1), used, rej


def smag(h):
    m = 20*np.log10(np.abs(h[G:-G])); m -= m.mean()
    return np.convolve(m, ker, mode='valid')


G3 = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G3.items() for p in ps}
pk = sorted(lab)

print("  pkt  pre-syms  data-syms  rej   |H_data - H_pre|   pre-noise   combined-noise")
Fpre, Fall, noise_pre, noise_all = {}, {}, {}, {}
for i in pk:
    y = load(i); r = sync[i]
    off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]
    hp, npre, bref = preamble_H(y, off, pre, c)
    hd, nd, rej = data_H(y, off, pre, sfd, c, bref, hp)
    agree = float(np.std(smag(hd)-smag(hp)))

    # combine, weighting by symbol count
    hall = (hp*npre + hd*nd)/(npre+nd)
    Fpre[i], Fall[i] = smag(hp), smag(hall)

    # split-half noise for each estimator
    def half_noise(fn, *a):
        A, B = fn(*a, 0), fn(*a, 1)
        return float(np.std(smag(A)-smag(B))/2.0)

    def pre_half(off, pre, c, which):
        ks = list(range(1, pre-1)); h = len(ks)//2
        kk = ks[:h] if which == 0 else ks[h:]
        acc, n = np.zeros(NSYM, complex), 0
        for k in kk:
            seg = y[off+k*NSYM:off+(k+1)*NSYM]
            tg = (off+k*NSYM+np.arange(NSYM))/FS
            acc += seg*np.exp(-2j*np.pi*c*tg)*np.conj(ref); n += 1
        return acc/max(n, 1)

    def all_half(off, pre, sfd, c, which):
        hp2 = pre_half(off, pre, c, which)
        start = off + (sfd+2)*NSYM + NSYM//4
        acc, n, j = np.zeros(NSYM, complex), 0, which
        while start + (j+1)*NSYM <= len(y):
            s0 = start + j*NSYM; seg = y[s0:s0+NSYM]
            tg = (s0+np.arange(NSYM))/FS
            w = seg*np.exp(-2j*np.pi*c*tg)
            m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
            s = (int(m.argmax())-bref) % N
            h = np.roll(w, s*OSR)*np.conj(ref)
            amp = float(np.abs(h[G:-G]).mean())/float(np.abs(hp[G:-G]).mean())
            if m.max()/m.mean() >= 3.0 and 0.70 < amp < 1.45:
                acc += h*np.exp(-1j*np.angle(np.vdot(hp, h))); n += 1
            j += 2
        return (hp2*(npre//2) + acc*n)/max(npre//2 + n, 1)

    noise_pre[i] = half_noise(pre_half, off, pre, c)
    noise_all[i] = half_noise(all_half, off, pre, sfd, c)
    print(f"  #{i:2d}    {npre:3d}       {nd:4d}    {rej:3d}      {agree:.5f} dB     "
          f"{noise_pre[i]:.5f}      {noise_all[i]:.5f}")

print(f"\n  mean noise: preamble only {np.mean(list(noise_pre.values())):.5f} dB   "
      f"preamble+data {np.mean(list(noise_all.values())):.5f} dB   "
      f"improvement {np.mean(list(noise_pre.values()))/np.mean(list(noise_all.values())):.2f}x")


def loo(Fv):
    hits = 0
    for p in pk:
        d = {g: float(np.sqrt(np.mean((Fv[p]-np.mean([Fv[q] for q in ps if q != p], axis=0))**2)))
             for g, ps in G3.items() if [q for q in ps if q != p]}
        hits += min(d, key=d.get) == lab[p]
    return hits


print("\n  estimator          LOO (A/B/C)   same-radio   diff-radio   margin")
for name, Fv in (("preamble only", Fpre), ("preamble + data", Fall)):
    sa = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] == lab[q]]
    di = [np.sqrt(np.mean((Fv[p]-Fv[q])**2)) for a, p in enumerate(pk) for q in pk[a+1:] if lab[p] != lab[q]]
    print(f"  {name:<18} {loo(Fv):2d}/{len(pk)}          {np.mean(sa):.4f}      "
          f"{np.mean(di):.4f}      {np.mean(di)/np.mean(sa):.2f}x")
np.savez(f"{OUT}/datasym.npz", **{f"F{p}": Fall[p] for p in pk})
