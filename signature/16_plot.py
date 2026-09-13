#!/usr/bin/env python3
"""Stage 16: just look at the curves.

Reference radio / same radio / different radio, overlaid, linear and log.
"""
import numpy as np, json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

C1 = "baseband_870111264Hz_14-28-16_13-09-2026"
C2 = "baseband_870111264Hz_14-51-19_13-09-2026"
W, G = 33, 24


def load(cap):
    d = np.load(f"{HERE}/out/{cap}/resp.npz")
    H, f = d["H"][:, G:-G], d["faxis"][G:-G]
    ids, snr = d["idx"], d["snr"]
    lin = np.abs(H); lin = lin/lin.mean(axis=1, keepdims=True)
    ker = np.ones(W)/W
    lins = np.array([np.convolve(v, ker, mode='valid') for v in lin])
    fs = np.convolve(f, ker, mode='valid')
    return ids, snr, fs, lins


def panel(ax, fs, curves, ids, groups, logscale, title):
    """groups: dict id -> (label, colour, lw, ls, z)"""
    for j, i in enumerate(ids):
        lab, col, lw, ls, z = groups[int(i)]
        y = 20*np.log10(curves[j]) if logscale else curves[j]
        ax.plot(fs/1e3, y, color=col, lw=lw, ls=ls, zorder=z,
                label=lab if lab not in [t.get_label() for t in ax.lines] else None)
    ax.grid(alpha=.3); ax.set_xlabel("offset from 869.525 MHz [kHz]")
    ax.set_ylabel("|H| / mean  (linear)" if not logscale else "dB (mean removed)")
    ax.set_title(title)
    h, l = ax.get_legend_handles_labels()
    seen = dict(zip(l, h)); ax.legend(seen.values(), seen.keys(), fontsize=8)


# ---------- capture 1: 9 packets one radio (B) + 1 packet another (A) -------
ids, snr, fs, cur = load(C1)
REF = 0                                   # highest-SNR packet of radio B
g1 = {}
for i in ids:
    i = int(i)
    if i == 3:   g1[i] = ("different radio (#3)", "crimson", 2.6, "-", 5)
    elif i == REF: g1[i] = (f"reference (#{REF})", "black", 2.6, "-", 6)
    else:        g1[i] = ("same radio", "tab:blue", 1.0, "-", 2)

fig, ax = plt.subplots(1, 2, figsize=(15, 5.5))
panel(ax[0], fs, cur, ids, g1, False, "capture 1 - LINEAR")
panel(ax[1], fs, cur, ids, g1, True,  "capture 1 - LOG")
plt.tight_layout(); plt.savefig(f"{HERE}/out/compare_c1.png", dpi=115)

# ---------- same, with the two same-radio outliers called out ---------------
lo = np.array([np.sqrt(np.mean((cur[j]-np.median(np.delete(cur, j, 0), axis=0))**2))
               for j in range(len(ids))])
order = np.argsort(-lo)
print("capture 1 - RMS distance of each packet from the median of the others (linear):")
for j in order:
    tag = "  <-- DIFFERENT RADIO" if ids[j] == 3 else ""
    print(f"  #{ids[j]:2d}  snr={snr[j]:5.1f} dB   d={lo[j]:.4f}{tag}")

out2 = [int(ids[j]) for j in order[:2]]
print(f"\ntwo most anomalous same-radio packets: {[o for o in out2 if o != 3]}")

# ---------- capture 2: 2 radios, 2 packets each -----------------------------
ids2, snr2, fs2, cur2 = load(C2)
lab2 = {3: "A", 5: "A", 4: "B", 6: "B", 0: "C", 1: "C", 2: "C"}
g2 = {}
for i in ids2:
    i = int(i)
    if lab2[i] == "A": g2[i] = ("radio A (#3,#5)", "tab:blue", 2.2, "-", 5)
    elif lab2[i] == "B": g2[i] = ("radio B (#4,#6)", "crimson", 2.2, "-", 5)
    else: g2[i] = ("third source", "0.6", 1.0, "--", 1)
fig, ax = plt.subplots(1, 2, figsize=(15, 5.5))
panel(ax[0], fs2, cur2, ids2, g2, False, "capture 2 - LINEAR  (two radios, 2 packets each)")
panel(ax[1], fs2, cur2, ids2, g2, True,  "capture 2 - LOG")
plt.tight_layout(); plt.savefig(f"{HERE}/out/compare_c2.png", dpi=115)
print("\nwrote out/compare_c1.png out/compare_c2.png")
