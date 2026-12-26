#!/usr/bin/env python3
"""A seed for fuzz_plink: plink_seed.py STEM OUT packs STEM.fam, .bim and .bed.

Two bytes with the sizes of the .fam and the .bim in units of 4, then the three
files, the first two padded with empty lines.
"""
import sys

stem, out = sys.argv[1:]
fam, bim, bed = (open(f"{stem}.{e}", "rb").read() for e in ("fam", "bim", "bed"))
fam, bim = (x + b"\n" * (-len(x) % 4) for x in (fam, bim))
with open(out, "wb") as f:
    f.write(bytes([len(fam) // 4, len(bim) // 4]) + fam + bim + bed)
