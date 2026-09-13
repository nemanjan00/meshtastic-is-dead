#!/usr/bin/env python3
"""Stage 30: get the data-symbol roll convention right.

Stage 29's data-symbol H disagrees with the preamble H by ~0.05 dB, way past
noise -- so the cyclic shift is being undone in the wrong direction, or the
peak bin is not the shift I think it is.  Test every convention against ground
truth: the preamble H, which we trust.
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

i = 15
a, b = bursts[i]
y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]


def corr(s0, cfo=c):
    tg = (s0+np.arange(NSYM))/FS
    return y[s0:s0+NSYM]*np.exp(-2j*np.pi*cfo*tg)


acc, n, bref = np.zeros(NSYM, complex), 0, None
for k in range(1, pre-1):
    w = corr(off+k*NSYM)
    if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
    acc += w*np.conj(ref); n += 1
hp = acc/n


def smag(h):
    m = 20*np.log10(np.abs(h[G:-G])); m -= m.mean()
    return np.convolve(m, ker, mode='valid')


mp = smag(hp)
print(f"packet #{i}: preamble bin bref={bref}, {n} preamble symbols\n")

# --- per data symbol, scan EVERY circular shift and see which one lines up ---
start = off + (sfd+2)*NSYM + NSYM//4
print("  sym   peak bin   s=(bin-bref)%N   best shift found   s*OSR   -s*OSR   (N-s)*OSR")
rows = []
for j in range(6):
    s0 = start + j*NSYM
    if s0+NSYM > len(y): break
    w = corr(s0)
    m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
    bin_ = int(m.argmax()); s = (bin_-bref) % N

    # brute force: which circular shift of w best reproduces the preamble H?
    best, bsh = 1e9, None
    for sh in range(0, NSYM):
        h = np.roll(w, sh)*np.conj(ref)
        d = float(np.std(smag(h)-mp))
        if d < best: best, bsh = d, sh
    def dev(sh): return float(np.std(smag(np.roll(w, sh)*np.conj(ref))-mp))
    rows.append((s, bsh))
    print(f"  {j:3d}   {bin_:6d}     {s:6d}          {bsh:6d} ({best:.4f})   "
          f"{dev(s*OSR):.4f}  {dev((-s*OSR) % NSYM):.4f}  {dev(((N-s)*OSR) % NSYM):.4f}")

print("\n  relation between the measured symbol value s and the shift that works:")
for s, bsh in rows:
    print(f"    s={s:4d}  best_shift={bsh:5d}   best/OSR={bsh/OSR:7.1f}   "
          f"(N-s)={N-s:4d}   (N-s)*OSR={((N-s)*OSR) % NSYM:5d}")
