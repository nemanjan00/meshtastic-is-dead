#!/usr/bin/env python3
"""Stage 3: baseband spectrogram of each burst -> read off BW / SF."""
import numpy as np, os, sys
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt
from importlib.machinery import SourceFileLoader
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import shift_decimate

raw, fs = S.open_capture()
bursts = np.load(f"{HERE}/out/bursts.npy")

idx = int(sys.argv[1]) if len(sys.argv) > 1 else 0
a, b = bursts[idx]
pad = int(0.005*fs)
x = S.iq(raw, max(0, a-pad), b+pad)
y, fso = shift_decimate(x, dec=4)          # 600 kS/s
print(f"burst {idx}: {len(y)} samples @ {fso/1e3:.0f} kS/s = {len(y)/fso*1e3:.1f} ms")

NS, HOP = 256, 32
nfr = (len(y)-NS)//HOP
Sg = np.empty((nfr, NS)); win = np.hanning(NS)
for i in range(nfr):
    Sg[i] = np.abs(np.fft.fftshift(np.fft.fft(y[i*HOP:i*HOP+NS]*win)))**2
f = np.fft.fftshift(np.fft.fftfreq(NS, 1/fso))
plt.figure(figsize=(16,5))
plt.imshow(10*np.log10(Sg.T+1e-9), aspect="auto", origin="lower",
           extent=[0, len(y)/fso*1e3, f[0]/1e3, f[-1]/1e3], cmap="magma")
plt.xlabel("ms"); plt.ylabel("kHz from 869.525 MHz"); plt.colorbar()
plt.title(f"burst {idx}")
plt.tight_layout(); plt.savefig(f"{HERE}/out/spec_bb_{idx}.png", dpi=110)
print(f"wrote out/spec_bb_{idx}.png")
