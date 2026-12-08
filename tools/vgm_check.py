#!/usr/bin/env python3
"""Check whether a VGM is compatible with the UzeVBP stream parser."""

from __future__ import annotations

import argparse
import struct
import sys
from collections import Counter
from pathlib import Path


def u32(data: bytes, offset: int) -> int:
    if offset + 4 > len(data):
        raise ValueError(f"truncated 32-bit field at 0x{offset:X}")
    return struct.unpack_from("<I", data, offset)[0]


def operand_count(op: int) -> int | None:
    if op in (0x30, 0x31, 0x3F, 0x4F, 0x50):
        return 1
    if 0x32 <= op <= 0x3E:
        return 1
    if 0x40 <= op <= 0x4E or 0x51 <= op <= 0x5F or 0xA0 <= op <= 0xBF:
        return 2
    if 0xC0 <= op <= 0xDF:
        return 3
    if op in (0x90, 0x91, 0x95, 0xE0, 0xE1):
        return 4
    if op == 0x92:
        return 5
    if op == 0x93:
        return 10
    if op == 0x94:
        return 1
    if 0xE2 <= op <= 0xFF:
        return 4
    return None


def inspect(path: Path) -> tuple[bool, str]:
    raw = path.read_bytes()
    if raw[:2] == b"\x1f\x8b":
        return False, "VGZ/gzip compression is not supported"
    if len(raw) < 0x40 or raw[:4] != b"Vgm ":
        return False, "not a VGM file"

    version = u32(raw, 0x08)
    data_rel = u32(raw, 0x34)
    data_pos = 0x34 + data_rel if data_rel else 0x40
    if data_pos >= len(raw):
        return False, f"invalid data offset 0x{data_pos:X}"

    if version < 0x171 or data_pos < 0xC8:
        return False, f"VGM {version:08X}; UzeVBP requires VGM 1.71 VSU headers"

    vsu_clock = u32(raw, 0xC4) & 0x3FFFFFFF
    if not vsu_clock:
        gb_clock = (u32(raw, 0x80) & 0x3FFFFFFF) if data_pos >= 0x84 else 0
        detail = f" (Game Boy clock {gb_clock} Hz)" if gb_clock else ""
        return False, "no Virtual Boy VSU clock in the header" + detail

    pos = data_pos
    waits = 0
    commands: Counter[int] = Counter()
    vsu_writes = 0
    min_addr = 0xFFFF
    max_addr = 0

    while pos < len(raw):
        command_pos = pos
        op = raw[pos]
        pos += 1
        commands[op] += 1

        if op == 0x66:
            seconds = waits / 44100.0
            address_text = (
                f", VSU addresses 0x{min_addr:03X}-0x{max_addr:03X}"
                if vsu_writes
                else ""
            )
            return (
                vsu_writes > 0,
                f"VGM 1.71, VSU {vsu_clock} Hz, {vsu_writes} writes, "
                f"{waits} waits ({seconds:.3f} s){address_text}",
            )

        if op == 0x61:
            if pos + 2 > len(raw):
                return False, f"truncated wait at 0x{command_pos:X}"
            waits += struct.unpack_from("<H", raw, pos)[0]
            pos += 2
            continue
        if op == 0x62:
            waits += 735
            continue
        if op == 0x63:
            waits += 882
            continue
        if 0x70 <= op <= 0x7F:
            waits += (op & 0x0F) + 1
            continue
        if 0x80 <= op <= 0x8F:
            waits += op & 0x0F
            continue

        if op == 0xC7:
            if pos + 3 > len(raw):
                return False, f"truncated VSU write at 0x{command_pos:X}"
            address = (raw[pos] << 8) | raw[pos + 1]
            min_addr = min(min_addr, address)
            max_addr = max(max_addr, address)
            vsu_writes += 1
            pos += 3
            continue

        if op == 0x67:
            if pos + 6 > len(raw) or raw[pos] != 0x66:
                return False, f"malformed data block at 0x{command_pos:X}"
            block_size = u32(raw, pos + 2)
            pos += 6 + block_size
        elif op == 0x68:
            if pos + 11 > len(raw) or raw[pos] != 0x66:
                return False, f"malformed PCM RAM command at 0x{command_pos:X}"
            pos += 11
        elif op == 0x00:
            pass
        else:
            count = operand_count(op)
            if count is None:
                return False, f"undefined command 0x{op:02X} at 0x{command_pos:X}"
            pos += count

        if pos > len(raw):
            return False, f"command 0x{op:02X} overruns the file at 0x{command_pos:X}"

    return False, "stream ended without command 0x66"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    args = parser.parse_args()

    failed = False
    for path in args.files:
        try:
            compatible, detail = inspect(path)
        except (OSError, ValueError) as exc:
            compatible, detail = False, str(exc)
        status = "OK" if compatible else "INCOMPATIBLE"
        print(f"{status}: {path}: {detail}")
        failed |= not compatible
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
