#!/usr/bin/env python3
"""Stage 10: per-symbol frequency trajectory through the preamble.

Stage 9 found that two packets disagree by 180-260 Hz between the first and
second half of their preamble, while the rest agree to ~1 Hz.  Either the
transmitter's carrier is actually moving during the burst (PLL/TCXO settling
after PA turn-on -- a genuinely good, channel-invariant fingerprint), or the
estimator is being pulled by something.  Resolve it by estimating the frequency
of every preamble symbol separately and looking at the shape.
"""
import numpy as np, os, sys, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)
ref = chirp(NSYM, SF, BW, FS, up=True)


def tone_freq(w, fs):
    n = len(w); W = np.abs(np.fft.fft(w*np.hanning(n))); k = int(W.argmax())
    a, b, c = W[(k-1) % n], W[k], W[(k+1) % n]
    dk = 0.5*(a-c)/(a-2*b+c+1e-30)
    f0 = ((k+dk+n/2) % n - n/2)*fs/n
    t = np.arange(n)/fs
    ph = np.unwrap(np.angle(w*np.exp(-2j*np.pi*f0*t)))
    sl = np.linalg.lstsq(np.vstack([t, np.ones(n)]).T, ph, rcond=None)[0][0]
    return f0 + sl/(2*np.pi)


plt.figure(figsize=(12, 6))
out = {}
for r in sync:
    a, b = bursts[r["i"]]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre = r["off"], r["pre"]
    fk, amp = [], []
    for k in range(0, pre):
        seg = y[off+k*NSYM: off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        fk.append(tone_freq(seg*np.conj(ref), FS))
        amp.append(np.sqrt(np.mean(np.abs(seg)**2)))
    fk = np.array(fk); amp = np.array(amp)
    ref0 = np.median(fk[2:-1])
    out[r["i"]] = dict(fk=(fk-ref0).tolist(), amp=(amp/np.median(amp[2:-1])).tolist())
    plt.plot(fk-ref0, 'o-', ms=3, lw=1, label=f"#{r['i']} ({r['snr']:.0f}dB)")
    print(f"#{r['i']:2d} snr={r['snr']:5.1f}  sym0 offset={fk[0]-ref0:+8.1f} Hz  "
          f"sym1={fk[1]-ref0:+7.1f}  body rms={np.std(fk[2:-1]):5.2f} Hz  "
          f"amp sym0={amp[0]/np.median(amp[2:-1]):.3f}")

plt.axhline(0, color='k', lw=.5); plt.grid(alpha=.3)
plt.ylim(-400, 400); plt.xlabel("preamble symbol index"); plt.ylabel("frequency - packet median [Hz]")
plt.title("carrier trajectory through the preamble"); plt.legend(fontsize=7, ncol=5)
plt.tight_layout(); plt.savefig(f"{OUT}/traj.png", dpi=110)
json.dump(out, open(f"{OUT}/traj.json", "w"))
print("\nwrote out/traj.png")
