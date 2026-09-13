#!/usr/bin/env python3
"""Stage 5: per-packet in-band complex response H(f)  --  the "chirp as VNA" idea.

The measurement
---------------
A LoRa upchirp sweeps f(t) = -BW/2 + K*t linearly across the whole channel, so
by the stationary-phase (adiabatic) approximation the received symbol is simply

    y(t) ~ A * chirp(t) * H(f(t))

as long as the channel's delay spread is << 1/BW.  Dechirping and removing the
CFO tone therefore hands back H at 1024 frequency points across 250 kHz with no
FFT at all -- sample index IS frequency:

    H_hat[n] = y[n] * conj(chirp[n]) * exp(-j 2 pi f_cfo t_n)

Averaging coherently over the ~15 preamble symbols (all identical) beats the
noise down as 1/N.  This is strictly better than a max-hold: max-hold keeps one
sample per bin out of N and its noise floor climbs as sqrt(ln N), whereas the
coherent average is unbiased with variance ~1/N -- and it keeps the phase,
which max-hold throws away.

Writes out/resp.npz : H[pkt, 1024] complex, plus the frequency axis.
"""
import numpy as np, os, sys, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *

K = (BW*BW)/(2**SF)
raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
# CFO must come from stage 11, not stage 4.  Stage 4's coherent-block estimate
# has a phase-unwrap failure mode worth tens of Hz, and a CFO error of df
# advances the residual phase by 2*pi*df*Ts per symbol -- 0.42 rad at 33 Hz.
# Over 13 preamble symbols that is a full turn, so the coherent average
# CANCELS ITSELF (|C| ~ 0.14) and what is left is noise shaped arbitrarily
# across the band.  That artifact is what produced the spurious packet-to-packet
# response variation in the first pass.
cfor = {r["i"]: r["cfo"] for r in json.load(open(f"{OUT}/cfo_robust.json"))}
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)

GUARD = 24          # samples dropped at each end of a symbol (chirp wrap transient)
ref   = chirp(NSYM, SF, BW, FS, up=True)
tsym  = np.arange(NSYM)/FS
faxis = -BW/2 + K*tsym                       # instantaneous frequency of each sample

H, meta = [], []
for r in sync:
    a, b = bursts[r["i"]]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre, cfo = r["off"], r["pre"], cfor[r["i"]]

    acc, nacc = np.zeros(NSYM, complex), 0
    for k in range(1, pre-1):                # skip symbol 0 (PA ramp) and the last
        seg = y[off+k*NSYM: off+(k+1)*NSYM]
        if len(seg) < NSYM: break
        tg = (off + k*NSYM + np.arange(NSYM))/FS          # global time, for the CFO tone
        w  = seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg)
        acc += w; nacc += 1
    if nacc < 8:
        continue
    h = acc/nacc
    # common phase/gain normalisation: unit mean power, zero mean phase
    h = h/np.sqrt(np.mean(np.abs(h)**2))
    h = h*np.exp(-1j*np.angle(np.mean(h)))
    H.append(h); meta.append(r)
    print(f"#{r['i']:2d} nsym={nacc:2d}  |H| ripple = "
          f"{20*np.log10(np.abs(h[GUARD:-GUARD]).max()/np.abs(h[GUARD:-GUARD]).min()):5.2f} dB pk-pk")

H = np.array(H)
np.savez(f"{OUT}/resp.npz", H=H, faxis=faxis, guard=GUARD,
         idx=np.array([m["i"] for m in meta]),
         cfo=np.array([m["cfo_hz"] for m in meta]),
         snr=np.array([m["snr"] for m in meta]),
         t=np.array([m["t"] for m in meta]))
print(f"\nH: {H.shape} -> out/resp.npz")
