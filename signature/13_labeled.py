#!/usr/bin/env python3
"""Stage 13: with CFO-derived labels, does the in-band response separate the radios?

CFO gives clean groups in this capture, so for the first time there are labels.
That turns the response question from "do the packets cluster?" into the real
one: "does the response separate radios that are KNOWN to be different?"

Fisher-style test on the full smoothed |H(f)| vector and on the tilt scalar:
  between-group distance vs within-group scatter.
"""
import numpy as np, json, os, sys, itertools
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

rows = json.load(open(f"{OUT}/cfo_robust.json"))
b = np.load(f"{OUT}/bits.npz")
i   = np.array([r["i"] for r in rows]); t = np.array([r["t"] for r in rows])
c   = np.array([r["cfo"] for r in rows]); sem = np.array([r["sem_up"] for r in rows])
F   = {int(k): v for k, v in zip(b["ids"], b["F"])}
sig = {int(k): v for k, v in zip(b["ids"], b["sig"])}
tilt= {int(k): v for k, v in zip(b["ids"], b["tilt"])}

# --- label by CFO gaps -------------------------------------------------------
GAP = float(os.environ.get("GAP", 20.0))
o = np.argsort(c)
lab, g = {}, 0
for n, j in enumerate(o):
    if n and c[j]-c[o[n-1]] > GAP: g += 1
    lab[int(i[j])] = g
groups = {}
for k, v in lab.items(): groups.setdefault(v, []).append(k)
names = {g: chr(ord('A')+g) for g in groups}

print("CFO-derived labels (gap > %.0f Hz):" % GAP)
for gi in sorted(groups):
    m = [int(np.flatnonzero(i == p)[0]) for p in groups[gi]]
    print(f"  radio {names[gi]}: packets {sorted(groups[gi])}  "
          f"CFO {np.mean(c[m]):+8.2f} +- {np.std(c[m]):5.2f} Hz   "
          f"t = {sorted(np.round(t[m],2).tolist())}")

# --- does the response separate them? ---------------------------------------
def sep(vals, key):
    """between-group spread vs within-group spread for a scalar feature."""
    gm = {gi: np.mean([vals[p] for p in ps]) for gi, ps in groups.items()}
    within = np.concatenate([[vals[p]-gm[gi] for p in ps] for gi, ps in groups.items()])
    wsd = within.std(ddof=1) if len(within) > 1 else 0
    bsd = np.std(list(gm.values()), ddof=1) if len(gm) > 1 else 0
    print(f"\n{key}: between-group sd={bsd:.3f}  within-group sd={wsd:.3f}  "
          f"F = {(bsd/wsd)**2 if wsd else float('inf'):.2f}")
    for gi in sorted(gm): print(f"    radio {names[gi]}: {gm[gi]:+8.3f}   "
                               f"({', '.join(f'#{p}:{vals[p]:+.2f}' for p in sorted(groups[gi]))})")
    return bsd, wsd

sep(c, "CFO [Hz]")
sep(tilt, "in-band tilt [dB/BW]")

# --- full response vector ----------------------------------------------------
ids = sorted(F)
X = np.array([F[p] for p in ids])
D = np.sqrt(((X[:, None, :]-X[None, :, :])**2).mean(axis=2))
print("\npairwise RMS |H(f)| distance [dB]  (same radio marked *):")
print("        " + " ".join(f"#{p}{names[lab[p]]:>2}" for p in ids))
for a, p in enumerate(ids):
    cells = []
    for bq, q in enumerate(ids):
        s = "*" if lab[p] == lab[q] and p != q else " "
        cells.append(f"{D[a,bq]:5.2f}{s}")
    print(f"  #{p}{names[lab[p]]:>2}  " + " ".join(cells))

same = [D[a, bq] for a in range(len(ids)) for bq in range(a+1, len(ids)) if lab[ids[a]] == lab[ids[bq]]]
diff = [D[a, bq] for a in range(len(ids)) for bq in range(a+1, len(ids)) if lab[ids[a]] != lab[ids[bq]]]
print(f"\n  same radio : n={len(same)}  mean={np.mean(same):.3f}  range {min(same):.3f}-{max(same):.3f}")
print(f"  diff radio : n={len(diff)}  mean={np.mean(diff):.3f}  range {min(diff):.3f}-{max(diff):.3f}")
print(f"  measurement floor (split-half) = {np.mean(list(sig.values()))*np.sqrt(2):.3f} dB")
ok = max(same) < min(diff)
print(f"\n  nearest-neighbour by response would be correct for every packet: {ok}")

plt.figure(figsize=(12, 5))
cmap = plt.get_cmap('tab10')
col = {g: cmap(g % 10) for g in groups}
for p in ids:
    plt.plot(F[p], lw=1.5, color=col[lab[p]], label=f"radio {names[lab[p]]}" if
             p == sorted(groups[lab[p]])[0] else None)
    plt.annotate(f"#{p}", (len(F[p])-1, F[p][-1]), fontsize=8)
plt.legend(); plt.grid(alpha=.3); plt.ylabel("dB"); plt.xlabel("frequency across 250 kHz")
plt.title("smoothed |H(f)|, coloured by CFO-derived radio identity")
plt.tight_layout(); plt.savefig(f"{OUT}/labeled.png", dpi=110)
print(f"\nwrote {OUT}/labeled.png")
