#!/usr/bin/env python3
"""Stage 15: the VNA method as a VECTOR, matched properly.

Not a scalar.  The response is described by its Legendre coefficients across the
band -- magnitude shape (L1..L6) and phase/group-delay shape (L2..L6) -- and
packets are matched by distance in that space.

Two things make this different from stage 13's failed attempt:

 1. WHITENING.  An unweighted Euclidean distance over response points is
    dominated by whichever direction has the largest variance, which here is the
    band tilt -- the single most channel-contaminated coordinate.  Each axis is
    instead divided by how much that coefficient varies WITHIN one radio.

 2. A real within-radio reference.  Capture 1 contains 9 packets from a single
    radio (confirmed by a -0.581 Hz/s CFO drift line with residual at the
    measurement floor).  That is a genuine n=9 sample of how much one device's
    response wanders across 21 s -- the number stage 13 never had.

Then capture 2's known A/B split is the test set.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir

C1 = "baseband_870111264Hz_14-28-16_13-09-2026"
C2 = "baseband_870111264Hz_14-51-19_13-09-2026"
d1 = json.load(open(f"{HERE}/out/{C1}/features.json"))
d2 = json.load(open(f"{HERE}/out/{C2}/features.json"))
NAMES = d1["names"]

VNA = [j for j, n in enumerate(NAMES) if n.startswith(("mag_L", "ph_L"))]
NOTILT = [j for j in VNA if NAMES[j] != "mag_L1"]

# capture 1: radio B = every packet except #3 -> 9 packets, ONE radio
c1_same = [k for k in d1["feats"] if k != "3"]
X1 = np.array([d1["feats"][k]["v"] for k in c1_same])

def mad(a, axis=0):
    m = np.median(a, axis=axis)
    return 1.4826*np.median(np.abs(a-m), axis=axis)

sd_full = X1.std(axis=0, ddof=1)
sd_rob  = mad(X1)
noise   = np.median([d1["feats"][k]["noise"] for k in c1_same], axis=0)

print("WITHIN-ONE-RADIO variation (capture 1, 9 packets, same device)")
print(f"{'feature':<12} {'sd':>9} {'robust sd':>10} {'meas.noise':>11}   sd/noise")
for j in VNA:
    print(f"  {NAMES[j]:<10} {sd_full[j]:9.4f} {sd_rob[j]:10.4f} {noise[j]:11.4f}   "
          f"{sd_full[j]/noise[j]:7.1f}")
print("\n-> every response coefficient wanders far above its measurement noise")
print("   within a single radio.  That wander is the real noise floor for")
print("   identification, not the split-half number.\n")

# --- capture 2 --------------------------------------------------------------
lab = {"3": "A", "5": "A", "4": "B", "6": "B", "0": "C", "1": "C", "2": "C"}
keys = sorted(d2["feats"], key=lambda k: (lab[k], k))
X2 = np.array([d2["feats"][k]["v"] for k in keys])


def report(idx, scale, title):
    Z = X2[:, idx]/scale[idx]
    D = np.sqrt(((Z[:, None, :]-Z[None, :, :])**2).mean(axis=2))
    np.fill_diagonal(D, np.inf)
    print(f"--- {title}  ({len(idx)} dims) ---")
    print("        " + " ".join(f"#{k}{lab[k]}" for k in keys))
    for a, k in enumerate(keys):
        print(f"  #{k}{lab[k]}   " + " ".join(
            f"{D[a,b]:5.2f}" if np.isfinite(D[a, b]) else "    -" for b in range(len(keys))))
    nn = [keys[int(np.argmin(D[a]))] for a in range(len(keys))]
    hit = [lab[k] == lab[n] for k, n in zip(keys, nn)]
    print("  nearest match: " + "  ".join(
        f"#{k}{lab[k]}->#{n}{lab[n]}{'OK' if h else 'XX'}" for k, n, h in zip(keys, nn, hit)))
    ab = [a for a, k in enumerate(keys) if lab[k] in "AB"]
    Dab = D[np.ix_(ab, ab)]
    kab = [keys[a] for a in ab]
    same = [Dab[a, b] for a in range(4) for b in range(4) if a != b and lab[kab[a]] == lab[kab[b]]]
    diff = [Dab[a, b] for a in range(4) for b in range(4) if lab[kab[a]] != lab[kab[b]]]
    print(f"  A/B only: same-radio {np.mean(same):.2f}   different-radio {np.mean(diff):.2f}"
          f"   separable={max(same) < min(diff)}")
    print(f"  correct nearest match: {sum(hit)}/{len(hit)}\n")
    return sum(hit), len(hit)


report(VNA, np.ones(len(NAMES)),  "VNA vector, UNWHITENED (what stage 13 did)")
report(VNA, sd_full,              "VNA vector, whitened by within-radio sd")
report(VNA, sd_rob,               "VNA vector, whitened by robust within-radio sd")
report(NOTILT, sd_rob,            "VNA vector minus the tilt term (most channel-prone)")
report([NAMES.index("cfo")], np.ones(len(NAMES)), "CFO alone, for comparison")


# ---------------------------------------------------------------------------
# The n=9 test.  Capture 2 has only 2 packets per radio, so "all four matched
# correctly" is the right answer out of 3 possible pairings -- p = 1/3.  Weak.
# Capture 1 has 9 packets from one radio and 1 from another (#3), which is a
# proper one-class novelty test: is #3 an outlier in VNA space, the way it is a
# 48-sigma outlier in CFO?
# ---------------------------------------------------------------------------
print("=" * 72)
print("capture 1: is the known-different radio (#3) an outlier in VNA space?\n")

keys1 = sorted(d1["feats"], key=int)
X = np.array([d1["feats"][k]["v"] for k in keys1])
same_i = [a for a, k in enumerate(keys1) if k != "3"]
odd_i  = keys1.index("3")

for tag, idx in [("full VNA vector", VNA), ("VNA minus tilt", NOTILT)]:
    dists = []
    for a in same_i:                       # leave-one-out within the 9
        rest = [b for b in same_i if b != a]
        sc = mad(X[rest][:, idx]); sc[sc == 0] = 1
        mu = np.median(X[rest][:, idx], axis=0)
        dists.append(np.sqrt(np.mean(((X[a, idx]-mu)/sc)**2)))
    sc = mad(X[same_i][:, idx]); sc[sc == 0] = 1
    mu = np.median(X[same_i][:, idx], axis=0)
    d3 = np.sqrt(np.mean(((X[odd_i, idx]-mu)/sc)**2))
    dists = np.array(dists)
    print(f"  {tag}:")
    print(f"    same-radio leave-one-out distances: "
          f"{' '.join(f'{v:.1f}' for v in np.sort(dists))}")
    print(f"    different radio (#3):               {d3:.1f}")
    print(f"    -> #3 rank {int((dists < d3).sum())+1} of {len(dists)+1}   "
          f"{'DETECTED as outlier' if d3 > dists.max() else 'NOT distinguishable'}\n")

# CFO, same test
c = X[:, NAMES.index("cfo")]
t = np.array([d1["feats"][k]["t"] for k in keys1])
sl, ic = np.polyfit(t[same_i], c[same_i], 1)
res = c - (sl*t+ic)
r9 = np.abs(res[same_i]); r9 = r9/np.std(res[same_i], ddof=2)
print(f"  CFO (drift-detrended):")
print(f"    same-radio residuals (sigma): {' '.join(f'{v:.1f}' for v in np.sort(r9))}")
print(f"    different radio (#3):         {abs(res[odd_i])/np.std(res[same_i], ddof=2):.1f}")
