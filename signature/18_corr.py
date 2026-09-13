#!/usr/bin/env python3
"""Stage 18: correlate ripple SHAPES rather than RMS-differencing them.

out/ripple.png bottom-right: radio B's two packets share a ripple shape (peaks
near -33 and +72 kHz) that radio A's two packets do not have.  RMS distance
scored that as non-separable, because RMS punishes amplitude differences
between two curves of the same shape just as hard as a shape mismatch.

Correlation is the right metric for "is this the same structure?".
"""
import numpy as np, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)

C1 = "baseband_870111264Hz_14-28-16_13-09-2026"
C2 = "baseband_870111264Hz_14-51-19_13-09-2026"
W, G, DEG = 33, 24, 3


def load(cap):
    d = np.load(f"{HERE}/out/{cap}/resp.npz")
    H = d["H"][:, G:-G]
    lin = np.abs(H); lin = lin/lin.mean(axis=1, keepdims=True)
    cur = np.array([np.convolve(v, np.ones(W)/W, mode='valid') for v in lin])
    x = np.linspace(-1, 1, cur.shape[1])
    rip = np.array([v-np.polyval(np.polyfit(x, v, DEG), x) for v in cur])
    return d["idx"], d["snr"], cur, rip


def cmat(M, ids, lab, title):
    Z = (M-M.mean(axis=1, keepdims=True))
    Z = Z/np.linalg.norm(Z, axis=1, keepdims=True)
    C = Z @ Z.T
    print(f"\n--- {title} : ripple-shape correlation ---")
    print("        " + "  ".join(f"#{int(i)}{lab(int(i))}" for i in ids))
    for a, i in enumerate(ids):
        print(f"  #{int(i)}{lab(int(i))}   " + "  ".join(
            f"{C[a,b]:+.2f}" if a != b else "  -  " for b in range(len(ids))))
    same = [C[a, b] for a in range(len(ids)) for b in range(a+1, len(ids))
            if lab(int(ids[a])) == lab(int(ids[b]))]
    diff = [C[a, b] for a in range(len(ids)) for b in range(a+1, len(ids))
            if lab(int(ids[a])) != lab(int(ids[b]))]
    if same and diff:
        print(f"  same-radio corr: {np.mean(same):+.3f} (n={len(same)}, max {max(same):+.3f})")
        print(f"  diff-radio corr: {np.mean(diff):+.3f} (n={len(diff)}, max {max(diff):+.3f})")
        print(f"  every same-radio pair beats every different-radio pair: "
              f"{min(same) > max(diff)}")
    return C


ids2, snr2, cur2, rip2 = load(C2)
L2 = {3: "A", 5: "A", 4: "B", 6: "B", 0: "C", 1: "C", 2: "C"}
sel = [j for j, i in enumerate(ids2) if L2[int(i)] in "AB"]
cmat(rip2[sel], ids2[sel], lambda i: L2[i], "capture 2, radios A and B")
cmat(rip2, ids2, lambda i: L2[i], "capture 2, all 7 packets")

ids1, snr1, cur1, rip1 = load(C1)
L1 = lambda i: "A" if i == 3 else "B"
cmat(rip1, ids1, L1, "capture 1 (9 x radio B, 1 x radio A)")

print("\ncapture 1: correlation of #3 (different radio) with each same-radio packet")
Z = rip1-rip1.mean(axis=1, keepdims=True); Z /= np.linalg.norm(Z, axis=1, keepdims=True)
C = Z @ Z.T
j3 = int(np.flatnonzero(ids1 == 3)[0])
same = [j for j in range(len(ids1)) if j != j3]
pairs = [(C[a, b], int(ids1[a]), int(ids1[b])) for a in same for b in same if a < b]
print(f"  same-radio pairs   : mean {np.mean([p[0] for p in pairs]):+.3f}   "
      f"best {max(pairs)[0]:+.3f} (#{max(pairs)[1]},#{max(pairs)[2]})")
print(f"  #3 vs same-radio   : mean {np.mean([C[j3,a] for a in same]):+.3f}   "
      f"best {max(C[j3,a] for a in same):+.3f}")
