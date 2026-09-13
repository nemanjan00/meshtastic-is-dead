#!/usr/bin/env python3
"""Stage 4: per-packet sync + high-precision CFO / timing.

Why this estimator
------------------
Our reference chirp satisfies phi(Ts)=2*pi*(-BW/2*Ts + k*Ts^2/2)=0, so a
*concatenation* of reference chirps is phase continuous.  Multiplying a run of
identical received chirps by that conjugate reference therefore collapses them
into ONE continuous complex exponential, coherent over the whole run rather
than over a single symbol.

A residual sample-timing error delta biases that tone by k*delta, with k the
sweep rate -- and with opposite sign for up- and down-chirps:

    f_up = CFO + k*delta        (preamble, L symbols, long -> precise)
    f_dn = CFO - k*delta        (SFD, 2 symbols, short -> coarser)
    =>  CFO   = (f_up + f_dn)/2        delta = (f_up - f_dn)/(2k)

So the SFD is not decoration: it is exactly the leg that de-couples carrier
offset from arrival time.  No iteration, no bin quantisation.

Writes out/sync.json
"""
import numpy as np, os, sys, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

N = 2**SF
K = (BW*BW)/(2**SF)          # sweep rate, Hz/s
raw, fs_raw = S.open_capture()
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)


def edge(y):
    sm = np.convolve(np.abs(y)**2, np.ones(64)/64, mode='same')
    db = 10*np.log10(sm + 1e-9)
    lo, hi = np.percentile(db, 5), np.percentile(db, 95)
    idx = np.flatnonzero(db > lo + 0.5*(hi-lo))
    return int(idx[0]) if len(idx) else 0


def score(y, off, nsearch=8, skip=1):
    acc = 0.0
    for k in range(nsearch):
        X = sym_fft(y, off + (skip+k)*NSYM)
        if X is None: return acc
        acc += np.abs(fold(X)).max()
    return acc


def align(y, s0):
    b = max(range(s0, s0+NSYM, 2), key=lambda o: score(y, o))
    return max(range(b-2, b+3), key=lambda o: score(y, o))


def wrapb(v): return ((v + N//2) % N) - N//2


def classify(y, off, nmax):
    cls, bu, bd = [], [], []
    for k in range(nmax):
        Xu = sym_fft(y, off+k*NSYM, up=True)
        if Xu is None: break
        au, ad = np.abs(fold(Xu)), np.abs(fold(sym_fft(y, off+k*NSYM, up=False)))
        cls.append('u' if au.max() > ad.max() else 'd')
        bu.append(int(au.argmax())); bd.append(int(ad.argmax()))
    return cls, bu, bd


def tone_freq(w, fs):
    """Single-tone frequency: FFT peak -> parabolic interp -> LS phase-slope."""
    n = len(w)
    W = np.abs(np.fft.fft(w*np.hanning(n)))
    k = int(W.argmax())
    a, b, c = W[(k-1) % n], W[k], W[(k+1) % n]
    dk = 0.5*(a-c)/(a-2*b+c+1e-30)
    f0 = ((k+dk+n/2) % n - n/2)*fs/n
    t = np.arange(n)/fs
    ph = np.unwrap(np.angle(w*np.exp(-2j*np.pi*f0*t)))
    sl = np.linalg.lstsq(np.vstack([t, np.ones(n)]).T, ph, rcond=None)[0][0]
    return f0 + sl/(2*np.pi)


def coh_tone(y, off, k0, nsym, up):
    """Coherent dechirp of `nsym` consecutive identical chirps -> tone freq."""
    w = y[off+k0*NSYM: off+(k0+nsym)*NSYM].astype(np.complex128)
    if len(w) < nsym*NSYM: return None
    ref = np.conj(np.tile(chirp(NSYM, SF, BW, FS, up=up), nsym)).astype(np.complex128)
    return tone_freq(w*ref, FS)


rows = []
for i, (a, b) in enumerate(bursts):
    x = S.iq(raw, max(0, a-PAD), b+PAD)
    y = to_bb(x)
    off = align(y, edge(y))
    nmax = (len(y)-off)//NSYM
    cls, bu, bd = classify(y, off, nmax)

    head = [bu[k] for k in range(min(10, len(cls))) if cls[k] == 'u']
    if not head:
        print(f"#{i}: no upchirps"); continue
    bref = int(np.bincount(head).argmax())

    pre = 0
    while pre < len(cls) and cls[pre] == 'u' and abs(wrapb(bu[pre]-bref)) <= 1:
        pre += 1
    sfd = next((k for k in range(pre, min(pre+6, len(cls))) if cls[k] == 'd'), None)
    if pre < 8 or sfd is None:
        print(f"#{i}: sync failed (pre={pre}, sfd={sfd})"); continue

    # --- CFO / timing, with timing repair ------------------------------------
    # CFO = (f_up+f_dn)/2 is unbiased for ANY delta, but both dechirps must stay
    # clean single tones: a timing error leaves a delta-long sliver of the
    # symbol on the far side of the chirp wrap, at ~BW away, which perturbs the
    # phase fit.  delta = (f_up-f_dn)/(2K) is itself a fine timing estimate, so
    # feed it back into the window and re-measure until the overlap is good.
    L = min(pre-2, 12)
    f_up = f_dn = None
    seen = set()
    for _ in range(12):
        fu = coh_tone(y, off, 1,   L,   up=True)
        fd = coh_tone(y, off, sfd, 2,   up=False)
        if fu is None or fd is None:
            break
        f_up, f_dn = fu, fd
        d = 0.5*(fu - fd)/K                       # seconds
        shift = int(round(d*FS))
        if abs(d) < 2e-6 or shift == 0:
            break
        o2 = off - shift
        if o2 < 0 or o2 + (sfd+3)*NSYM > len(y) or o2 in seen:
            break                                  # out of range, or oscillating
        seen.add(off); off = o2
    if f_up is None or f_dn is None:
        print(f"#{i}: short"); continue

    cfo   = 0.5*(f_up + f_dn)
    delta = 0.5*(f_up - f_dn)/K

    Xp  = np.abs(fold(sym_fft(y, off+2*NSYM)))
    snr = 10*np.log10(Xp.max()**2/np.median(Xp)**2/N)

    rows.append(dict(i=i, t=float(a/fs_raw), off=int(off), pre=int(pre), sfd=int(sfd),
                     nsym=int(nmax), f_up=float(f_up), f_dn=float(f_dn),
                     cfo_hz=float(cfo), delta_us=float(delta*1e6), L=int(L),
                     snr=float(snr), start_raw=int(max(0, a-PAD))))
    print(f"#{i:2d} t={a/fs_raw:7.3f}s pre={pre:2d} sfd={sfd:2d} nsym={nmax:3d} "
          f"f_up={f_up:+9.1f} f_dn={f_dn:+9.1f} | CFO={cfo:+9.2f} Hz "
          f"tau={delta*1e6:+7.2f} us | SNR={snr:5.1f} dB")

json.dump(rows, open(f"{OUT}/sync.json", "w"), indent=2)
print(f"\n{len(rows)}/{len(bursts)} synced -> out/sync.json")
