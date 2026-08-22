#!/usr/bin/env python3
"""
crashdecode - symbolize an ESP32 panic / watchdog dump against a firmware ELF.

Built for hackmesh: when a crafted packet knocks over a victim node, paste its
serial crash dump here and get function names + file:line back. Handles both
RISC-V panics (ESP32-C6/C3/H2/P4 -- MEPC/RA + register dump) and Xtensa
backtraces (ESP32/S2/S3 -- "Backtrace: 0x..:0x.." / PC/A0), so it works on the
C6 nodes we crash *and* on our own S3 boards.

It does NOT need the .elf to belong to hackmesh -- point it at the *victim's*
stock Meshtastic build (same version + board). Get that ELF either by building
stock Meshtastic for that env locally, or with --fetch (best-effort download
from the meshtastic/firmware GitHub releases).

Usage:
    # paste the dump on stdin
    pbpaste | ./crashdecode.py --elf firmware.elf
    ./crashdecode.py --elf firmware.elf < dump.txt
    ./crashdecode.py --elf firmware.elf --dump dump.txt

    # just see what addresses were parsed, no symbolization
    ./crashdecode.py --no-resolve < dump.txt

    # try to grab the matching stock ELF automatically
    ./crashdecode.py --fetch --version 2.7.15 --board heltec-ct62 < dump.txt

Stdlib only. Toolchains are located from PATH and ~/.platformio/packages.
"""

import argparse
import glob
import os
import re
import subprocess
import sys

# --- terminal colors (disabled when not a tty) ------------------------------
_TTY = sys.stdout.isatty()


def c(s, code):
    return f"\033[{code}m{s}\033[0m" if _TTY else s


def bold(s):
    return c(s, "1")


def dim(s):
    return c(s, "2")


def red(s):
    return c(s, "31")


def green(s):
    return c(s, "32")


def yellow(s):
    return c(s, "33")


def cyan(s):
    return c(s, "36")


# --- reset reasons ----------------------------------------------------------
# From the ROM banner "rst:0xNN (NAME)". We mostly rely on the NAME the ROM
# prints, but keep a hint table for the ones that matter to us.
RESET_HINTS = {
    "TG0_WDT_HPSYS": "Timer Group 0 watchdog (task/interrupt WDT) -- CPU stuck, "
    "interrupts starved. Classic deadlock / busy-wait signature.",
    "TG1_WDT_HPSYS": "Timer Group 1 watchdog -- CPU stuck.",
    "RTC_WDT": "RTC watchdog -- boot or deep hang.",
    "RTC_SW_CPU_RST": "Software-requested reboot (esp_restart / our reboot cmd) "
    "-- usually NOT a crash.",
    "SW_CPU_RST": "Software reset.",
    "TG0WDT_SYS": "Timer Group 0 system watchdog -- CPU stuck.",
    "INT_WDT": "Interrupt watchdog -- an ISR or critical section ran too long.",
    "LP_WDT": "Low-power watchdog.",
    "PANIC": "Panic handler (exception).",
}

# RISC-V mcause (interrupt bit stripped) -> meaning, for the common faults.
MCAUSE = {
    0x1: "Instruction access fault",
    0x2: "Illegal instruction",
    0x5: "Load access fault",
    0x7: "Store/AMO access fault",
    0xB: "Environment call from M-mode",
}


# --- architecture detection -------------------------------------------------
def detect_arch(text):
    """Return ('riscv'|'xtensa', chip_string) best-effort."""
    m = re.search(r"ESP-ROM:esp32([a-z0-9]*)", text)
    chip = ("esp32" + m.group(1)) if m else None
    if chip:
        if chip in ("esp32c6", "esp32c3", "esp32c2", "esp32h2", "esp32p4"):
            return "riscv", chip
        return "xtensa", chip
    # Fall back on register-name / format tells.
    # NOTE: "register dump:" appears in BOTH families' dumps — only the
    # RISC-V CSR names are distinctive.
    if re.search(r"\bMEPC\b|\bMTVEC\b|\bMCAUSE\b", text):
        return "riscv", None
    if re.search(r"\bBacktrace:\s*0x|\bEXCVADDR\b|\bEPC1\b|Guru Meditation", text):
        return "xtensa", None
    return None, None


