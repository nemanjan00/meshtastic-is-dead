#!/usr/bin/env python3
"""Stage 37: is the CFO sensitivity deterministic, or noise-mediated?

The objection is correct as stated: a CFO error shifts the frequency mapping by
30 Hz out of 250 kHz, and for the coherent average

    H_avg(n) = H(f_n) * exp(j2pi df t_n) * (1/K) sum_k exp(j2pi df k Ts)

the bracket is independent of n, so |H_avg| = |H| * |C| -- a flat scale factor,
removed by mean-normalisation.  A CFO error should NOT distort the shape.

Yet stage 24/35 measured 0.010 dB/Hz, linear and reproducible.  Resolve it on a
synthetic packet with a KNOWN H and controllable noise:

  noiseless -> if sensitivity is ~0, the objection is right and the effect is
               entirely noise-mediated (C shrinks, signal is attenuated, noise
               is not, so the SHAPE degrades even though |H| does not)
  noiseless -> if sensitivity is large, there is a real deterministic distortion
"""
import numpy as np, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.lora import *

G, W = 24, 33
K = 13
ref = chirp(NSYM, SF, BW, FS, up=True); ker = np.ones(W)/W
smag = lambda h: np.convolve((lambda m: m-m.mean())(20*np.log10(np.abs(h[G:-G]))), ker, mode='valid')
rng = np.random.default_rng(3)

# known response: a gentle tilt plus curvature, like the real ones
x = np.linspace(-1, 1, NSYM)
Htrue = (1.0 + 0.025*x - 0.01*x**2).astype(np.complex128)


def build(nsr):
    """K preamble symbols carrying Htrue, with additive complex noise."""
    syms = []
    for k in range(K):
        s = ref*Htrue
        if nsr > 0:
            s = s + nsr*(rng.normal(size=NSYM)+1j*rng.normal(size=NSYM))/np.sqrt(2)
        syms.append(s)
    return syms


def estimate(syms, dcfo):
    acc = np.zeros(NSYM, complex)
    for k, s in enumerate(syms):
        t = (k*NSYM + np.arange(NSYM))/FS
        acc += s*np.exp(-2j*np.pi*dcfo*t)*np.conj(ref)
    return acc/len(syms)


print("  noise/signal   dcfo=1Hz    dcfo=5Hz    dcfo=10Hz   dcfo=30Hz     |C| at 30Hz")
for nsr in (0.0, 0.02, 0.05, 0.10, 0.20):
    syms = build(nsr)
    b = smag(estimate(syms, 0.0))
    row = f"  {nsr:10.2f}  "
    for d in (1, 5, 10, 30):
        row += f"  {np.sqrt(np.mean((smag(estimate(syms, d))-b)**2)):.5f}  "
    th = 2*np.pi*30*TS
    C = abs(np.sin(K*th/2)/(K*np.sin(th/2)))
    print(row + f"     {C:.3f}")

print("\n  -> row nsr=0 is the deterministic part; the rest is noise-mediated.")
print("     Real packets sit near nsr ~ 0.10-0.20 per symbol at these SNRs.")

# and the key question: does a RANDOM +-1.77 Hz error create GROUP structure,
# or just scatter?  Simulate 3 radios with IDENTICAL hardware.
print("\n  simulation: 3 'radios' with IDENTICAL H, differing only in CFO by 30 Hz,")
print("  each packet's CFO estimated with a random 1.77 Hz error:")
for bias_per_30Hz in (0.0, 0.5, 1.4):
    dists_same, dists_diff = [], []
    for trial in range(200):
        F = {}
        for g in range(3):
            for p in range(3):
                syms = build(0.15)
                err = rng.normal(0, 1.77) + bias_per_30Hz*g
                F[(g, p)] = smag(estimate(syms, err))
        ks = list(F)
        for a, u in enumerate(ks):
            for v in ks[a+1:]:
                d = float(np.sqrt(np.mean((F[u]-F[v])**2)))
                (dists_same if u[0] == v[0] else dists_diff).append(d)
    print(f"    bias {bias_per_30Hz:.1f} Hz per group: same {np.mean(dists_same):.4f}  "
          f"diff {np.mean(dists_diff):.4f}  ratio {np.mean(dists_diff)/np.mean(dists_same):.3f}x")
