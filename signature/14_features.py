#!/usr/bin/env python3
"""Stage 14: build a real feature VECTOR per packet, with a noise bar on every
component.

Scalars throw away the shape.  But 960 raw |H(f)| points are not a good vector
either: they are heavily correlated, so an unweighted Euclidean distance over
them is dominated by whichever direction happens to have the largest channel
variance -- which is exactly how stage 13's nearest-neighbour test failed.

So: expand the response on a small orthogonal basis (Legendre over the band),
keep magnitude AND phase, and add the PA-ramp terms.  Every component is
measured twice -- once from each half of the preamble -- so each one carries its
own measured noise, which is what makes a whitened distance possible later.

Writes out/<capture>/features.json
"""
import numpy as np, os, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *
from numpy.polynomial import legendre as L

K = (BW*BW)/(2**SF)
DEG = 6
GUARD = 24
raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
cfor = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
traj = json.load(open(f"{OUT}/traj.json"))
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)
ref = chirp(NSYM, SF, BW, FS, up=True)
x = np.linspace(-1, 1, NSYM-2*GUARD)          # normalised frequency across the band


def response(y, off, cfo, ks):
    acc, n = np.zeros(NSYM, complex), 0
    for k in ks:
        seg = y[off+k*NSYM:(off+(k+1)*NSYM)]
        if len(seg) < NSYM: break
        tg = (off + k*NSYM + np.arange(NSYM))/FS
        acc += seg*np.conj(ref)*np.exp(-2j*np.pi*cfo*tg); n += 1
    return acc/max(n, 1)


MAGSPACE = os.environ.get("MAGSPACE", "lin")


def shape(h):
    """Legendre coefficients of magnitude and of phase across the band.

    mag  : c0 dropped (absolute level = path loss, not the device)
    phase: c0 and c1 dropped (residual CFO and residual timing -- both nuisance;
           c2 upward is genuine group-delay structure)

    MAGSPACE=lin fits |H| normalised to unit mean; MAGSPACE=log fits 20log10|H|.
    Linear is the better-conditioned choice: the noise on H is additive and
    roughly Gaussian in the complex plane, so it stays homoscedastic in linear
    magnitude, whereas the log transform stretches it wherever |H| dips.  It
    does not create information -- the two are monotone images of the same
    measurement -- but it is the correct error model to fit under.
    """
    hc = h[GUARD:-GUARD]
    if MAGSPACE == "log":
        m = 20*np.log10(np.abs(hc)); m -= m.mean()
    else:
        m = np.abs(hc); m = m/m.mean()
    p = np.unwrap(np.angle(hc))
    cm = L.legfit(x, m, DEG)
    cp = L.legfit(x, p - np.polyval(np.polyfit(x, p, 1), x), DEG)
    return list(cm[1:]) + list(cp[2:])


NAMES = [f"mag_L{i}" for i in range(1, DEG+1)] + [f"ph_L{i}" for i in range(2, DEG+1)] \
        + ["ramp_amp0", "ramp_amp1", "ramp_f0", "ramp_f1", "cfo"]

feats = {}
for r in sync:
    i = r["i"]
    a, b = bursts[i]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre, cfo = r["off"], r["pre"], cfor[i]["cfo"]
    ks = list(range(1, pre-1))
    if len(ks) < 10: continue
    hh = len(ks)//2
    full = shape(response(y, off, cfo, ks))
    hA   = shape(response(y, off, cfo, ks[:hh]))
    hB   = shape(response(y, off, cfo, ks[hh:]))

    tr = traj[str(i)]
    ramp = [tr["amp"][0], tr["amp"][1], tr["fk"][0], tr["fk"][1]]
    # ramp noise: scatter of the settled body of the preamble
    rn = [np.std(tr["amp"][2:-1]), np.std(tr["amp"][2:-1]),
          np.std(tr["fk"][2:-1]),  np.std(tr["fk"][2:-1])]

    v  = full + ramp + [cfo]
    nz = [abs(p-q)/2 for p, q in zip(hA, hB)] + rn + [max(cfor[i]["sem_up"], 0.5)]
    feats[i] = dict(v=list(map(float, v)), noise=list(map(float, nz)),
                    t=r["t"], snr=r["snr"])

json.dump(dict(names=NAMES, feats={str(k): v for k, v in feats.items()}),
          open(f"{OUT}/features.json", "w"), indent=1)
print(f"{len(feats)} packets x {len(NAMES)} features -> {OUT}/features.json")
print("\nfeature            " + "  ".join(f"#{i:<7d}" for i in sorted(feats)))
for j, n in enumerate(NAMES):
    print(f"  {n:<16s} " + "  ".join(f"{feats[i]['v'][j]:8.3f}" for i in sorted(feats)))
print("\nmeasured noise (median over packets):")
for j, n in enumerate(NAMES):
    print(f"  {n:<16s} {np.median([feats[i]['noise'][j] for i in feats]):10.4f}")
