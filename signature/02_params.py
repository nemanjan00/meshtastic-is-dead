#!/usr/bin/env python3
"""Stage 2: identify LoRa parameters (fc offset, BW, SF) from burst 0.

Blind estimation: occupied bandwidth from the averaged PSD, then chirp slope
from the spectrogram ridge.  slope = BW/Ts = BW^2/2^SF  ->  SF from BW & slope.
"""
import numpy as np, os, sys
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", os.path.join(os.path.dirname(os.path.abspath(__file__)), "01_survey.py")).load_module()

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import capture, outdir
OUT = outdir()
raw, fs = S.open_capture()
bursts = np.load(f"{OUT}/bursts.npy")

a, b = bursts[0]
x = S.iq(raw, a, b)
print(f"burst0: {len(x)} samples, {len(x)/fs*1e3:.1f} ms")

# ---- averaged PSD over the burst ------------------------------------------
NF = 4096
nseg = len(x)//NF
X = np.fft.fftshift(np.fft.fft(x[:nseg*NF].reshape(-1, NF)*np.hanning(NF), axis=1), axes=1)
psd = 10*np.log10((np.abs(X)**2).mean(axis=0) + 1e-9)
f = np.fft.fftshift(np.fft.fftfreq(NF, 1/fs))

# noise ref from a quiet stretch
xq = S.iq(raw, a-int(0.3*fs), a-int(0.3*fs)+nseg*NF)
Xq = np.fft.fftshift(np.fft.fft(xq.reshape(-1, NF)*np.hanning(NF), axis=1), axes=1)
psdq = 10*np.log10((np.abs(Xq)**2).mean(axis=0) + 1e-9)
exc = psd - psdq                       # excess over noise

m = exc > 3.0
occ = f[m]
print(f"occupied: {occ.min()/1e3:+.1f} .. {occ.max()/1e3:+.1f} kHz  "
      f"width={(occ.max()-occ.min())/1e3:.1f} kHz  centre={(occ.max()+occ.min())/2/1e3:+.1f} kHz")

plt.figure(figsize=(10,4))
plt.plot(f/1e3, psdq, lw=.6, label="noise")
plt.plot(f/1e3, psd,  lw=.8, label="burst 0")
plt.xlim(-600, 600); plt.grid(alpha=.3); plt.legend()
plt.xlabel("offset from 870.111264 MHz [kHz]"); plt.ylabel("dB")
plt.tight_layout(); plt.savefig(f"{OUT}/psd_burst0.png", dpi=110)

# ---- spectrogram -----------------------------------------------------------
NS = 512; HOP = 128
nfr = (len(x)-NS)//HOP
Sg = np.empty((nfr, NS))
win = np.hanning(NS)
for i in range(nfr):
    Sg[i] = np.abs(np.fft.fftshift(np.fft.fft(x[i*HOP:i*HOP+NS]*win)))**2
fsg = np.fft.fftshift(np.fft.fftfreq(NS, 1/fs))
plt.figure(figsize=(14,5))
plt.imshow(10*np.log10(Sg.T+1e-9), aspect="auto", origin="lower",
           extent=[0, len(x)/fs*1e3, fsg[0]/1e3, fsg[-1]/1e3], cmap="magma")
plt.ylim(-400, 400); plt.xlabel("ms"); plt.ylabel("kHz"); plt.colorbar()
plt.tight_layout(); plt.savefig(f"{OUT}/spec_burst0.png", dpi=110)
print("wrote out/psd_burst0.png out/spec_burst0.png")
