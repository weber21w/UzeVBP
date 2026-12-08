#!/usr/bin/env python3
"""Compare the original and optimized UzeVBP synthesis paths sample-for-sample."""
from __future__ import annotations
import copy
import struct
import sys
from pathlib import Path

AUDIO_RATE = 262 * 60
VSU_CHANS = 6
TAPS = (14, 10, 13, 4, 8, 6, 9, 11)


def s8(v: int) -> int:
    v &= 0xFF
    return v - 256 if v & 0x80 else v


def s16(v: int) -> int:
    v &= 0xFFFF
    return v - 65536 if v & 0x8000 else v


def clip(v: int) -> int:
    return max(-128, min(127, v))


class Ch:
    def __init__(self) -> None:
        self.enabled = 0
        self.interval_en = 0
        self.interval_len = 1
        self.interval_timer = 0
        self.lvol = self.rvol = 0
        self.env_en = self.env_dir = self.env_rep = 0
        self.env_val = self.env_reload = 0
        self.env_int = 1
        self.env_timer = 0
        self.mix_amp = 0
        self.fq = self.eff_fq = 0
        self.phase_acc = 0
        self.phase_step = 0
        self.wave_bank = 0xFF
        self.lfsr = 1
        self.noise_phase = 0
        self.noise_step = 0
        self.noise_step_frac = 0
        self.noise_step_whole = 0
        self.tap_bit = 14


