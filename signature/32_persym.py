#!/usr/bin/env python3
"""Stage 32: which data symbols go bad, and why?"""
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

i = 15
a, b = bursts[i]
y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
r = sync[i]; off, pre, sfd, c = r["off"], r["pre"], r["sfd"], cfor[i]
print(f"packet #{i}: window {len(y)} samples = {len(y)/NSYM:.2f} symbols, "
      f"burst dur {(b-a)/fs_raw*1e3:.0f} ms = {(b-a)/fs_raw/TS:.1f} symbols")
corr = lambda s0: y[s0:s0+NSYM]*np.exp(-2j*np.pi*c*(s0+np.arange(NSYM))/FS)

acc, n, bref = np.zeros(NSYM, complex), 0, None
for k in range(1, pre-1):
    w = corr(off+k*NSYM)
    if bref is None: bref = int(np.abs(fold(np.fft.fft(w*np.conj(ref)))).argmax())
    acc += w*np.conj(ref); n += 1
hp = acc/n; mp = smag(hp)

start = off + (sfd+2)*NSYM + NSYM//4
print("\n  j   sym#   peak/mean   s     |h| rel   dev from H_pre   phase[rad]")
j = 0
while start+(j+1)*NSYM <= len(y):
    s0 = start+j*NSYM
    w = corr(s0)
    m = np.abs(fold(np.fft.fft(w*np.conj(ref))))
    q = float(m.max()/m.mean()); s = (int(m.argmax())-bref) % N
    h = np.roll(w, s*OSR)*np.conj(ref)
    ph = np.angle(np.vdot(hp, h))
    dev = float(np.std(smag(h*np.exp(-1j*ph))-mp))
    amp = float(np.abs(h[G:-G]).mean()/np.abs(hp[G:-G]).mean())
    flag = "  <-- weak" if amp < 0.8 else ""
    print(f"  {j:3d}  {(s0-off)/NSYM:6.2f}   {q:8.1f}  {s:4d}   {amp:6.3f}   "
          f"{dev:8.4f}      {ph:+6.2f}{flag}")
    j += 1