# --- toolchain discovery ----------------------------------------------------
def _pkg_bins(pattern):
    home = os.path.expanduser("~")
    roots = [
        os.path.join(home, ".platformio", "packages"),
        os.path.join(home, ".espressif", "tools"),
    ]
    hits = []
    for r in roots:
        hits += glob.glob(os.path.join(r, "**", "bin", pattern), recursive=True)
    return hits


def find_addr2line(arch, chip, override=None):
    if override:
        return override
    if arch == "riscv":
        candidates = ["riscv32-esp-elf-addr2line"]
    else:
        # Prefer a chip-specific name, then the generic esp toolchain.
        candidates = []
        if chip:
            candidates.append(f"xtensa-{chip}-elf-addr2line")
        candidates += ["xtensa-esp32s3-elf-addr2line", "xtensa-esp-elf-addr2line",
                       "xtensa-esp32-elf-addr2line"]
    # 1) anything on PATH
    for name in candidates:
        p = which(name)
        if p:
            return p
    # 2) platformio / espressif package dirs
    for name in candidates:
        hits = _pkg_bins(name)
        if hits:
            return sorted(hits)[-1]  # newest-ish
    return None


def which(name):
    for d in os.environ.get("PATH", "").split(os.pathsep):
        p = os.path.join(d, name)
        if os.path.isfile(p) and os.access(p, os.X_OK):
            return p
    return None


# --- address extraction -----------------------------------------------------
# Code lives in these windows on the ESP32 family. We use one wide filter and
# let addr2line reject anything bogus (it prints "?? ??:0").
CODE_LO, CODE_HI = 0x40000000, 0x44000000

HEXWORD = re.compile(r"0x([0-9a-fA-F]{8})")
# Note the (?<!Saved ) guard so "Saved PC:" (a ROM-banner field, handled
# separately) isn't mistaken for the panic-handler's "PC :" register.
NAMED = re.compile(r"(?<!Saved )\b(MEPC|RA|EPC1|PC|A0)\b\s*:?\s*0x([0-9a-fA-F]{8})")


def in_code(v):
    return CODE_LO <= v < CODE_HI


def extract(text, arch):
    """
    Return (ordered_frames, meta) where ordered_frames is a list of
    (addr:int, label:str) with the most-likely fault site first.
    """
    meta = {}

    # reset reason
    m = re.search(r"rst:0x[0-9a-fA-F]+\s*\(([A-Z0-9_]+)\)", text)
    if m:
        meta["reset"] = m.group(1)
    m = re.search(r"Saved PC:0x([0-9a-fA-F]{8})", text)
    if m:
        meta["saved_pc"] = int(m.group(1), 16)
    m = re.search(r"MCAUSE\s*:?\s*0x([0-9a-fA-F]+)", text)
    if m:
        meta["mcause"] = int(m.group(1), 16)
    m = re.search(r"MTVAL\s*:?\s*0x([0-9a-fA-F]{8})", text)
    if m:
        meta["mtval"] = int(m.group(1), 16)

    frames = []
    seen = set()

    def add(v, label):
        if v in seen or not in_code(v):
            return
        seen.add(v)
        frames.append((v, label))

    # 1) named registers, in priority order (MEPC/PC first = the fault site)
    named = {}
    for reg, hexv in NAMED.findall(text):
        named.setdefault(reg.upper(), int(hexv, 16))
    for reg in ("MEPC", "PC", "EPC1"):
        if reg in named:
            add(named[reg], f"{reg} (fault PC)")
    for reg in ("RA", "A0"):
        if reg in named:
            add(named[reg], f"{reg} (caller)")
    if "saved_pc" in meta:
        add(meta["saved_pc"], "Saved PC (ROM)")

    # 2) Xtensa "Backtrace: 0xPC:0xSP 0xPC:0xSP ..." -- first of each pair is PC
    if arch == "xtensa":
        bt = re.search(r"Backtrace:\s*((?:0x[0-9a-fA-F]+:0x[0-9a-fA-F]+\s*)+)", text)
        if bt:
            for i, pair in enumerate(bt.group(1).split()):
                pc = pair.split(":")[0]
                try:
                    add(int(pc, 16), f"backtrace[{i}]")
                except ValueError:
                    pass

    # 3) stack scan -- any code-range word in a "Stack memory"/dump region.
    #    Poor-man's backtrace when no explicit frames are present.
    stack = text
    sm = re.search(r"Stack memory:(.*)", text, re.S)
    if sm:
        stack = sm.group(1)
    for hexv in HEXWORD.findall(stack):
        add(int(hexv, 16), "stack")

    meta["named"] = named
    return frames, meta