class Engine:
    def __init__(self, optimized: bool, clock: int) -> None:
        self.optimized = optimized
        self.ch = [Ch() for _ in range(6)]
        self.wave = [[0] * 32 for _ in range(5)]
        self.mod = [0] * 32
        self.enabled_mask = 0
        self.sweep_control = 0
        self.sweep_enabled = 0
        self.modulation = 0
        self.mod_repeat = 0
        self.mod_pos = 0
        self.sweep_timer = 0
        self.clock = clock
        self.phase_num = (clock // AUDIO_RATE) * 2048 + ((clock % AUDIO_RATE) * 2048) // AUDIO_RATE
        self.noise_num = (self.phase_num // 5) * 16 + ((self.phase_num % 5) * 16) // 5
        self.sweep_unit = self.clocks_to_samples(4800)
        self.interval_unit = self.clocks_to_samples(19200)
        self.env_unit = self.clocks_to_samples(76800)
        self.tick_calls = 0
        self.event_samples = 0

    def clocks_to_samples(self, clocks: int) -> int:
        n = (clocks * AUDIO_RATE + self.clock // 2) // self.clock
        return max(1, min(65535, n))

    def refresh_amp(self, c: Ch) -> None:
        l = c.env_val * c.lvol
        r = c.env_val * c.rvol
        l = (l >> 3) + 1 if l else 0
        r = (r >> 3) + 1 if r else 0
        c.mix_amp = l + r

    def disable(self, idx: int) -> None:
        self.ch[idx].enabled = 0
        self.enabled_mask &= ~(1 << idx)

    def update_step(self, c: Ch, noise: bool) -> None:
        period = 2048 - (c.eff_fq & 0x7FF)
        if noise:
            step = self.noise_num // period
            c.noise_step = step
            c.noise_step_frac = step & 0xFFFF
            c.noise_step_whole = (step >> 16) & 0xFF
        else:
            step = self.phase_num // period
            c.phase_step = step & 0xFFFF if self.optimized else step

    def set_frequency(self, c: Ch, fq: int, noise: bool) -> None:
        c.eff_fq = fq & 0x7FF
        self.update_step(c, noise)

    def sweep_period(self) -> int:
        units = (self.sweep_control >> 4) & 7
        if not units:
            return 0
        n = units * self.sweep_unit
        if self.sweep_control & 0x80:
            n <<= 3
        return n or 1

    def gate(self, idx: int) -> None:
        c = self.ch[idx]
        c.enabled = 1
        self.enabled_mask |= 1 << idx
        c.phase_acc = 0
        c.env_val = c.env_reload
        self.refresh_amp(c)
        c.env_timer = c.env_int * self.env_unit
        c.interval_timer = c.interval_len * self.interval_unit if c.interval_en else 0
        c.lfsr = 1
        c.noise_phase = 0
        self.set_frequency(c, c.fq, idx == 5)
        if idx == 4:
            self.mod_pos = 0
            self.sweep_timer = self.sweep_period()

    def write(self, off: int, val: int) -> None:
        if off < 0xA0:
            if self.enabled_mask:
                return
            self.wave[off >> 5][off & 31] = val & 0x3F
            return
        if 0xA0 <= off < 0x100:
            if not (self.enabled_mask & (1 << 4)):
                self.mod[off & 31] = val
            return
        if 0x100 <= off < 0x160:
            idx = (off - 0x100) >> 4
            reg = off & 0xF
            c = self.ch[idx]
            if reg == 0:
                c.interval_en = 1 if val & 0x20 else 0
                c.interval_len = (val & 0x1F) + 1
                self.gate(idx) if val & 0x80 else self.disable(idx)
            elif reg == 1:
                c.lvol, c.rvol = (val >> 4) & 15, val & 15
                self.refresh_amp(c)
            elif reg == 2:
                c.fq = (c.fq & 0x700) | val
                self.set_frequency(c, c.fq, idx == 5)
            elif reg == 3:
                c.fq = (c.fq & 0xFF) | ((val & 7) << 8)
                self.set_frequency(c, c.fq, idx == 5)
            elif reg == 4:
                c.env_reload = (val >> 4) & 15
                c.env_val = c.env_reload
                c.env_dir = 1 if val & 8 else 0
                c.env_int = (val & 7) + 1
                c.env_timer = c.env_int * self.env_unit
                self.refresh_amp(c)
            elif reg == 5:
                c.env_en = 1 if val & 1 else 0
                c.env_rep = 1 if val & 2 else 0
                if idx == 4:
                    self.modulation = 1 if val & 0x10 else 0
                    self.mod_repeat = 1 if val & 0x20 else 0
                    self.sweep_enabled = 1 if val & 0x40 else 0
                elif idx == 5:
                    c.tap_bit = TAPS[(val >> 4) & 7]
                    c.lfsr = 1
            elif reg == 6:
                bank = val & 15
                c.wave_bank = bank if bank < 5 else 0xFF
            elif reg == 7 and idx == 4:
                self.sweep_control = val
            return
        if off == 0x160 and val & 1:
            for c in self.ch:
                c.enabled = 0
            self.enabled_mask = 0

    def tick_one(self, c: Ch, idx: int) -> None:
        self.tick_calls += 1
        if not c.enabled:
            return
        if c.env_en:
            if not c.env_timer:
                c.env_timer = c.env_int * self.env_unit
            c.env_timer -= 1
            if c.env_timer == 0:
                if c.env_dir:
                    if c.env_val < 15:
                        c.env_val += 1
                    elif c.env_rep:
                        c.env_val = c.env_reload
                else:
                    if c.env_val > 0:
                        c.env_val -= 1
                    elif c.env_rep:
                        c.env_val = c.env_reload
                c.env_timer = c.env_int * self.env_unit
                self.refresh_amp(c)
        if c.interval_en and c.interval_timer:
            c.interval_timer -= 1
            if c.interval_timer == 0:
                self.disable(idx)
                return
        if idx == 4 and self.sweep_enabled and self.sweep_timer:
            self.sweep_timer -= 1
            if self.sweep_timer == 0:
                self.sweep_timer = self.sweep_period()
                if self.modulation:
                    nxt = c.fq + s8(self.mod[self.mod_pos & 31])
                    self.set_frequency(c, nxt & 0x7FF, False)
                    self.mod_pos += 1
                    if self.mod_pos >= 32:
                        if self.mod_repeat:
                            self.mod_pos = 0
                        else:
                            self.sweep_enabled = 0
                else:
                    delta = c.eff_fq >> (self.sweep_control & 7)
                    nxt = c.eff_fq + delta if self.sweep_control & 8 else c.eff_fq - delta
                    nxt = max(0, nxt)
                    if nxt > 0x7FF:
                        self.disable(idx)
                    else:
                        self.set_frequency(c, nxt, False)

    def stable_run(self, maximum: int) -> int:
        run = maximum
        for c in self.ch:
            if not c.enabled:
                continue
            if c.env_en:
                if not c.env_timer:
                    c.env_timer = c.env_int * self.env_unit
                if c.env_timer <= run:
                    run = c.env_timer - 1
            if c.interval_en and c.interval_timer and c.interval_timer <= run:
                run = c.interval_timer - 1
        if self.enabled_mask & 0x10 and self.sweep_enabled and self.sweep_timer and self.sweep_timer <= run:
            run = self.sweep_timer - 1
        return run

    def advance(self, n: int) -> None:
        for c in self.ch:
            if not c.enabled:
                continue
            if c.env_en:
                c.env_timer -= n
            if c.interval_en and c.interval_timer:
                c.interval_timer -= n
        if self.enabled_mask & 0x10 and self.sweep_enabled and self.sweep_timer:
            self.sweep_timer -= n

    def wave_sample(self, c: Ch) -> int:
        if self.optimized:
            c.phase_acc = (c.phase_acc + c.phase_step) & 0xFFFF
            idx = c.phase_acc >> 11
        else:
            c.phase_acc = (c.phase_acc + c.phase_step) & 0xFFFFFFFF
            idx = (c.phase_acc >> 11) & 31
        return self.wave[c.wave_bank][idx] - 32

    def noise_sample(self, c: Ch) -> int:
        if self.optimized:
            old = c.noise_phase
            c.noise_phase = (old + c.noise_step_frac) & 0xFFFF
            steps = (c.noise_step_whole + (1 if c.noise_phase < old else 0)) & 0xFF
        else:
            c.noise_phase += c.noise_step
            steps = (c.noise_phase >> 16) & 0xFF
            c.noise_phase &= 0xFFFF
        for _ in range(steps):
            feedback = ((c.lfsr >> 7) ^ (c.lfsr >> c.tap_bit) ^ 1) & 1
            c.lfsr = ((c.lfsr << 1) & 0x7FFF) | feedback
        return 31 if c.lfsr & 1 else -32

    def render_static(self, count: int) -> bytes:
        out = bytearray()
        for _ in range(count):
            mix = 0
            active = self.enabled_mask
            for idx in range(5):
                c = self.ch[idx]
                if active & (1 << idx) and c.mix_amp and c.wave_bank != 0xFF:
                    mix += (self.wave_sample(c) * c.mix_amp) >> 4
            c = self.ch[5]
            if active & 0x20 and c.mix_amp:
                mix += (self.noise_sample(c) * c.mix_amp) >> 4
            out.append((clip(mix) + 128) & 0xFF)
        return bytes(out)

    def render(self, count: int) -> bytes:
        if not self.optimized:
            out = bytearray()
            for _ in range(count):
                for idx, c in enumerate(self.ch):
                    self.tick_one(c, idx)
                out.extend(self.render_static(1))
            return bytes(out)
        out = bytearray()
        remain = count
        while remain:
            stable = self.stable_run(remain)
            if stable:
                out.extend(self.render_static(stable))
                self.advance(stable)
                remain -= stable
            else:
                self.event_samples += 1
                for idx, c in enumerate(self.ch):
                    self.tick_one(c, idx)
                out.extend(self.render_static(1))
                remain -= 1
        return bytes(out)


def operand_count(op: int) -> int | None:
    if op in (0x30, 0x31, 0x3F, 0x4F, 0x50): return 1
    if 0x32 <= op <= 0x3E: return 1
    if 0x40 <= op <= 0x4E or 0x51 <= op <= 0x5F or 0xA0 <= op <= 0xBF: return 2
    if 0xC0 <= op <= 0xDF: return 3
    if op in (0x90, 0x91, 0x95, 0xE0, 0xE1): return 4
    if op == 0x92: return 5
    if op == 0x93: return 10
    if op == 0x94: return 1
    if 0xE2 <= op <= 0xFF: return 4
    return None


def main(path: Path) -> int:
    raw = path.read_bytes()
    data_rel = struct.unpack_from('<I', raw, 0x34)[0]
    pos = 0x34 + data_rel if data_rel else 0x40
    clock = struct.unpack_from('<I', raw, 0xC4)[0] & 0x3FFFFFFF
    old, new = Engine(False, clock), Engine(True, clock)
    wait_frac = 0
    sample_count = 0
    block = 0
    while pos < len(raw):
        op = raw[pos]; pos += 1
        wait = 0
        if op == 0x66:
            break
        if op == 0x61:
            wait = struct.unpack_from('<H', raw, pos)[0]; pos += 2
        elif op == 0x62: wait = 735
        elif op == 0x63: wait = 882
        elif 0x70 <= op <= 0x7F: wait = (op & 15) + 1
        elif 0x80 <= op <= 0x8F: wait = op & 15
        elif op == 0xC7:
            off = (raw[pos] << 8) | raw[pos + 1]
            val = raw[pos + 2]; pos += 3
            old.write(off, val); new.write(off, val)
        elif op == 0x67:
            assert raw[pos] == 0x66
            size = struct.unpack_from('<I', raw, pos + 2)[0]
            pos += 6 + size
        elif op == 0x68:
            assert raw[pos] == 0x66
            pos += 11
        elif op == 0:
            pass
        else:
            n = operand_count(op)
            if n is None: raise RuntimeError(f'unsupported {op:02x}')
            pos += n
        if wait:
            scaled = wait * AUDIO_RATE + wait_frac
            samples, wait_frac = divmod(scaled, 44100)
            if samples:
                a = old.render(samples)
                b = new.render(samples)
                if a != b:
                    for i, (x, y) in enumerate(zip(a, b)):
                        if x != y:
                            print(f'MISMATCH at sample {sample_count+i}, wait block {block}: {x} != {y}')
                            return 1
                sample_count += samples
                block += 1
    print(f'PASS: {sample_count} output samples match exactly')
    print(f'original automation calls: {old.tick_calls}')
    print(f'optimized automation calls: {new.tick_calls}')
    print(f'optimized event samples: {new.event_samples}')
    if old.tick_calls:
        print(f'automation-call reduction: {100.0*(1-new.tick_calls/old.tick_calls):.2f}%')
    return 0


if __name__ == '__main__':
    raise SystemExit(main(Path(sys.argv[1])))
