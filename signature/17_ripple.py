#!/usr/bin/env python3
"""Stage 17: split the response into smooth part and ripple, and test each.

Looking at out/compare_c1.png: the two same-radio packets that wrecked the
stage-15 novelty test (#4, #8) are LARGE but SMOOTH -- pure tilt/curvature
excursions.  The different radio (#3) is not large at all, but it is RIPPLED.

Physically that is exactly the split you'd want:
  * a multipath channel with delay spread tau ripples |H| with period 1/tau.
    Over a 250 kHz window, anything closer than ~4 us of delay spread can only
    produce a smooth tilt or gentle curvature -- no ripple.
  * a device's own filter chain contributes structure that does not care where
    anybody is standing.

An RMS distance over the raw curve adds these together and the smooth part,
being far larger, swamps the ripple.  So: fit and remove a low-order polynomial
and test the residual on its own.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

C1 = "baseband_870111264Hz_14-28-16_13-09-2026"
C2 = "baseband_870111264Hz_14-51-19_13-09-2026"
W, G = 33, 24
SMOOTH_DEG = int(os.environ.get("DEG", 3))


def load(cap):
    d = np.load(f"{HERE}/out/{cap}/resp.npz")
    H, f = d["H"][:, G:-G], d["faxis"][G:-G]
    lin = np.abs(H); lin = lin/lin.mean(axis=1, keepdims=True)
    ker = np.ones(W)/W
    cur = np.array([np.convolve(v, ker, mode='valid') for v in lin])
    fs = np.convolve(f, ker, mode='valid')
    x = np.linspace(-1, 1, cur.shape[1])
    smooth = np.array([np.polyval(np.polyfit(x, v, SMOOTH_DEG), x) for v in cur])
    return d["idx"], d["snr"], fs, cur, smooth, cur-smooth


def novelty(cur, ids, odd, label):
    """leave-one-out distance of each same-radio packet vs the odd one out."""
    same = [j for j, i in enumerate(ids) if i != odd]
    oj   = int(np.flatnonzero(ids == odd)[0])
    d = []
    for a in same:
        rest = [b for b in same if b != a]
        d.append(np.sqrt(np.mean((cur[a]-np.median(cur[rest], axis=0))**2)))
    dodd = np.sqrt(np.mean((cur[oj]-np.median(cur[same], axis=0))**2))
    d = np.array(d)
    rank = int((d < dodd).sum())+1
    print(f"  {label:<22} same-radio: {' '.join(f'{v:.4f}' for v in np.sort(d))}")
    print(f"  {'':<22} different : {dodd:.4f}   -> rank {rank}/{len(d)+1}"
          f"   {'SEPARATED' if rank == len(d)+1 else 'not separated'}")
    return rank == len(d)+1


print(f"capture 1 (9 packets radio B, 1 packet radio A), smooth = poly deg {SMOOTH_DEG}\n")
ids, snr, fs, cur, sm, rip = load(C1)
novelty(cur, ids, 3, "full response")
novelty(sm,  ids, 3, "smooth part only")
novelty(rip, ids, 3, "RIPPLE only")

print("\nripple energy per packet (rms, linear units):")
for j in np.argsort(-np.std(rip, axis=1)):
    print(f"  #{ids[j]:2d} snr={snr[j]:5.1f}  ripple={np.std(rip[j]):.5f}  "
          f"smooth p-p={sm[j].max()-sm[j].min():.4f}"
          f"{'   <-- DIFFERENT RADIO' if ids[j] == 3 else ''}")

# ---- capture 2: nearest-match in ripple space ------------------------------
print(f"\ncapture 2 (radio A = #3,#5   radio B = #4,#6):")
ids2, snr2, fs2, cur2, sm2, rip2 = load(C2)
lab = {3: "A", 5: "A", 4: "B", 6: "B", 0: "C", 1: "C", 2: "C"}
sel = [j for j, i in enumerate(ids2) if lab[int(i)] in "AB"]
for name, M in [("full response", cur2), ("smooth only", sm2), ("RIPPLE only", rip2)]:
    D = np.sqrt(((M[sel][:, None, :]-M[sel][None, :, :])**2).mean(axis=2))
    np.fill_diagonal(D, np.inf)
    ks = [int(ids2[j]) for j in sel]
    nn = [ks[int(np.argmin(D[a]))] for a in range(len(ks))]
    hit = sum(lab[k] == lab[n] for k, n in zip(ks, nn))
    same = [D[a, b] for a in range(len(ks)) for b in range(len(ks)) if a != b and lab[ks[a]] == lab[ks[b]]]
    diff = [D[a, b] for a in range(len(ks)) for b in range(len(ks)) if lab[ks[a]] != lab[ks[b]]]
    print(f"  {name:<16} match {hit}/4   same {np.mean(same):.5f}  diff {np.mean(diff):.5f}"
          f"   margin {np.mean(diff)/np.mean(same):.2f}x   separable={max(same) < min(diff)}")

fig, ax = plt.subplots(2, 2, figsize=(15, 9))
for a, (tag, ids_, fs_, sm_, rip_, gl) in enumerate([
        ("capture 1", ids, fs, sm, rip, lambda i: "different radio" if i == 3 else "same radio"),
        ("capture 2", ids2, fs2, sm2, rip2, lambda i: f"radio {lab[i]}")]):
    for j, i in enumerate(ids_):
        i = int(i); g = gl(i)
        if tag == "capture 2" and lab[i] == "C": continue
        col = {"same radio": "tab:blue", "different radio": "crimson",
               "radio A": "tab:blue", "radio B": "crimson", "radio C": "0.7"}[g]
        lw = 2.4 if g in ("different radio", "radio A", "radio B") else 1.0
        ax[a, 0].plot(fs_/1e3, sm_[j], color=col, lw=lw)
        ax[a, 1].plot(fs_/1e3, rip_[j], color=col, lw=lw)
    ax[a, 0].set_title(f"{tag}: smooth part (deg {SMOOTH_DEG}) - channel"); 
    ax[a, 1].set_title(f"{tag}: ripple residual - candidate device term")
    for k in (0, 1): ax[a, k].grid(alpha=.3); ax[a, k].set_xlabel("kHz")
plt.tight_layout(); plt.savefig(f"{HERE}/out/ripple.png", dpi=115)
print("\nwrote out/ripple.png")