# --- symbolization ----------------------------------------------------------
def resolve(a2l, elf, addrs):
    """Run addr2line once for all addresses; return list of resolved strings."""
    cmd = [a2l, "-pfiaC", "-e", elf] + [hex(a) for a in addrs]
    out = subprocess.run(cmd, capture_output=True, text=True)
    if out.returncode != 0:
        raise RuntimeError(out.stderr.strip() or "addr2line failed")
    # -i (inline) can emit multiple lines per address; -a prefixes each *top*
    # frame with "0xADDR: ". Split on those address markers to regroup.
    lines = [ln for ln in out.stdout.splitlines() if ln.strip()]
    groups, cur = [], []
    for ln in lines:
        if re.match(r"^0x[0-9a-fA-F]+:", ln):
            if cur:
                groups.append(cur)
            cur = [ln]
        else:
            cur.append(ln)
    if cur:
        groups.append(cur)
    return groups


def is_useful(group):
    """True if addr2line actually found a symbol (not '?? ??:0')."""
    joined = " ".join(group)
    return "??" not in joined


# --- optional ELF fetch -----------------------------------------------------
def fetch_elf(version, board, dest_dir):
    """Best-effort: grab a matching .elf asset from meshtastic/firmware releases."""
    import json
    import urllib.request

    api = "https://api.github.com/repos/meshtastic/firmware/releases?per_page=100"
    try:
        req = urllib.request.Request(api, headers={"User-Agent": "crashdecode"})
        with urllib.request.urlopen(req, timeout=20) as r:
            releases = json.load(r)
    except Exception as e:
        raise RuntimeError(f"GitHub API query failed: {e}")

    ver = version.lstrip("v")
    want_board = board.lower().replace("_", "-")
    for rel in releases:
        if ver not in (rel.get("tag_name", "") + rel.get("name", "")):
            continue
        for asset in rel.get("assets", []):
            name = asset["name"].lower()
            if name.endswith(".elf") and want_board in name.replace("_", "-"):
                os.makedirs(dest_dir, exist_ok=True)
                path = os.path.join(dest_dir, asset["name"])
                url = asset["browser_download_url"]
                print(dim(f"  downloading {asset['name']} ..."), file=sys.stderr)
                req = urllib.request.Request(url, headers={"User-Agent": "crashdecode"})
                with urllib.request.urlopen(req, timeout=120) as r, open(path, "wb") as f:
                    f.write(r.read())
                return path
    raise RuntimeError(
        f"no .elf asset found for version={version} board={board}. "
        "Meshtastic doesn't publish debug ELFs for every board -- build stock "
        "Meshtastic for that env locally to get firmware.elf (see README)."
    )


