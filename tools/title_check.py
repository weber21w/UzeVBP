#!/usr/bin/env python3
"""Check GD3 title extraction and the UzeVBP scrolling-title cadence."""
from __future__ import annotations

import argparse
from pathlib import Path

VISIBLE = 18
HOLD = 120
RATE = 8
GAP = 3
MAX_TITLE = 63


def read_u32le(data: bytes, off: int) -> int:
    if off < 0 or off + 4 > len(data):
        raise ValueError(f"32-bit read outside file at 0x{off:X}")
    return int.from_bytes(data[off:off + 4], "little")


def extract_title(data: bytes) -> str | None:
    if len(data) < 0x20 or data[:4] != b"Vgm ":
        return None
    rel = read_u32le(data, 0x14)
    if not rel:
        return None
    gd3 = 0x14 + rel
    if gd3 + 12 > len(data) or data[gd3:gd3 + 4] != b"Gd3 ":
        return None
    text_len = min(read_u32le(data, gd3 + 8), len(data) - gd3 - 12)
    pos = gd3 + 12
    end = pos + text_len
    chars: list[str] = []
    while pos + 1 < end and len(chars) < MAX_TITLE:
        lo, hi = data[pos], data[pos + 1]
        pos += 2
        if lo == 0 and hi == 0:
            break
        chars.append(chr(lo) if hi == 0 and 32 <= lo < 127 else "?")
    return "".join(chars) or None


def window(title: str, offset: int) -> str:
    if len(title) <= VISIBLE:
        return title.ljust(VISIBLE)
    cycle = title + (" " * GAP)
    return "".join(cycle[(offset + i) % len(cycle)] for i in range(VISIBLE))


def validate_scroll() -> None:
    title = "A LONG VIRTUAL BOY TRACK TITLE"
    offset = tick = 0
    hold = HOLD
    changed: list[int] = []
    for frame in range(1, HOLD + RATE * 4 + 1):
        if offset == 0 and hold:
            hold -= 1
            continue
        tick += 1
        if tick < RATE:
            continue
        tick = 0
        offset += 1
        if offset >= len(title) + GAP:
            offset = 0
            hold = HOLD
        changed.append(frame)
    expected = [HOLD + RATE * n for n in range(1, 5)]
    if changed[:4] != expected:
        raise AssertionError(f"scroll cadence {changed[:4]} != {expected}")
    if window(title, 0) == window(title, 1):
        raise AssertionError("scroll window did not advance")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("vgm", type=Path)
    args = parser.parse_args()

    data = args.vgm.read_bytes()
    title = extract_title(data)
    validate_scroll()
    print(f"OK: title={title!r}, visible={VISIBLE}, hold={HOLD}, rate={RATE}, gap={GAP}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
