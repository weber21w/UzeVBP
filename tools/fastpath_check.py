#!/usr/bin/env python3
"""Validate the UzeVBP timer and common-mask fast-render dispatch."""
from __future__ import annotations

import collections
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from optimization_check import CachedEngine  # noqa: E402
from compare_renderers import AUDIO_RATE, operand_count  # noqa: E402

FAST_MASKS = {0x00, 0x2F, 0x3F}


def render_and_count(engine: CachedEngine, count: int, masks: collections.Counter[int]) -> None:
    remaining = count
    while remaining:
        stable = engine.stable_run(remaining)
        if stable:
            masks[engine.audible_mask] += stable
            engine.render_static(stable)
            engine.advance(stable)
            remaining -= stable
            continue
        for idx, channel in enumerate(engine.ch):
            engine.tick_one(channel, idx)
        masks[engine.audible_mask] += 1
        engine.render_static(1)
        remaining -= 1


def analyze_vgm(path: Path) -> collections.Counter[int]:
    raw = path.read_bytes()
    data_rel = struct.unpack_from('<I', raw, 0x34)[0]
    pos = 0x34 + data_rel if data_rel else 0x40
    clock = struct.unpack_from('<I', raw, 0xC4)[0] & 0x3FFFFFFF
    engine = CachedEngine(clock)
    wait_frac = 0
    masks: collections.Counter[int] = collections.Counter()

    while pos < len(raw):
        op = raw[pos]
        pos += 1
        wait = 0
        if op == 0x66:
            break
        if op == 0x61:
            wait = struct.unpack_from('<H', raw, pos)[0]
            pos += 2
        elif op == 0x62:
            wait = 735
        elif op == 0x63:
            wait = 882
        elif 0x70 <= op <= 0x7F:
            wait = (op & 15) + 1
        elif 0x80 <= op <= 0x8F:
            wait = op & 15
        elif op == 0xC7:
            off = (raw[pos] << 8) | raw[pos + 1]
            value = raw[pos + 2]
            pos += 3
            engine.write(off, value)
        elif op == 0x67:
            if raw[pos] != 0x66:
                raise AssertionError('bad data block marker')
            size = struct.unpack_from('<I', raw, pos + 2)[0]
            pos += 6 + size
        elif op == 0x68:
            pos += 11
        elif op == 0:
            pass
        else:
            size = operand_count(op)
            if size is None:
                raise AssertionError(f'unsupported opcode 0x{op:02X}')
            pos += size

        if wait:
            samples, wait_frac = divmod(wait * AUDIO_RATE + wait_frac, 44100)
            render_and_count(engine, samples, masks)

    return masks


def validate_source(root: Path) -> None:
    source = (root / 'UzeVBP.c').read_text()
    makefile = (root / 'default/Makefile').read_text()

    required = [
        r'if\(\+\+ptime_frame >= 50u\)',
        r'PrintByte\(PTIME_X\+8,PTIME_Y,\(u8\)\(ptime_frame<<1\),1\)',
        r'PROJECT_CFLAGS = \$\(CFLAGS\)',
        r'vsu_write\(page, addr, data\)',
    ]
    text = source + '\n' + makefile
    for pattern in required:
        if not re.search(pattern, text):
            raise AssertionError(f'missing source pattern: {pattern}')

    cases = {int(value, 16) for value in re.findall(r'case 0x([0-9A-Fa-f]{2})u: vbp_render_fast_', source)}
    if cases != FAST_MASKS - {0x00}:
        raise AssertionError(f'fast mask cases differ: {sorted(cases)}')


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    vgm = Path(sys.argv[1]) if len(sys.argv) > 1 else root / 'default/TELEROB1.VGM'
    validate_source(root)
    masks = analyze_vgm(vgm)
    total = sum(masks.values())
    covered = sum(count for mask, count in masks.items() if mask in FAST_MASKS)
    coverage = covered * 100.0 / total
    if coverage < 69.0:
        raise AssertionError(f'fast-path coverage only {coverage:.3f}%')
    print('PASS: exact UzeMOD/Uze2A03 timer increment and draw calls present')
    print(f'PASS: compact dominant-mask fast paths cover {covered}/{total} samples ({coverage:.3f}%)')
    print('top masks:', ', '.join(f'0x{k:02X}:{v}' for k, v in masks.most_common(8)))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
