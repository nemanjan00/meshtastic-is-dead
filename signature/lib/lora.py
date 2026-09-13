"""Shared DSP for LoRa physical-layer fingerprinting.

Capture geometry
----------------
  fs_raw = 2.4 MS/s, fc_raw = 870.111264 MHz
  signal  = 869.525 MHz (Meshtastic EU868 LongFast slot)
  -> nominal baseband offset  f_off = 869.525e6 - 870.111264e6 = -586.264 kHz
"""
import numpy as np
from scipy import signal as sps

FS_RAW = 2_400_000
FC_RAW = 870_111_264
F_SIG  = 869_525_000
F_OFF  = F_SIG - FC_RAW          # -586264 Hz


def shift_decimate(x, f_off=F_OFF, fs=FS_RAW, dec=4, ntaps=257, bw=None):
    """Mix f_off to DC, low-pass, decimate by `dec`.  Returns (y, fs_out)."""
    n = np.arange(len(x), dtype=np.float64)
    y = x * np.exp(-2j*np.pi*f_off*n/fs)
    fs_out = fs/dec
    cutoff = (bw if bw else fs_out*0.45)
    h = sps.firwin(ntaps, cutoff/(fs/2))
    y = sps.lfilter(h, 1.0, y)
    return y[::dec].astype(np.complex64), fs_out


def chirp(n, sf, bw, fs, up=True):
    """Baseband LoRa chirp of `n` samples: f goes -bw/2 -> +bw/2 over 2^sf/bw s."""
    t = np.arange(n)/fs
    k = (bw*bw)/(2**sf)                       # Hz/s sweep rate
    s = 1 if up else -1
    return np.exp(2j*np.pi*s*(-bw/2*t + 0.5*k*t*t)).astype(np.complex64)


def dechirp_fft(x, sf, bw, fs, up=True):
    """Multiply by conjugate reference chirp and FFT -> tone bin per symbol."""
    n = len(x)
    r = np.conj(chirp(n, sf, bw, fs, up=up))
    return np.fft.fft(x*r)


# ---------------------------------------------------------------------------
#  Signal parameters measured from the capture (see out/spec_bb_0.png)
# ---------------------------------------------------------------------------
SF   = 9
BW   = 250_000
TS   = (2**SF)/BW            # 2.048 ms symbol
OSR  = 2                     # samples per chip after resampling
FS   = BW*OSR                # 500 kS/s
NSYM = (2**SF)*OSR           # 1024 samples / symbol


def to_bb(x, f_off=F_OFF, fs_raw=FS_RAW):
    """Raw 2.4 MS/s slice -> 500 kS/s complex baseband centred on the LoRa channel.

    resample_poly(5, 24): 2.4e6 * 5/24 = 500e3 exactly, so NSYM is an integer
    number of samples and no fractional-delay bookkeeping is needed.
    """
    n = np.arange(len(x), dtype=np.float64)
    y = x*np.exp(-2j*np.pi*f_off*n/fs_raw)
    return sps.resample_poly(y, 5, 24).astype(np.complex64)


def sym_fft(y, k0, up=True):
    """Dechirp one NSYM-long symbol starting at k0; return its spectrum."""
    seg = y[k0:k0+NSYM]
    if len(seg) < NSYM:
        return None
    r = np.conj(chirp(NSYM, SF, BW, FS, up=up))
    return np.fft.fft(seg*r)


def fold(X):
    """OSR-fold: alias the +/-BW/2 halves onto 2^SF bins (standard LoRa trick)."""
    n = 2**SF
    return X[:n] + X[-n:]


def peak(X):
    """(bin, complex value, peak-to-mean ratio) of a folded dechirp spectrum."""
    m = np.abs(X)
    b = int(np.argmax(m))
    return b, X[b], m[b]/ (m.mean() + 1e-12)
