#!/usr/bin/env python3
"""Stage 31: is the data-symbol estimate noise-limited or systematically off?

If noise-limited, |H_data - H_pre| falls as 1/sqrt(n_data) and H_data's own
even/odd split matches it.  If systematic, it plateaus and the even/odd halves
agree with each other while both disagree with the preamble.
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


def smag(h):
    m = 20*np.log10(np.abs(h[G:-G])); m -= m.mean()
    return np.convolve(m, ker, mode='valid')


for i in (15, 9, 12):
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]

    def corr(s0):
        return y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)

    acc, n, bref = np.zeros(NSYM, complex), 0, None
    pres = []
    for k in range(1, pre-1):
        w = corr(off+k*NSYM)
        if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
        h = w*np.conj(ref); pres.append(h); acc += h; n += 1
    hp = acc/n
    mp = smag(hp)

    start = off + (sfd+2)*NSYM + NSYM//4
    ds = []
    j = 0
    while start+(j+1)*NSYM <= len(y):
        w = corr(start+j*NSYM)
        m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
        if m.max()/m.mean() >= 3.0:
            s = (int(m.argmax())-bref) % N
            h = np.roll(w, s*OSR)*np.conj(ref)
            ds.append(h*np.exp(-1j*np.angle(np.vdot(hp, h))))
        j += 1
    ds = np.array(ds)

    print(f"\npacket #{i}: {n} preamble, {len(ds)} data symbols")
    print("   n_data   |H_data - H_pre|    expected if noise-limited")
    for nd in (5, 10, 20, len(ds)):
        if nd > len(ds): break
        hd = ds[:nd].mean(axis=0)
        d = float(np.std(smag(hd)-mp))
        # per-symbol noise from the preamble's own scatter
        per = float(np.mean([np.std(smag(h)-mp) for h in pres]))
        exp = per*np.sqrt(1/nd + 1/n)
        print(f"   {nd:5d}      {d:.5f} dB          {exp:.5f} dB")

    he, ho = ds[0::2].mean(axis=0), ds[1::2].mean(axis=0)
    print(f"   data even vs data odd : {np.std(smag(he)-smag(ho))/2:.5f} dB "
          f"(self-consistency of the data estimate)")
    print(f"   data(all) vs preamble : {np.std(smag(ds.mean(axis=0))-mp):.5f} dB")
    pe, po = np.mean(pres[0::2], axis=0), np.mean(pres[1::2], axis=0)
    print(f"   pre even vs pre odd   : {np.std(smag(pe)-smag(po))/2:.5f} dB")
