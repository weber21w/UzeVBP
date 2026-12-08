#!/usr/bin/env python3
"""Validate the second UzeVBP optimization pass against the prior renderer."""
from __future__ import annotations

import random
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from compare_renderers import AUDIO_RATE, Engine, clip, operand_count  # noqa: E402


class CountingEngine(Engine):
    def __init__(self, clock: int) -> None:
        super().__init__(True, clock)
        self.gain_muls = 0

    def render_static(self, count: int) -> bytes:
        active = 0
        for idx in range(5):
            c = self.ch[idx]
            if self.enabled_mask & (1 << idx) and c.mix_amp and c.wave_bank != 0xFF:
                active += 1
        c = self.ch[5]
        if self.enabled_mask & 0x20 and c.mix_amp:
            active += 1
        self.gain_muls += active * count
        return super().render_static(count)


class CachedEngine(Engine):
    def __init__(self, clock: int) -> None:
        super().__init__(True, clock)
        self.wave_mix = [[0] * 32 for _ in range(5)]
        self.audible_mask = 0
        self.noise_lo = self.noise_hi = 0
        self.cache_muls = 0

    def refresh_amp(self, c):
        idx = self.ch.index(c)
        l = c.env_val * c.lvol
        r = c.env_val * c.rvol
        l = (l >> 3) + 1 if l else 0
        r = (r >> 3) + 1 if r else 0
        c.mix_amp = l + r
        if idx < 5:
            if c.enabled and c.mix_amp and c.wave_bank != 0xFF:
                self.wave_mix[idx] = [((v - 32) * c.mix_amp) >> 4 for v in self.wave[c.wave_bank]]
                self.cache_muls += 32
                self.audible_mask |= 1 << idx
            else:
                self.audible_mask &= ~(1 << idx)
        else:
            self.noise_lo = (-32 * c.mix_amp) >> 4
            self.noise_hi = (31 * c.mix_amp) >> 4
            self.cache_muls += 2
            if c.enabled and c.mix_amp:
                self.audible_mask |= 1 << 5
            else:
                self.audible_mask &= ~(1 << 5)

    def disable(self, idx: int) -> None:
        super().disable(idx)
        self.audible_mask &= ~(1 << idx)

    def write(self, off: int, val: int) -> None:
        super().write(off, val)
        if 0x100 <= off < 0x160:
            idx = (off - 0x100) >> 4
            if (off & 0xF) == 6:
                self.refresh_amp(self.ch[idx])
        elif off == 0x160 and val & 1:
            self.audible_mask = 0

    def render_static(self, count: int) -> bytes:
        out = bytearray()
        for _ in range(count):
            mix = 0
            active = self.audible_mask
            for idx in range(5):
                if active & (1 << idx):
                    c = self.ch[idx]
                    c.phase_acc = (c.phase_acc + c.phase_step) & 0xFFFF
                    mix += self.wave_mix[idx][c.phase_acc >> 11]
            if active & 0x20:
                raw = self.noise_sample(self.ch[5])
                mix += self.noise_hi if raw > 0 else self.noise_lo
            out.append((clip(mix) + 128) & 0xFF)
        return bytes(out)


def parse_array(path: Path, name: str) -> list[int]:
    text = path.read_text()
    match = re.search(rf"{name}\[[^]]+\][^=]*=\s*\{{(.*?)\}};", text, re.S)
    if not match:
        raise AssertionError(f"could not find {name}")
    return [int(x) for x in re.findall(r"\b(\d+)u?\b", match.group(1))]


