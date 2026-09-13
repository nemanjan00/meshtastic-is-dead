#!/usr/bin/env python3
"""Stage 12: two radios, and which packet belongs to which."""
import numpy as np, json, os, math, sys
from itertools import permutations
import matplotlib; matplotlib.use("Agg")
import matplotlib.pyplot as plt

HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
rows = json.load(open(f"{OUT}/cfo_robust.json"))
b    = np.load(f"{OUT}/bits.npz")
env  = np.load(f"{OUT}/env_1ms.npy")
bur  = np.load(f"{OUT}/bursts.npy")
sync = {r["i"]: r for r in json.load(open(f"{OUT}/sync.json"))}

i = np.array([r["i"] for r in rows]); t = np.array([r["t"] for r in rows])
c = np.array([r["cfo"] for r in rows]); sem = np.array([r["sem_up"] for r in rows])
tilt = {int(k): v for k, v in zip(b["ids"], b["tilt"])}
pk   = np.array([10*np.log10(env[s//2400:e//2400].max()) for s, e in bur])

o = np.argsort(t)
main = [j for j in o if i[j] != 3]

# --- is the main group a single smooth drift? -------------------------------
cm, tm = c[main], t[main]
mono = all(cm[k] > cm[k+1] for k in range(len(cm)-1))
sl, ic = np.polyfit(tm, cm, 1)
res = cm - (sl*tm+ic)
print(f"main group ({len(main)} packets): strictly monotone in time = {mono}")
print(f"  P(monotone by chance) = 1/{math.factorial(len(cm)):,}" if mono else "")
print(f"  linear drift = {sl:+.3f} Hz/s = {sl/869.525e6*1e6*3600:+.3f} ppm/hour")
print(f"  residual rms about the line = {res.std(ddof=2):.2f} Hz "
      f"(per-packet precision {np.median(sem[main]):.2f} Hz)")

j3 = int(np.flatnonzero(i == 3)[0])
pred = sl*t[j3]+ic
dev  = c[j3]-pred
print(f"\n#3: CFO={c[j3]:+.2f}, drift line predicts {pred:+.2f} -> "
      f"{dev:+.2f} Hz = {abs(dev)/res.std(ddof=2):.1f} sigma off")
print(f"    peak power {pk[3]:.1f} dB vs {np.median(np.delete(pk, 3)):.1f} dB median "
      f"({pk[3]-np.median(np.delete(pk,3)):+.1f} dB)")
print(f"    packet length {sync[3]['nsym']} symbols vs "
      f"{sorted(sync[k]['nsym'] for k in sync if k != 3)}")

print("\nresponse-tilt says the outlier is a DIFFERENT packet:")
for j in o:
    tag = "  <-- different radio (CFO)" if i[j] == 3 else ""
    tag += "  <-- biggest tilt outlier" if abs(tilt[int(i[j])]) > 3 else ""
    print(f"  #{i[j]:2d} t={t[j]:7.3f}  CFO={c[j]:+9.2f}  tilt={tilt[int(i[j])]:+6.2f} dB/BW"
          f"  pk={pk[i[j]]:5.1f} dB{tag}")

fig, ax = plt.subplots(1, 2, figsize=(13, 5))
ax[0].errorbar(t[main], cm, yerr=3*sem[main], fmt='o', ms=7, capsize=3, label="radio A (9 pkts)")
tt = np.linspace(t.min(), t.max(), 10)
ax[0].plot(tt, sl*tt+ic, 'k--', lw=1, label=f"{sl:+.2f} Hz/s thermal drift")
ax[0].errorbar([t[j3]], [c[j3]], yerr=3*sem[j3], fmt='s', ms=10, color='crimson', label="radio B (#3)")
ax[0].set_xlabel("t [s]"); ax[0].set_ylabel("CFO [Hz]"); ax[0].legend(); ax[0].grid(alpha=.3)
ax[0].set_title("oscillator offset separates the two radios")
ax[1].scatter([tilt[int(x)] for x in i[main]], cm, s=60, label="radio A")
ax[1].scatter([tilt[3]], [c[j3]], s=120, marker='s', color='crimson', label="radio B")
for j in o:
    ax[1].annotate(f"#{i[j]}", (tilt[int(i[j])], c[j]), textcoords="offset points", xytext=(7, 3))
ax[1].set_xlabel("in-band tilt [dB/BW]"); ax[1].set_ylabel("CFO [Hz]"); ax[1].grid(alpha=.3)
ax[1].legend(); ax[1].set_title("the response feature flags the wrong packet")
plt.tight_layout(); plt.savefig(f"{OUT}/verdict.png", dpi=110)
print("\nwrote out/verdict.png")
