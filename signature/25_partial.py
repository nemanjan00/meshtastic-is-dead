#!/usr/bin/env python3
"""Stage 25: does the response still classify after the CFO is regressed out?

Stage 24: a 1 Hz CFO error moves the response 0.010 dB, and our CFO uncertainty
is 1.77 Hz -- which accounts for the whole 0.0205 dB same-radio distance.  The
between-radio distance is 0.0429 dB, needing ~4.3 Hz equivalent.  That is only
2.4x the uncertainty, so a CFO-proportional estimator bias could in principle
manufacture the group structure.

Direct test: regress each frequency point of the response on the packet's CFO,
subtract the fitted component, and reclassify.  This is deliberately
conservative -- the labels ARE CFO groups, so removing everything linear in CFO
also removes real device signal that happens to correlate with it.  Survival is
therefore strong evidence; failure is not proof of an artifact.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
rng = np.random.default_rng(1)

b = np.load(f"{OUT}/bits.npz")
rows = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
ids = [int(i) for i in b["ids"]]
F = {i: v for i, v in zip(ids, b["F"])}
c = {i: rows[i]["cfo"] for i in ids}

G = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11]}
lab = {p: g for g, ps in G.items() for p in ps}
pk = sorted(lab)


def loo(feat, lb):
    gg = {}
    for p in pk: gg.setdefault(lb[p], []).append(p)
    h = 0
    for p in pk:
        d = {}
        for g, ps in gg.items():
            rest = [q for q in ps if q != p]
            if not rest: continue
            d[g] = float(np.sqrt(np.mean((feat[p]-np.mean([feat[q] for q in rest], axis=0))**2)))
        if d and min(d, key=d.get) == lb[p]: h += 1
    return h


X = np.array([F[p] for p in pk])
z = np.array([c[p] for p in pk]); z = (z-z.mean())/z.std()
A = np.vstack([z, np.ones(len(pk))]).T
beta, *_ = np.linalg.lstsq(A, X, rcond=None)
R = X - A @ beta                               # CFO component removed
Fr = {p: R[j] for j, p in enumerate(pk)}

print(f"  raw response            {loo(F, lab)}/{len(pk)}")
print(f"  CFO component removed   {loo(Fr, lab)}/{len(pk)}")
print(f"  variance removed        {100*(1-R.var()/X.var()):.1f}%")

obs = loo(Fr, lab)
sizes = [len(v) for v in G.values()]; names = list(G)
null = np.empty(20000, int)
for it in range(20000):
    perm = rng.permutation(pk); lb = {}; k = 0
    for g, n in zip(names, sizes):
        for p in perm[k:k+n]: lb[p] = g
        k += n
    null[it] = loo(Fr, lb)
print(f"  permutation null mean {null.mean():.2f}   P(>= {obs}) = {(null >= obs).mean():.4f}")

# how big is the device term once CFO-estimation noise is accounted for?
def pair(sel):
    return [np.sqrt(np.mean((F[p]-F[q])**2)) for a, p in enumerate(pk)
            for q in pk[a+1:] if sel(lab[p], lab[q])]
s = np.mean(pair(lambda a, b_: a == b_)); d = np.mean(pair(lambda a, b_: a != b_))
print(f"\n  same-radio {s:.4f} dB   different-radio {d:.4f} dB")
print(f"  CFO-noise floor (1.77 Hz x 0.010 dB/Hz) = {1.77*0.0100:.4f} dB")
print(f"  device term after removing it in quadrature = "
      f"{np.sqrt(max(d**2-s**2,0)):.4f} dB")
