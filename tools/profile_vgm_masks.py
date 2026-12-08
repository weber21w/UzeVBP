#!/usr/bin/env python3
"""Print VSU audible-channel mask frequency for a Virtual Boy VGM."""
from pathlib import Path
import sys
from fastpath_check import analyze_vgm

if len(sys.argv) != 2:
    raise SystemExit("usage: profile_vgm_masks.py FILE.VGM")
counts = analyze_vgm(Path(sys.argv[1]))
total = sum(counts.values())
for mask, count in counts.most_common():
    print(f"0x{mask:02X} {count:8d} {count*100.0/total:7.3f}%")
print(f"total {total}")
