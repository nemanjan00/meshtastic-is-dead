#!/usr/bin/env python3
"""Stage 21: is the response tracking the DEVICE or the CLOCK?

Capture 3's CFO groups are partly time-localised (D early, C mid, B late), so a
response that merely drifts with the environment would fake a device signature.
And one radio drifting at the -0.58 Hz/s seen in capture 1 would cover 50 Hz in
87 s, enough to smear itself across several "groups".

Two tests that decouple them:

 1. Regress pairwise response distance on BOTH time separation and CFO
    separation.  If the response tracks the device, |dCFO| should predict it and
    |dt| should not.
 2. Restrict to pairs close in time (< 10 s).  Within such a pair the
    environment has barely moved, so any response difference is not the room.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()

b = np.load(f"{OUT}/bits.npz")
rows = {r["i"]: r for r in json.load(open(f"{OUT}/cfo_robust.json"))}
ids, F, sig = b["ids"], b["F"], b["sig"]
t = np.array([rows[int(i)]["t"] for i in ids])
c = np.array([rows[int(i)]["cfo"] for i in ids])
n = len(ids)

# interleaving check: does CFO order follow time order?
o = np.argsort(t)
print("CFO vs time (is this one drifting radio or several?)")
for j in o:
    print(f"  #{int(ids[j]):2d}  t={t[j]:6.2f}s   cfo={c[j]:+9.2f}")
print("\n  adjacent-in-time CFO jumps:")
for a, bb in zip(o[:-1], o[1:]):
    d = c[bb]-c[a]
    flag = "  <-- jump too big for drift" if abs(d) > 20 and t[bb]-t[a] < 5 else ""
    print(f"    #{int(ids[a]):2d}->#{int(ids[bb]):2d}  dt={t[bb]-t[a]:5.2f}s  dCFO={d:+8.2f}{flag}")

D = np.sqrt(((F[:, None, :]-F[None, :, :])**2).mean(axis=2))
iu = np.triu_indices(n, 1)
dr, dt, dc = D[iu], np.abs(t[:, None]-t[None, :])[iu], np.abs(c[:, None]-c[None, :])[iu]

# keep the main cluster: the 2500/3800 Hz outliers would dominate any fit
m = dc < 150
dr, dt, dc = dr[m], dt[m], dc[m]
print(f"\n{m.sum()} pairs within the main CFO cluster")


def corr(a, bq): return float(np.corrcoef(a, bq)[0, 1])


print(f"\n  corr(response distance, |dt|)   = {corr(dr, dt):+.3f}")
print(f"  corr(response distance, |dCFO|) = {corr(dr, dc):+.3f}")
A = np.vstack([dt/dt.std(), dc/dc.std(), np.ones(len(dr))]).T
beta, *_ = np.linalg.lstsq(A, dr, rcond=None)
print(f"  joint fit (standardised): time {beta[0]:+.4f}   CFO {beta[1]:+.4f}")
print("  -> " + ("CFO dominates: response tracks the device"
                 if abs(beta[1]) > 2*abs(beta[0]) else
                 "time dominates: response tracks the environment"
                 if abs(beta[0]) > 2*abs(beta[1]) else "both contribute"))

print("\npairs CLOSE IN TIME (<10 s) - environment held nearly fixed:")
near = dt < 10
same = near & (dc < 12)
diff = near & (dc > 20)
print(f"  same radio      (dCFO<12 Hz): n={same.sum():3d}  response dist "
      f"{dr[same].mean():.4f} +- {dr[same].std():.4f}")
print(f"  different radio (dCFO>20 Hz): n={diff.sum():3d}  response dist "
      f"{dr[diff].mean():.4f} +- {dr[diff].std():.4f}")
if same.sum() and diff.sum():
    print(f"  ratio {dr[diff].mean()/dr[same].mean():.2f}x   "
          f"overlap: max same {dr[same].max():.4f} vs min diff {dr[diff].min():.4f}")

print("\npairs FAR IN TIME (>30 s) but same radio (dCFO<12 Hz):")
fs_ = (dt > 30) & (dc < 12)
if fs_.sum():
    print(f"  n={fs_.sum()}  response dist {dr[fs_].mean():.4f} +- {dr[fs_].std():.4f}")
    print(f"  vs same-radio close-in-time {dr[same].mean():.4f}"
          f"  -> {'environment adds little' if dr[fs_].mean() < 2*dr[same].mean() else 'environment dominates'}")
