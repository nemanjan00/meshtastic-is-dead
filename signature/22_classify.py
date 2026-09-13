#!/usr/bin/env python3
"""Stage 22: leave-one-out classification from the RESPONSE ALONE.

Labels come from CFO (independent of the response).  Then: hide one packet,
build each radio's mean response from the rest, and ask which radio the hidden
packet looks like.  Chance level is 1/k.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()

b = np.load(f"{OUT}/bits.npz")
rows = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
ids = [int(i) for i in b["ids"]]
F = {i: v for i, v in zip(ids, b["F"])}
sig = {i: v for i, v in zip(ids, b["sig"])}
c = {i: rows[i]["cfo"] for i in ids}
t = {i: rows[i]["t"] for i in ids}

GROUPS = {"A": [13, 15], "B": [8, 10, 12, 14], "C": [3, 5, 9, 11], "D": [0, 1, 2, 6]}
lab = {p: g for g, ps in GROUPS.items() for p in ps}
pkts = sorted(lab)
print(f"{len(pkts)} packets, {len(GROUPS)} radios (labels from CFO, response never used)")
for g, ps in GROUPS.items():
    print(f"  {g}: {ps}   CFO {np.mean([c[p] for p in ps]):+8.2f} +- "
          f"{np.std([c[p] for p in ps]):5.2f} Hz   t {[round(t[p],1) for p in ps]}")

hits, conf = 0, {}
print("\nleave-one-out, nearest radio by mean response:")
for p in pkts:
    cent, d = {}, {}
    for g, ps in GROUPS.items():
        rest = [q for q in ps if q != p]
        if not rest: continue
        cent[g] = np.mean([F[q] for q in rest], axis=0)
        d[g] = float(np.sqrt(np.mean((F[p]-cent[g])**2)))
    best = min(d, key=d.get)
    ok = best == lab[p]; hits += ok
    conf[(lab[p], best)] = conf.get((lab[p], best), 0)+1
    runner = sorted(d.values())[1]
    print(f"  #{p:2d} true={lab[p]}  pred={best} {'OK' if ok else 'XX'}   "
          + "  ".join(f"{g}:{v:.4f}" for g, v in sorted(d.items()))
          + f"   margin {runner/d[best]:.2f}x")

k = len(GROUPS)
print(f"\n  accuracy {hits}/{len(pkts)} = {100*hits/len(pkts):.0f}%   (chance {100/k:.0f}%)")
from math import comb
p_chance = sum(comb(len(pkts), j)*(1/k)**j*(1-1/k)**(len(pkts)-j)
               for j in range(hits, len(pkts)+1))
print(f"  P(this many or better by chance) = {p_chance:.2e}")

print("\nconfusion (true -> predicted):")
for g in GROUPS:
    print(f"  {g}: " + "  ".join(f"{h}:{conf.get((g,h),0)}" for h in GROUPS))

# the same test using CFO alone, for scale
hits2 = 0
for p in pkts:
    d = {g: abs(c[p]-np.mean([c[q] for q in ps if q != p]))
         for g, ps in GROUPS.items() if [q for q in ps if q != p]}
    hits2 += min(d, key=d.get) == lab[p]
print(f"\n  same test on CFO alone: {hits2}/{len(pkts)}")
print(f"  measurement floor: two independent estimates differ by "
      f"{np.median(list(sig.values()))*np.sqrt(2):.4f} dB")
