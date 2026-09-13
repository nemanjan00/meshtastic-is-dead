#!/usr/bin/env python3
"""Stage 8: do the packets separate into distinct transmitters?

No ground truth yet, so this is an honest look at whether any structure exists,
not a claim about which radio is which.
"""
import numpy as np, json, os
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__))
b = np.load(f"{HERE}/out/bits.npz")
sync = {r["i"]: r for r in json.load(open(f"{HERE}/out/sync.json"))}
F, ids, sig, tilt = b["F"], b["ids"], b["sig"], b["tilt"]
cfo = np.array([sync[i]["cfo_hz"] for i in ids])
t   = np.array([sync[i]["t"]      for i in ids])
snr = np.array([sync[i]["snr"]    for i in ids])
nsym= np.array([sync[i]["nsym"]   for i in ids])

print("packet table")
print(" idx    t[s]   nsym   SNR    CFO[Hz]   tilt[dB/BW]")
for j in np.argsort(t):
    print(f"  #{ids[j]:<2d} {t[j]:7.3f}  {nsym[j]:4d}  {snr[j]:5.1f}  {cfo[j]:+9.1f}   {tilt[j]:+7.2f}")

# --- burst pairs: Meshtastic relays the same message a few 100 ms later ------
print("\nclose-in-time pairs (candidate original + rebroadcast):")
o = np.argsort(t)
for a, c in zip(o[:-1], o[1:]):
    dt = t[c]-t[a]
    if dt < 1.0:
        print(f"  #{ids[a]} -> #{ids[c]}  dt={dt*1e3:6.1f} ms   "
              f"dCFO={cfo[c]-cfo[a]:+7.1f} Hz   dtilt={tilt[c]-tilt[a]:+6.2f} dB/BW")

# --- 2-means on each feature, and the gap statistic --------------------------
def gap(v):
    s = np.sort(v); d = np.diff(s)
    k = int(d.argmax())
    return s[k], s[k+1], d[k], d[k]/ (s.std()+1e-12)

for name, v in [("CFO [Hz]", cfo), ("tilt [dB/BW]", tilt)]:
    lo, hi, g, gn = gap(v)
    print(f"\nlargest gap in {name}: between {lo:.2f} and {hi:.2f}  "
          f"(gap={g:.2f}, {gn:.2f} sigma of the spread)")
    print(f"  low group : {sorted(ids[v <= lo].tolist())}")
    print(f"  high group: {sorted(ids[v >= hi].tolist())}")

plt.figure(figsize=(8, 6))
plt.errorbar(cfo, tilt, yerr=2*b["sig"]*0+0.05, xerr=30, fmt='o', ms=8, capsize=3)
for j in range(len(ids)):
    plt.annotate(f"#{ids[j]}", (cfo[j], tilt[j]), textcoords="offset points", xytext=(7, 4))
plt.xlabel("CFO [Hz]  (+-30 Hz est.)"); plt.ylabel("in-band tilt [dB across 250 kHz]")
plt.grid(alpha=.3); plt.title("oscillator feature vs response feature")
plt.tight_layout(); plt.savefig(f"{HERE}/out/cluster.png", dpi=110)
print("\nwrote out/cluster.png")
