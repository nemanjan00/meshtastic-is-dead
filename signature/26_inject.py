#!/usr/bin/env python3
"""Stage 26: the decisive control -- synthetic CFO injection.

Stage 25 could not settle it: the labels ARE the CFO groups, so regressing out
the CFO removes 93% of the variance by construction and proves nothing either
way.

So do it directly.  Take each real packet, multiply by exp(+2j*pi*30*t) -- a
pure carrier shift of exactly the between-group separation, changing NOTHING
else about the hardware, channel, or noise -- and push it through the same
estimator.  If the pipeline is self-consistent the measured CFO rises by 30 Hz
and the measured response is unchanged.  Whatever response change DOES appear
is precisely the artifact that a 30 Hz group separation can manufacture.

Compare that to the real between-radio distance (0.040 dB).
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
rup = np.conj(chirp(NSYM, SF, BW, FS, up=True))
rdn = np.conj(chirp(NSYM, SF, BW, FS, up=False))


def tone_freq(w, fs):
    n = len(w); Wf = np.abs(np.fft.fft(w*np.hanning(n))); k = int(Wf.argmax())
    a, b, c = Wf[(k-1) % n], Wf[k], Wf[(k+1) % n]
    dk = 0.5*(a-c)/(a-2*b+c+1e-30)
    f0 = ((k+dk+n/2) % n - n/2)*fs/n
    t = np.arange(n)/fs
    ph = np.unwrap(np.angle(w*np.exp(-2j*np.pi*f0*t)))
    return f0 + np.linalg.lstsq(np.vstack([t, np.ones(n)]).T, ph, rcond=None)[0][0]/(2*np.pi)


def estimate(y, off, pre, sfd):
    """the stage-11 estimator, verbatim"""
    fu = [tone_freq(y[off+k*NSYM:off+(k+1)*NSYM]*rup, FS) for k in range(2, pre-1)]
    def dsc(k):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        m = np.abs(fold(np.fft.fft(seg*rdn)))
        return float(m.max()/m.mean()), tone_freq(seg*rdn, FS)
    cand = [(k,)+dsc(k) for k in range(max(0, sfd-2), sfd+3)]
    best = max(c[1] for c in cand)
    good = [c for c in cand if c[1] > 0.6*best]
    if len(good) > 2:
        o = np.argsort([-c[1] for c in good])[:2]
        good = [good[j] for j in sorted(o)]
    return 0.5*(np.median(fu) + np.median([c[2] for c in good]))


def response(y, off, pre, cfo):
    acc, n = np.zeros(NSYM, complex), 0
    for k in range(1, pre-1):
        seg = y[off+k*NSYM:off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off+k*NSYM+np.arange(NSYM))/FS
        acc += seg*np.conj(np.conj(rup))*np.exp(-2j*np.pi*cfo*tg); n += 1
    h = acc/max(n, 1)
    m = 20*np.log10(np.abs(h[G:-G])); m -= m.mean()
    return np.convolve(m, np.ones(W)/W, mode='valid')


PK = [13, 15, 8, 10, 12, 14, 3, 5, 9, 11]
SHIFT = 30.0
print(f"injecting a pure +{SHIFT:.0f} Hz carrier shift (= the between-group separation)\n")
print("  pkt   CFO before    CFO after   recovered   error     response shift [dB]")
shifts = []
for i in PK:
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    r = sync[i]; off, pre, sfd = r["off"], r["pre"], r["sfd"]
    c0 = estimate(y, off, pre, sfd)
    h0 = response(y, off, pre, c0)

    y2 = y*np.exp(2j*np.pi*SHIFT*np.arange(len(y))/FS).astype(np.complex64)
    c1 = estimate(y2, off, pre, sfd)
    h1 = response(y2, off, pre, c1)

    ds = float(np.sqrt(np.mean((h1-h0)**2)))
    shifts.append(ds)
    print(f"  #{i:2d}  {c0:10.2f}  {c1:10.2f}  {c1-c0:9.2f}  {c1-c0-SHIFT:+7.2f}   {ds:12.5f}")

m = float(np.mean(shifts))
print(f"\n  mean response shift from a {SHIFT:.0f} Hz carrier change: {m:.5f} dB")
print(f"  real between-radio distance:                    0.0399 dB")
print(f"  real same-radio distance:                       0.0247 dB")
print(f"\n  artifact accounts for {100*m/0.0399:.1f}% of the between-radio distance")
print("  -> " + ("the group separation could be a CFO artifact"
                 if m > 0.5*0.0399 else
                 "the CFO route CANNOT manufacture the observed separation"))
