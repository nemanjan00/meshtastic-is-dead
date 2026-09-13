#!/usr/bin/env python3
"""
V3 companion PoC — birthday-collide the 48-bit key-verification DISPLAY code,
and show that a human's compare enforces materially fewer than 48 bits because
the code alphabet is full of confusable glyphs.

Faithful to firmware v2.8.0 KeyVerificationModule::generateVerificationCode
(src/modules/KeyVerificationModule.cpp:444):

    for i in 0..3:  readableCode[i]   = (hash1[i] >> 2) + 48
    readableCode[4] = ' '
    for i in 5..8:  readableCode[i-?] = (hash1[i] >> 2) + 48

So the 8 displayed chars come from hash1 bytes [0,1,2,3,5,6,7,8] (byte 4 is
skipped), each byte reduced to 6 bits -> alphabet is ASCII 48..111:

    0123456789:;<=>?@ABCDEFGHIJKLMNOPQRSTUVWXYZ[\\]^_`abcdefghijklmno

That is 64 symbols mixing digits, BOTH cases of A-O, and punctuation. It
contains the classic confusables 0/O/o and 1/I/l/i, case pairs (Cc Ee Ii Jj Kk
Ll Oo), and read-aloud-ambiguous punctuation (: ; < > @ [ \\ ] ^ _ `). A human
comparing 8 of these -- especially over voice -- does NOT enforce 48 bits.

WHAT THIS SHOWS (and does not):
  * A truncated SHA-256 is uniform, so a raw 48-bit collision costs ~2^24 per
    side (birthday). Folding confusable glyphs shrinks the target space, so a
    HUMAN-INDISTINGUISHABLE collision is cheaper still.
  * This is the *free* case: it assumes the attacker can enumerate BOTH legs
    offline, which corresponds to the MITM being RESPONDER on both legs (it
    controls both nonces). See sas_bruteforce.py for the role analysis: in the
    realistic relay (responder to A, requester to B) the far leg's code is fixed
    by the victim and cannot be ground, folding or not -- so this collision does
    NOT translate into a break there. Its real bite is the human-factors one:
    even a diligent checker accepts confusable/aloud-ambiguous codes.
"""
import hashlib
import struct
import time
import math

# --- faithful display-code derivation -----------------------------------------
IDX = (0, 1, 2, 3, 5, 6, 7, 8)  # hash1 byte indices used by generateVerificationCode


def display_code(tag: bytes, n: int) -> str:
    """The 8-character code a screen would show for this handshake input."""
    h1 = hashlib.sha256(tag + struct.pack("<Q", n)).digest()  # stand-in for hash1
    return "".join(chr((h1[i] >> 2) + 48) for i in IDX)


# --- human confusability fold -------------------------------------------------
# Each group collapses to its first member. Visual groups are conservative
# (0/O/o, 1/I/l/i); case-folding A-O reflects that codes read ALOUD are
# case-insensitive. Tune to taste -- diligence of the human sets the real line.
CONFUSABLE_GROUPS = [
    "0Oo",
    "1Ili",
    "5Ss",   # s not in-set, harmless; S is
    "2Zz",
    "8B",
    "6b",
    "9g",
]
_FOLD = {}
for g in CONFUSABLE_GROUPS:
    for c in g:
        _FOLD[c] = g[0]
# read-aloud case-insensitivity for letters that appear in both cases (A-O)
for u in range(ord("A"), ord("O") + 1):
    lo = chr(u + 32)
    _FOLD.setdefault(lo, _FOLD.get(chr(u), chr(u)))


def fold(code: str) -> str:
    return "".join(_FOLD.get(c, c) for c in code)


def effective_bits() -> float:
    alphabet = [chr(c) for c in range(48, 112)]
    classes = {fold(c) for c in alphabet}
    per_char = math.log2(len(classes))
    return per_char, len(classes), per_char * 8


def birthday(fold_it: bool, n_table: int = 8_000_000, cap: int = 400_000_000):
    keyfn = (lambda t, n: fold(display_code(t, n))) if fold_it else display_code
    label = "folded (human-indistinguishable)" if fold_it else "raw (byte-exact)"
    t0 = time.time()
    table = {}
    for n in range(n_table):
        table[keyfn(b"A", n)] = n
    build = time.time() - t0
    print(f"[{label}] built codeA table: {n_table:,} in {build:.1f}s")

    t1 = time.time()
    m = 0
    while m < cap:
        c = keyfn(b"B", m)
        if c in table:
            total = n_table + m
            dt = time.time() - t1
            print(f"[{label}] COLLISION after {m:,} codeB ({dt:.1f}s)")
            print(f"    codeA in={table[c]}  codeB in={m}  shared code={c!r}")
            print(f"    total ~= {total:,} hashes (~2^{math.log2(total):.1f})")
            return
        m += 1
    print(f"[{label}] no collision within {cap:,}")


if __name__ == "__main__":
    per_char, nclasses, bits = effective_bits()
    print(f"alphabet = 64 symbols; after human fold -> {nclasses} classes "
          f"({per_char:.2f} bits/char -> {bits:.1f} bits over 8 chars, vs 48)\n")
    birthday(fold_it=False)
    print()
    birthday(fold_it=True)
