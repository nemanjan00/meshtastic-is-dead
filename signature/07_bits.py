#!/usr/bin/env python3
"""Stage 7: how many bits is the in-band response actually worth?

Method
------
Split each packet's preamble in half and estimate H(f) independently from each
half.  The two halves see the SAME transmitter, the SAME channel and the SAME
receiver a millisecond apart, so any disagreement between them is measurement
noise.  That gives a per-packet noise floor with no assumptions.

Then compare:
    sigma_within   = RMS disagreement between the two halves of one packet
    sigma_between  = RMS spread of the packet-mean responses
and read the usable information off mode by mode, Shannon style:
    bits = 0.5 * sum_modes log2(1 + var_between / var_noise)

log vs linear scaling cannot change this number: both axes are monotone
transforms of the same measurement, and the ratio signal/noise is what carries
the information, not the visual size of the wiggle.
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

K = (BW*BW)/(2**SF)
raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
cfor = {r["i"]: r["cfo"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)
GUARD, W = 24, 33
ref = chirp(NSYM, SF, BW, FS, up=True)


def resp(y, off, cfo, ks):
    acc, n = np.zeros(NSYM, complex), 0
    for k in ks:
        seg = y[off+k*NSYM: off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off + k*NSYM + np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg); n += 1
    h = acc/max(n, 1)
    h = h/np.sqrt(np.mean(np.abs(h)**2))
    return h*np.exp(-1j*np.angle(np.mean(h)))


def smag(h):
    m = 20*np.log10(np.abs(h[GUARD:-GUARD]))
    m -= m.mean()
    return np.convolve(m, np.ones(W)/W, mode='valid')


A, B, F, ids, snrs = [], [], [], [], []
for r in sync:
    a, b = bursts[r["i"]]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    ks = list(range(1, r["pre"]-1))
    if len(ks) < 10: continue
    h = len(ks)//2
    A.append(smag(resp(y, r["off"], cfor[r["i"]], ks[:h])))
    B.append(smag(resp(y, r["off"], cfor[r["i"]], ks[h:])))
    F.append(smag(resp(y, r["off"], cfor[r["i"]], ks)))
    ids.append(r["i"]); snrs.append(r["snr"])

A, B, F = np.array(A), np.array(B), np.array(F)
ids = np.array(ids); snrs = np.array(snrs)

d = A - B
sig_full = d.std(axis=1)/2.0          # each half has 2x the variance of the full avg
print("per-packet split-half consistency:")
for j in range(len(F)):
    rip = F[j].max()-F[j].min()
    print(f"  #{ids[j]:2d} snr={snrs[j]:5.1f}dB   ripple={rip:5.2f} dB   "
          f"noise={sig_full[j]:5.3f} dB   ripple/noise={rip/sig_full[j]:6.1f}")

noise = float(np.median(sig_full))
print(f"\nmeasurement noise on |H(f)| (median) = {noise:.3f} dB rms per smoothed point")

# --- modal decomposition of the between-packet variation --------------------
X = F - F.mean(axis=0, keepdims=True)
U, Sv, Vt = np.linalg.svd(X, full_matrices=False)
n_pk, n_f = X.shape
var_mode = Sv**2/(n_pk-1)/n_f                      # per-point variance in each mode
noise_mode = noise**2                              # white across modes after projection

print("\nmode-by-mode: between-packet variance vs measurement noise")
bits = 0.0
for i in range(min(8, len(Sv))):
    snr_m = var_mode[i]/noise_mode
    bi = 0.5*np.log2(1+snr_m)
    bits += max(bi, 0)
    print(f"  PC{i+1}: rms={np.sqrt(var_mode[i]):6.3f} dB  SNR={snr_m:8.2f}  bits={bi:5.2f}")
print(f"\n  total usable ~ {bits:.2f} bits from the whole 250 kHz response")

# --- the same for the dominant descriptors ----------------------------------
faxis = np.arange(F.shape[1])
tilt = np.array([np.polyfit(faxis, F[j], 1)[0]*F.shape[1] for j in range(len(F))])
tn   = np.array([abs(np.polyfit(faxis, d[j], 1)[0]*F.shape[1])/2 for j in range(len(F))])
print(f"\ntilt across the band: spread={tilt.std():.3f} dB/BW, "
      f"per-packet noise={np.median(tn):.3f} dB/BW -> "
      f"{0.5*np.log2(1+tilt.var()/np.median(tn)**2):.2f} bits")
for j in np.argsort(tilt):
    print(f"  #{ids[j]:2d} tilt={tilt[j]:+6.2f} dB/BW  (+-{tn[j]:.2f})")

plt.figure(figsize=(13, 5))
for j in range(len(F)):
    plt.plot(F[j], lw=1.3, label=f"#{ids[j]}")
    plt.fill_between(np.arange(F.shape[1]), F[j]-2*sig_full[j], F[j]+2*sig_full[j], alpha=.15)
plt.legend(fontsize=7, ncol=5); plt.grid(alpha=.3)
plt.title("smoothed |H(f)| with +-2 sigma split-half error bands")
plt.ylabel("dB"); plt.tight_layout(); plt.savefig(f"{OUT}/bits.png", dpi=110)
np.savez(f"{OUT}/bits.npz", F=F, A=A, B=B, ids=ids, sig=sig_full, tilt=tilt)
print("\nwrote out/bits.png")
