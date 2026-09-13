"""Capture selection.

Set CAP to a WAV path or a substring of one; defaults to the earliest capture.
Derived data goes to out/<stem>/ so captures never overwrite each other.
"""
import os, glob

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SAMPLES = os.path.join(HERE, "..", "samples")


def capture():
    cands = sorted(glob.glob(os.path.join(SAMPLES, "*.wav")))
    sel = os.environ.get("CAP")
    if sel:
        if os.path.exists(sel):
            return os.path.abspath(sel)
        hits = [c for c in cands if sel in os.path.basename(c)]
        if not hits:
            raise SystemExit(f"CAP={sel!r} matched none of {[os.path.basename(c) for c in cands]}")
        return hits[0]
    return cands[0]


def outdir(path=None):
    p = path or capture()
    stem = os.path.splitext(os.path.basename(p))[0]
    d = os.path.join(HERE, "out", stem)
    os.makedirs(d, exist_ok=True)
    return d
