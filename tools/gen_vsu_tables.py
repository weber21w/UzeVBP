#!/usr/bin/env python3
"""Generate fixed-clock VSU phase and exact VGM wait conversion tables."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "data"
AUDIO_RATE = 262 * 60
VSU_CLOCK = 5_000_000


def write_phase_table() -> None:
    num = (VSU_CLOCK // AUDIO_RATE) * 2048 + ((VSU_CLOCK % AUDIO_RATE) * 2048) // AUDIO_RATE
    vals = [(num // (2048 - fq)) & 0xFFFF for fq in range(2048)]
    out = DATA / "vsu_step_5mhz.inc"
    with out.open("w", newline="\n") as f:
        f.write("/* Generated phase increments for the Virtual Boy fixed 5 MHz VSU clock. */\n")
        f.write("static const u16 vsu_phase_step_5mhz[2048] PROGMEM = {\n")
        for i in range(0, len(vals), 16):
            f.write("    " + ",".join(f"{v}u" for v in vals[i:i + 16]) + ",\n")
        f.write("};\n")


def write_wait_table() -> None:
    q_lo, rem = [], []
    for r in range(735):
        q, frac = divmod(r * 262, 735)
        q_lo.append(q & 0xFF)
        rem.append(frac)
    out = DATA / "vgm_wait_15720.inc"
    with out.open("w", newline="\n") as f:
        f.write("/* Exact reduced-ratio 44.1 kHz -> 15,720 Hz wait conversion. */\n")
        f.write("static const u8 vgm_wait_q_lo[735] PROGMEM = {\n")
        for i in range(0, len(q_lo), 24):
            f.write("    " + ",".join(f"{v}u" for v in q_lo[i:i + 24]) + ",\n")
        f.write("};\n\nstatic const u16 vgm_wait_remainder[735] PROGMEM = {\n")
        for i in range(0, len(rem), 16):
            f.write("    " + ",".join(f"{v}u" for v in rem[i:i + 16]) + ",\n")
        f.write("};\n")


def main() -> None:
    write_phase_table()
    write_wait_table()
    print("Generated VSU phase and VGM wait tables")


if __name__ == "__main__":
    main()
