#!/usr/bin/env python3
"""Stage 9: what is the ACTUAL error bar on CFO?

CFO = (f_up + f_dn)/2.  f_up comes from 12 coherent preamble symbols, f_dn from
only 2 SFD downchirps, so the SFD leg dominates the error.  Rather than assume
a number, measure it: estimate f_dn from each SFD symbol separately and let the
two disagree.

  d = f_dn0 - f_dn1            -> std(d) = sqrt(2)*s1   (s1 = 1-symbol error)
  2-symbol coherent estimate   -> s2 = s1 / 2^1.5
  CFO = (f_up+f_dn)/2          -> sigma_cfo ~ s2/2 = s1/5.66
"""
import numpy as np, os, sys, sys, json
HERE = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, HERE)
from lib.paths import outdir
OUT = outdir()
from importlib.machinery import SourceFileLoader
S = SourceFileLoader("s", f"{HERE}/01_survey.py").load_module()
from lib.lora import *
sy = SourceFileLoader("sy", f"{HERE}/04_sync.py")

K = (BW*BW)/(2**SF)
raw, fs_raw = S.open_capture()
sync = json.load(open(f"{OUT}/sync.json"))
bursts = np.load(f"{OUT}/bursts.npy")
PAD = int(0.004*fs_raw)


def tone_freq(w, fs):
    n = len(w); W = np.abs(np.fft.fft(w*np.hanning(n))); k = int(W.argmax())
    a, b, c = W[(k-1) % n], W[k], W[(k+1) % n]
    dk = 0.5*(a-c)/(a-2*b+c+1e-30)
    f0 = ((k+dk+n/2) % n - n/2)*fs/n
    t = np.arange(n)/fs
    ph = np.unwrap(np.angle(w*np.exp(-2j*np.pi*f0*t)))
    sl = np.linalg.lstsq(np.vstack([t, np.ones(n)]).T, ph, rcond=None)[0][0]
    return f0 + sl/(2*np.pi)


def coh(y, off, k0, n, up):
    w = y[off+k0*NSYM: off+(k0+n)*NSYM].astype(np.complex128)
    if len(w) < n*NSYM: return None
    return tone_freq(w*np.conj(np.tile(chirp(NSYM, SF, BW, FS, up=up), n)).astype(np.complex128), FS)


dn_diff, up_diff, rows = [], [], []
for r in sync:
    a, b = bursts[r["i"]]
    y = to_bb(S.iq(raw, max(0, a-PAD), b+PAD))
    off, pre, sfd = r["off"], r["pre"], r["sfd"]
    f0 = coh(y, off, sfd,   1, False)
    f1 = coh(y, off, sfd+1, 1, False)
    # same split for the preamble, as a sanity check on the long leg
    L = min(pre-2, 12); h = L//2
    u0 = coh(y, off, 1,     h, True)
    u1 = coh(y, off, 1+h,   h, True)
    if None in (f0, f1, u0, u1): continue
    dn_diff.append(f0-f1); up_diff.append(u0-u1)
    rows.append((r["i"], r["snr"], f0, f1, u0, u1, r["cfo_hz"]))
    print(f"#{rows[-1][0]:2d} snr={r['snr']:5.1f}  f_dn: {f0:+8.1f} {f1:+8.1f} (d={f0-f1:+7.1f})   "
          f"f_up halves: {u0:+8.1f} {u1:+8.1f} (d={u0-u1:+6.1f})")

dn_diff = np.array(dn_diff); up_diff = np.array(up_diff)
s1 = dn_diff.std()/np.sqrt(2)
s2 = s1/2**1.5
sig_cfo = s2/2
print(f"\n1-symbol downchirp error   s1      = {s1:7.2f} Hz")
print(f"2-symbol coherent SFD      s2      = {s2:7.2f} Hz")
print(f"=> per-packet CFO error    sigma   = {sig_cfo:7.2f} Hz")
print(f"   (preamble-half disagreement     = {up_diff.std()/np.sqrt(2):7.2f} Hz -- the long leg is not the problem)")

cfo = np.array([r[6] for r in rows]); ids = np.array([r[0] for r in rows])
print(f"\nobserved CFO spread over all 10 packets = {cfo.std():.2f} Hz")
print(f"if every packet came from ONE radio, expected spread = {sig_cfo:.2f} Hz")
print(f"excess variance -> real between-packet structure = "
      f"{np.sqrt(max(cfo.var()-sig_cfo**2, 0)):.2f} Hz rms")
n_per = 5
print(f"\nper-DEVICE mean CFO with {n_per} packets: sigma = {sig_cfo/np.sqrt(n_per):.2f} Hz")
print(f"observed pair separation ~49.5 Hz -> {49.5/(sig_cfo/np.sqrt(n_per)*np.sqrt(2)):.1f} sigma on the group means")
