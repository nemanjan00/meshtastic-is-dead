#!/usr/bin/env python3
"""Stage 23: how much of the 71% is real?

The worry: the CFO groups are partly time-ordered (D early, C mid, B late,
A latest).  If the response drifts with time at all, a classifier could score
well by learning "early vs late" rather than "which radio".  So run the controls:

  * classify from TIME alone, SNR alone, received POWER alone -- if any of those
    also scores ~71%, the response result means nothing
  * permutation test: shuffle the labels and rebuild the null distribution,
    rather than trusting a binomial p-value that assumes independence
  * time-blocked permutation: shuffle labels only among packets that are close
    in time, which destroys device identity but PRESERVES any time structure
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
rng = np.random.default_rng(0)

b = np.load(f"{OUT}/bits.npz")
rows = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
env = np.load(f"{OUT}/env_1ms.npy"); bur = np.load(f"{OUT}/bursts.npy")
ids = [int(i) for i in b["ids"]]
F = {i: v for i, v in zip(ids, b["F"])}
t = {i: rows[i]["t"] for i in ids}
snr = {i: rows[i]["snr"] for i in ids}
pw = {i: 10*np.log10(env[bur[i][0]//2400:bur[i][1]//2400].max()) for i in ids}

GROUPS = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11], "D": [0, 1, 2, 6]}
lab0 = {p: g for g, ps in GROUPS.items() for p in ps}
pkts = sorted(lab0)


def loo(feat, lab):
    """leave-one-out nearest-centroid accuracy for a dict of feature vectors."""
    hits = 0
    groups = {}
    for p in pkts: groups.setdefault(lab[p], []).append(p)
    for p in pkts:
        d = {}
        for g, ps in groups.items():
            rest = [q for q in ps if q != p]
            if not rest: continue
            cen = np.mean([np.atleast_1d(feat[q]) for q in rest], axis=0)
            d[g] = float(np.sqrt(np.mean((np.atleast_1d(feat[p])-cen)**2)))
        if d and min(d, key=d.get) == lab[p]: hits += 1
    return hits


print("leave-one-out accuracy, same classifier, different features:")
for name, f in [("RESPONSE |H(f)|", F), ("time only", t), ("SNR only", snr),
                ("peak power only", pw)]:
    print(f"  {name:<18} {loo(f, lab0):2d}/{len(pkts)}")
rand = {p: rng.normal(size=len(F[pkts[0]])) for p in pkts}
print(f"  {'random vector':<18} {loo(rand, lab0):2d}/{len(pkts)}")

obs = loo(F, lab0)
print(f"\nobserved with the response: {obs}/{len(pkts)}")

# --- permutation test (free) ------------------------------------------------
NP = 20000
sizes = [len(v) for v in GROUPS.values()]
names = list(GROUPS)
null = np.empty(NP, int)
for it in range(NP):
    perm = rng.permutation(pkts)
    lab = {}; k = 0
    for g, n in zip(names, sizes):
        for p in perm[k:k+n]: lab[p] = g
        k += n
    null[it] = loo(F, lab)
p_free = (null >= obs).mean()
print(f"  free permutation   : null mean {null.mean():.2f}, "
      f"P(>= {obs}) = {p_free:.4f}")

# --- time-blocked permutation ----------------------------------------------
# Shuffle labels only within a sliding time neighbourhood, so any time structure
# in the response survives but device identity is destroyed.
order = sorted(pkts, key=lambda p: t[p])
null2 = np.empty(NP, int)
for it in range(NP):
    lab = dict(lab0)
    for _ in range(len(pkts)):
        i = rng.integers(0, len(order)-1)
        a, bq = order[i], order[i+1]
        lab[a], lab[bq] = lab[bq], lab[a]     # swap neighbours in time
    null2[it] = loo(F, lab)
p_blk = (null2 >= obs).mean()
print(f"  time-blocked perm  : null mean {null2.mean():.2f}, "
      f"P(>= {obs}) = {p_blk:.4f}")

print(f"\ngroup time ranges (the thing that worried me):")
for g, ps in GROUPS.items():
    print(f"  {g}: {min(t[p] for p in ps):5.1f} - {max(t[p] for p in ps):5.1f} s   "
          f"SNR {np.mean([snr[p] for p in ps]):5.1f}   power {np.mean([pw[p] for p in ps]):5.1f} dB")


# ---------------------------------------------------------------------------
# SNR alone scores 8/14 and power alone 7/14, because group D is ~7 dB louder
# than A/B/C.  If the response measurement is at all sensitive to received
# level, part of the 10/14 is "loud vs quiet", not S21.  A, B and C sit within
# 1.6 dB of each other, so classifying among only those removes the level cue.
# ---------------------------------------------------------------------------
print("\n" + "="*66)
print("restricted to A/B/C only (mean power 63.1 / 61.8 / 63.4 dB - level cue removed)")
G2 = {k: v for k, v in GROUPS.items() if k != "D"}
pk2 = sorted(p for ps in G2.values() for p in ps)
lab2 = {p: g for g, ps in G2.items() for p in ps}


def loo2(feat, lab, pkts_, groups_):
    hits = 0
    gg = {}
    for p in pkts_: gg.setdefault(lab[p], []).append(p)
    for p in pkts_:
        d = {}
        for g, ps in gg.items():
            rest = [q for q in ps if q != p]
            if not rest: continue
            cen = np.mean([np.atleast_1d(feat[q]) for q in rest], axis=0)
            d[g] = float(np.sqrt(np.mean((np.atleast_1d(feat[p])-cen)**2)))
        if d and min(d, key=d.get) == lab[p]: hits += 1
    return hits


for name, f in [("RESPONSE |H(f)|", F), ("time only", t), ("SNR only", snr),
                ("peak power only", pw)]:
    print(f"  {name:<18} {loo2(f, lab2, pk2, G2):2d}/{len(pk2)}   (chance ~{len(pk2)//3}/{len(pk2)})")

obs2 = loo2(F, lab2, pk2, G2)
sizes2 = [len(v) for v in G2.values()]; names2 = list(G2)
null3 = np.empty(NP, int)
for it in range(NP):
    perm = rng.permutation(pk2); lab = {}; k = 0
    for g, nn in zip(names2, sizes2):
        for p in perm[k:k+nn]: lab[p] = g
        k += nn
    null3[it] = loo2(F, lab, pk2, G2)
print(f"\n  observed {obs2}/{len(pk2)}   permutation null mean {null3.mean():.2f}   "
      f"P(>= {obs2}) = {(null3 >= obs2).mean():.4f}")

# does the response distance correlate with the power difference?
iu = [(a, bq) for a in range(len(pkts)) for bq in range(a+1, len(pkts))]
dr = np.array([np.sqrt(np.mean((F[pkts[a]]-F[pkts[bq]])**2)) for a, bq in iu])
dp = np.array([abs(pw[pkts[a]]-pw[pkts[bq]]) for a, bq in iu])
ds = np.array([abs(snr[pkts[a]]-snr[pkts[bq]]) for a, bq in iu])
print(f"\n  corr(response distance, |dpower|) = {np.corrcoef(dr, dp)[0,1]:+.3f}")
print(f"  corr(response distance, |dSNR|)   = {np.corrcoef(dr, ds)[0,1]:+.3f}")
