#!/usr/bin/env python3
"""Stage 6: how much information is actually in H(f)?

Three questions, in order:
  1. what does |H(f)| look like per packet, and is it repeatable?
  2. how many *independent* degrees of freedom does it carry (PCA + the
     equivalent impulse-response support)?
  3. do the packets cluster, and does that clustering agree with CFO?
"""
import numpy as np, os, sys, json
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
d = np.load(f"{OUT}/resp.npz")
H, f, G = d["H"], d["faxis"], int(d["guard"])
idx, cfo, snr, t = d["idx"], d["cfo"], d["snr"], d["t"]
Hc, fc = H[:, G:-G], f[G:-G]
mag = 20*np.log10(np.abs(Hc))
mag -= mag.mean(axis=1, keepdims=True)

# --- smooth: the per-sample estimate is still noisy, average in frequency ----
W = 33
ker = np.ones(W)/W
sm = np.array([np.convolve(m, ker, mode='valid') for m in mag])
fs_ = np.convolve(fc, ker, mode='valid')

fig, ax = plt.subplots(2, 1, figsize=(13, 8), sharex=True)
for j in range(len(H)):
    ax[0].plot(fc/1e3, mag[j], lw=.4, alpha=.5)
    ax[1].plot(fs_/1e3, sm[j], lw=1.4, label=f"#{idx[j]} {snr[j]:.0f}dB")
ax[0].set_title("|H(f)| per packet, raw (coherent avg over ~14 preamble symbols)")
ax[1].set_title(f"same, smoothed over {W} samples ({W*(f[1]-f[0])/1e3:.1f} kHz)")
for a in ax: a.grid(alpha=.3); a.set_ylabel("dB (mean removed)")
ax[1].set_xlabel("frequency offset from 869.525 MHz [kHz]")
ax[1].legend(fontsize=7, ncol=5)
plt.tight_layout(); plt.savefig(f"{OUT}/response.png", dpi=110)

print("per-packet smoothed |H| pk-pk ripple:")
for j in range(len(H)):
    print(f"  #{idx[j]:2d} snr={snr[j]:5.1f}dB  ripple={sm[j].max()-sm[j].min():6.2f} dB  "
          f"tilt={np.polyfit(fs_, sm[j], 1)[0]*250e3:+6.2f} dB/BW")

# --- effective degrees of freedom -------------------------------------------
X = sm - sm.mean(axis=0, keepdims=True)
U, S, Vt = np.linalg.svd(X, full_matrices=False)
var = S**2/np.sum(S**2)
print("\nPCA of the smoothed responses (variance explained):")
print("  " + "  ".join(f"PC{i+1}={v*100:5.1f}%" for i, v in enumerate(var[:6])))
part = (np.sum(S**2)**2)/np.sum(S**4)
print(f"  participation ratio (effective independent modes) = {part:.2f}")

# --- equivalent impulse response: how wide is H in the time domain? ---------
h_t = np.fft.fftshift(np.fft.ifft(np.abs(Hc)*np.exp(1j*np.angle(Hc)), axis=1), axes=1)
tau = np.fft.fftshift(np.fft.fftfreq(Hc.shape[1], d=(fc[1]-fc[0])))*1e6
p = (np.abs(h_t)**2).mean(axis=0); p /= p.max()
keep = p > 10**(-2.0)          # -20 dB support
print(f"\nimpulse-response -20dB support: {tau[keep].min():+.2f} .. {tau[keep].max():+.2f} us"
      f"  -> time-bandwidth product ~ {(tau[keep].max()-tau[keep].min())*1e-6*250e3:.2f}")

plt.figure(figsize=(10, 4))
plt.plot(tau, 10*np.log10(p+1e-12), lw=.8)
plt.xlim(-40, 40); plt.ylim(-60, 2); plt.grid(alpha=.3)
plt.xlabel("delay [us]"); plt.ylabel("dB"); plt.title("equivalent impulse response of H(f)")
plt.tight_layout(); plt.savefig(f"{OUT}/impulse.png", dpi=110)

# --- pairwise distance in response space ------------------------------------
D = np.sqrt(((sm[:, None, :]-sm[None, :, :])**2).mean(axis=2))
print("\npairwise RMS |H| distance [dB]:")
print("      " + " ".join(f"#{i:<4d}" for i in idx))
for j in range(len(H)):
    print(f"  #{idx[j]:<2d} " + " ".join(f"{v:5.2f}" for v in D[j]))

print("\nCFO [Hz]:")
for j in np.argsort(cfo):
    print(f"  #{idx[j]:2d}  t={t[j]:7.3f}s  cfo={cfo[j]:+9.2f}  snr={snr[j]:5.1f}")
print("\nwrote out/response.png out/impulse.png")
