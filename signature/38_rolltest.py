#!/usr/bin/env python3
"""Stage 38: does the data-symbol roll recover H exactly?

Stage 36: the data-only estimator carries 0.023 dB of excess scatter beyond
noise, identical within and between radios.  That is a per-packet distortion of
the same size as the device term -- which would hide it completely.

The suspect is the roll.  Test it against ground truth: synthesise data symbols
with KNOWN symbol values and a KNOWN H, run them through the exact same
estimator, and see what comes back.
"""
import numpy as np, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.lora import *

G, W = 24, 33
N = 2**SF
ref = chirp(NSYM, SF, BW, FS, up=True); ker = np.ones(W)/W
smag = lambda h: np.convolve((lambda m: m-m.mean())(20*np.log10(np.abs(h[G:-G]))), ker, mode='valid')
rng = np.random.default_rng(11)

x = np.linspace(-1, 1, NSYM)
Htrue = (1.0 + 0.025*x - 0.01*x**2).astype(np.complex128)
mtrue = smag(Htrue)


def make_symbol(s):
    """A LoRa data symbol of value s: the base chirp cyclically shifted by s chips,
    with H applied in FREQUENCY order (i.e. following the instantaneous freq)."""
    base = np.roll(ref, -s*OSR)            # x_s[n] = x_0[(n + s*OSR) mod NSYM]
    Hn = np.roll(Htrue, -s*OSR)            # H follows the instantaneous frequency
    return base*Hn


def recover(sym, bref=0):
    m = np.abs(fold(np.fft.fft(sym*np.conj(ref))))
    s = (int(m.argmax()) - bref) % N
    return np.roll(sym, s*OSR)*np.conj(ref), s


print("  noiseless round-trip, one symbol at a time:")
for s in (0, 1, 37, 241, 445, 511):
    h, sh = recover(make_symbol(s))
    print(f"    true s={s:4d}  recovered s={sh:4d}   |H_rec - H_true| = "
          f"{np.sqrt(np.mean((smag(h)-mtrue)**2)):.6f} dB")

print("\n  noiseless, averaged over 38 random symbol values (as in a real packet):")
for trial in range(3):
    svals = rng.integers(0, N, 38)
    acc = np.zeros(NSYM, complex)
    for s in svals:
        h, _ = recover(make_symbol(int(s)))
        acc += h
    print(f"    trial {trial}: |H_avg - H_true| = "
          f"{np.sqrt(np.mean((smag(acc/len(svals))-mtrue)**2)):.6f} dB")

print("\n  with noise, and a SECOND packet with DIFFERENT data (the real comparison):")
for nsr in (0.0, 0.10, 0.20):
    ds = []
    for trial in range(20):
        pair = []
        for _ in range(2):
            svals = rng.integers(0, N, 38)
            acc = np.zeros(NSYM, complex)
            for s in svals:
                sym = make_symbol(int(s))
                if nsr > 0:
                    sym = sym + nsr*(rng.normal(size=NSYM)+1j*rng.normal(size=NSYM))/np.sqrt(2)
                h, _ = recover(sym)
                acc += h
            pair.append(smag(acc/len(svals)))
        ds.append(np.sqrt(np.mean((pair[0]-pair[1])**2)))
    print(f"    noise/signal {nsr:.2f}:  two packets, SAME hardware, different data "
          f"-> {np.mean(ds):.5f} +- {np.std(ds):.5f} dB")
print("\n  (real data-only estimator showed 0.0315 dB between any two packets,")
print("   with pure-noise expectation 0.0216 dB -- excess 0.023 dB)")
