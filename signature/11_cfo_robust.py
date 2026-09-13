#!/usr/bin/env python3
"""Stage 11: robust CFO.

Stage 10 showed the carrier is flat to ~3 Hz across the preamble, so the
180-260 Hz disagreement stage 9 saw on #7/#9 was the long coherent block being
pulled (phase unwrap over 12 symbols), not the transmitter moving.  Estimate
each symbol separately and take the median instead -- same precision from the
averaging, but immune to a single bad symbol.

    f_up = median_k f(preamble symbol k)       = CFO + K*delta
    f_dn = median_k f(SFD symbol k)            = CFO - K*delta
    CFO  = (f_up + f_dn)/2
"""
import numpy as np, os, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

raw, fs_raw = S.open_capture()
sync = json.load(open(f"{HERE}/out/sync.json"))
bursts = np.load(f"{HERE}/out/bursts.npy")
PAD = int(0.004*fs_raw)
rup = np.conj(chirp(NSYM, SF, BW, FS, up=True))
rdn = np.conj(chirp(NSYM, SF, BW, FS, up=False))


def tone_freq(w, fs):
    n = len(w); W = np.abs(np.fft.fft(w*np.hanning(n))); k = int(W.argmax())
    a, b, c = W[(k-1) % n], W[k], W[(k+1) % n]
    dk = 0.5*(a-c)/(a-2*b+c+1e-30)
    f0 = ((k+dk+n/2) % n - n/2)*fs/n
    t = np.arange(n)/fs
    ph = np.unwrap(np.angle(w*np.exp(-2j*np.pi*f0*t)))
    return f0 + np.linalg.lstsq(np.vstack([t, np.ones(n)]).T, ph, rcond=None)[0][0]/(2*np.pi)


rows = []
for r in sync:
    a, b = bursts[r["i"]]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre, sfd = r["off"], r["pre"], r["sfd"]
    fu = [tone_freq(y[off+k*NSYM: off+(k+1)*NSYM]*rup, FS) for k in range(2, pre-1)]
    fd = [tone_freq(y[off+k*NSYM: off+(k+1)*NSYM]*rdn, FS) for k in (sfd, sfd+1)]
    fu, fd = np.array(fu), np.array(fd)
    cfo = 0.5*(np.median(fu) + np.median(fd))
    sem = fu.std(ddof=1)/np.sqrt(len(fu))
    rows.append(dict(i=r["i"], t=r["t"], snr=r["snr"], cfo=float(cfo),
                     sem_up=float(sem), spread_dn=float(abs(fd[0]-fd[1]))))
    print(f"#{r['i']:2d} t={r['t']:7.3f}s snr={r['snr']:5.1f}  "
          f"f_up={np.median(fu):+9.2f} (sem {sem:4.2f}, n={len(fu)})  "
          f"f_dn={np.median(fd):+9.2f} (spread {abs(fd[0]-fd[1]):4.2f})  CFO={cfo:+9.2f} Hz")

c = np.array([r["cfo"] for r in rows]); ids = np.array([r["i"] for r in rows])
t = np.array([r["t"] for r in rows])
sig = float(np.median([r["sem_up"] for r in rows]))
print(f"\nper-packet CFO precision ~ {sig:.2f} Hz   |   observed spread {c.std():.2f} Hz")

print("\nCFO sorted:")
s = np.argsort(c)
for a_, b_ in zip(s[:-1], s[1:]):
    print(f"  #{ids[a_]:2d} t={t[a_]:7.3f}  {c[a_]:+9.2f}")
    if c[b_]-c[a_] > 10: print(f"        ---- gap {c[b_]-c[a_]:.1f} Hz ----")
print(f"  #{ids[s[-1]]:2d} t={t[s[-1]]:7.3f}  {c[s[-1]]:+9.2f}")

# linear drift fit -- one radio warming up would show a smooth trend
A = np.vstack([t, np.ones(len(t))]).T
sl, ic = np.linalg.lstsq(A, c, rcond=None)[0]
res = c - (sl*t+ic)
print(f"\nlinear-in-time fit: {sl:+.3f} Hz/s, residual rms {res.std():.2f} Hz "
      f"(vs raw spread {c.std():.2f} Hz)")
for j in np.argsort(t):
    print(f"  #{ids[j]:2d} t={t[j]:7.3f}  cfo={c[j]:+9.2f}  resid={res[j]:+7.2f}")
json.dump(rows, open(f"{HERE}/out/cfo_robust.json", "w"), indent=2)