# --- main -------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(
        description="Symbolize an ESP32 crash/watchdog dump against a firmware ELF.")
    ap.add_argument("--elf", help="path to the matching firmware .elf")
    ap.add_argument("--dump", help="read dump from this file (default: stdin)")
    ap.add_argument("--addr2line", help="override addr2line binary")
    ap.add_argument("--no-resolve", action="store_true",
                    help="only parse & print addresses, don't symbolize")
    ap.add_argument("--all", action="store_true",
                    help="show every frame, incl. unresolved stack noise")
    ap.add_argument("--max", type=int, default=40, help="max frames to resolve")
    ap.add_argument("--fetch", action="store_true",
                    help="try to download the matching stock ELF")
    ap.add_argument("--version", help="firmware version for --fetch (e.g. 2.7.15)")
    ap.add_argument("--board", help="board id for --fetch (e.g. heltec-ct62)")
    args = ap.parse_args()

    text = open(args.dump).read() if args.dump else sys.stdin.read()
    if not text.strip():
        sys.exit("crashdecode: empty input (paste the serial dump on stdin)")

    arch, chip = detect_arch(text)
    print(bold("crashdecode"))
    print(f"  arch     : {cyan(arch or 'unknown')}" + (f"  ({chip})" if chip else ""))

    frames, meta = extract(text, arch)

    if "reset" in meta:
        name = meta["reset"]
        hint = RESET_HINTS.get(name, "")
        col = red if "WDT" in name or name == "PANIC" else yellow
        print(f"  reset    : {col(name)}")
        if hint:
            print(dim(f"             {hint}"))
    if "mcause" in meta:
        mc = meta["mcause"] & 0x7FFFFFFF
        irq = " (interrupt)" if meta["mcause"] & 0x80000000 else ""
        print(f"  mcause   : {hex(meta['mcause'])}  {MCAUSE.get(mc, '?')}{irq}")
    if "mtval" in meta:
        print(f"  mtval    : {hex(meta['mtval'])}  (faulting address)")
    if "saved_pc" in meta:
        print(f"  saved pc : {hex(meta['saved_pc'])}")

    if not frames:
        sys.exit(red("\nno code addresses found -- is this an ESP32 panic dump?"))

    print(f"\n  parsed {len(frames)} candidate address(es):")
    for a, label in frames[:args.max]:
        print(f"    {hex(a)}  {dim(label)}")

    if args.no_resolve:
        return

    # locate ELF
    elf = args.elf
    if not elf and args.fetch:
        if not (args.version and args.board):
            sys.exit("--fetch needs --version and --board")
        elf = fetch_elf(args.version, args.board,
                        os.path.join(os.path.dirname(__file__), "elf-cache"))
        print(green(f"  fetched  : {elf}"))
    if not elf:
        print(yellow(
            "\nno --elf given; showing raw addresses only.\n"
            "Provide the victim's matching firmware.elf (same version+board):\n"
            "  build stock Meshtastic for that env, then re-run with --elf .pio/build/<env>/firmware.elf\n"
            "  or try:  --fetch --version <ver> --board <board>"))
        return
    if not os.path.isfile(elf):
        sys.exit(f"crashdecode: ELF not found: {elf}")

    a2l = find_addr2line(arch, chip, args.addr2line)
    if not a2l:
        sys.exit(red(
            f"crashdecode: no addr2line for arch={arch}. Install the "
            f"{'riscv32-esp-elf' if arch == 'riscv' else 'xtensa-esp32s3-elf'} "
            "toolchain (PlatformIO installs it under ~/.platformio/packages)."))
    print(f"  addr2line: {dim(a2l)}")
    print(f"  elf      : {dim(elf)}\n")

    addrs = [a for a, _ in frames[:args.max]]
    labels = [l for _, l in frames[:args.max]]
    try:
        groups = resolve(a2l, elf, addrs)
    except RuntimeError as e:
        sys.exit(red(f"crashdecode: {e}"))

    print(bold("  === symbolized ==="))
    shown = 0
    for label, group in zip(labels, groups):
        if not args.all and not is_useful(group) and label == "stack":
            continue
        shown += 1
        head = group[0]
        mark = ""
        if "fault PC" in label:
            mark = red("  <-- FAULT")
        elif "caller" in label:
            mark = yellow("  <-- caller")
        # first line already has "0xADDR: func"; append our label
        print(f"  {head}   {dim('['+label+']')}{mark}")
        for extra in group[1:]:
            print(f"        {dim(extra)}  (inlined)")
    if shown == 0:
        print(dim("  (nothing resolved -- likely wrong ELF: version/board must match "
                  "the victim exactly)"))
    print()


if __name__ == "__main__":
    main()