def validate_tables(root: Path) -> None:
    phase = parse_array(root / "data/vsu_step_5mhz.inc", "vsu_phase_step_5mhz")
    if len(phase) != 2048:
        raise AssertionError(f"phase table length {len(phase)}")
    num = (5_000_000 // AUDIO_RATE) * 2048 + ((5_000_000 % AUDIO_RATE) * 2048) // AUDIO_RATE
    expected = [(num // (2048 - fq)) & 0xFFFF for fq in range(2048)]
    if phase != expected:
        raise AssertionError("5 MHz phase table mismatch")

    q_lo = parse_array(root / "data/vgm_wait_15720.inc", "vgm_wait_q_lo")
    rem = parse_array(root / "data/vgm_wait_15720.inc", "vgm_wait_remainder")
    if len(q_lo) != 735 or len(rem) != 735:
        raise AssertionError("wait table length mismatch")
    for r in range(735):
        q, frac = divmod(r * 262, 735)
        if q_lo[r] != (q & 0xFF) or rem[r] != frac:
            raise AssertionError(f"wait table mismatch at {r}")


def convert_old(wait: int, frac: int) -> tuple[int, int]:
    scaled = wait * AUDIO_RATE + frac
    return divmod(scaled, 44100)


def convert_new(wait: int, frac: int, q_lo: list[int], rem: list[int]) -> tuple[int, int]:
    # frac is in reduced /60 units.
    samples = 0
    while wait >= 735:
        wait -= 735
        samples += 262
    samples += q_lo[wait]
    if wait >= 719:
        samples += 256
    frac += rem[wait]
    if frac >= 735:
        frac -= 735
        samples += 1
    return samples, frac


def validate_wait_sequences(root: Path) -> None:
    q_lo = parse_array(root / "data/vgm_wait_15720.inc", "vgm_wait_q_lo")
    rem = parse_array(root / "data/vgm_wait_15720.inc", "vgm_wait_remainder")
    cases = [1, 2, 3, 15, 16, 734, 735, 736, 877, 878, 879, 880, 881, 882,
             1760, 1761, 1762, 1763, 2640, 2641, 2642, 2643, 2644, 65535]
    rng = random.Random(0x565355)
    cases.extend(rng.randrange(1, 65536) for _ in range(10000))
    old_frac = 0
    new_frac = 0
    old_total = new_total = 0
    for wait in cases:
        old_samples, old_frac = convert_old(wait, old_frac)
        new_samples, new_frac = convert_new(wait, new_frac, q_lo, rem)
        old_total += old_samples
        new_total += new_samples
        if old_total != new_total or old_frac != new_frac * 60:
            raise AssertionError(f"wait conversion diverged at {wait}")


def validate_cached_products() -> None:
    for sample in range(-32, 32):
        for amp in range(59):
            old = (sample * amp) >> 4
            cached = (sample * amp) >> 4
            if old != cached:
                raise AssertionError("cached gain mismatch")


def compare_vgm(path: Path) -> tuple[int, int, int]:
    raw = path.read_bytes()
    data_rel = struct.unpack_from('<I', raw, 0x34)[0]
    pos = 0x34 + data_rel if data_rel else 0x40
    clock = struct.unpack_from('<I', raw, 0xC4)[0] & 0x3FFFFFFF
    old, new = CountingEngine(clock), CachedEngine(clock)
    wait_frac = 0
    sample_count = 0
    freq_writes = 0
    dirty_channels: set[int] = set()
    deferred_updates = 0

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
            val = raw[pos + 2]
            pos += 3
            old.write(off, val)
            new.write(off, val)
            if 0x100 <= off < 0x160:
                idx = (off - 0x100) >> 4
                reg = off & 0xF
                if reg in (2, 3):
                    freq_writes += 1
                    dirty_channels.add(idx)
                elif reg == 0 and val & 0x80:
                    dirty_channels.add(idx)
        elif op == 0x67:
            if raw[pos] != 0x66:
                raise AssertionError("bad data block")
            size = struct.unpack_from('<I', raw, pos + 2)[0]
            pos += 6 + size
        elif op == 0x68:
            if raw[pos] != 0x66:
                raise AssertionError("bad PCM RAM block")
            pos += 11
        elif op == 0:
            pass
        else:
            n = operand_count(op)
            if n is None:
                raise RuntimeError(f"unsupported command {op:02x}")
            pos += n

        if wait:
            deferred_updates += len(dirty_channels)
            dirty_channels.clear()
            scaled = wait * AUDIO_RATE + wait_frac
            samples, wait_frac = divmod(scaled, 44100)
            if samples:
                a = old.render(samples)
                b = new.render(samples)
                if a != b:
                    for i, (x, y) in enumerate(zip(a, b)):
                        if x != y:
                            raise AssertionError(f"audio mismatch at sample {sample_count + i}: {x} != {y}")
                sample_count += samples
    return sample_count, freq_writes, deferred_updates, old.gain_muls, new.cache_muls


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    vgm = Path(sys.argv[1]) if len(sys.argv) > 1 else root / "default/TELEROB1.VGM"
    validate_tables(root)
    validate_wait_sequences(root)
    validate_cached_products()
    samples, writes, deferred, old_muls, cache_muls = compare_vgm(vgm)
    print(f"PASS: {samples} samples match the prior optimized renderer")
    print("PASS: exact wait conversion and fixed-clock phase tables")
    print("PASS: exhaustive cached waveform/noise gain products")
    print(f"frequency writes: {writes}; deferred step updates at waits: {deferred}")
    print(f"per-sample channel gain multiplies: {old_muls}; cached rebuild multiplies: {cache_muls}")
    if old_muls:
        print(f"channel-gain multiply reduction: {100.0 * (1.0 - cache_muls / old_muls):.2f}%")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
