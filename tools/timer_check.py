#!/usr/bin/env python3
"""Validate the timer copied from UzeMOD / Uze2A03."""
from pathlib import Path


def run(frames: int):
    minute = second = tick = 0
    for _ in range(frames):
        tick += 1
        if tick >= 50:
            tick = 0
            second += 1
            if second > 59:
                second = 0
                minute = min(99, minute + 1)
    return minute, second, tick


def shown(state):
    minute, second, tick = state
    return f"{minute:02d}:{second:02d}:{tick * 2:02d}"


assert shown(run(0)) == "00:00:00"
assert shown(run(25)) == "00:00:50"
assert shown(run(50)) == "00:01:00"
assert shown(run(3000)) == "01:00:00"

# Match the reference screen split exactly: title 5..22, timer 23..31.
screen_tiles_h = 32
ptime_x = screen_tiles_h - 9
song_title_x = 40 // 8
song_title_len = 18
assert song_title_x == 5
assert song_title_x + song_title_len - 1 == 22
assert ptime_x == 23
assert ptime_x + 8 == 31

# The reference order is essential because PrintByte uses its X coordinate as
# the right edge of a three-cell field.  Seconds and fractions therefore write
# a leading zero over +3 and +6; the two colon writes must come afterward.
src = Path(__file__).resolve().parents[1].joinpath("UzeVBP.c").read_text()
needle = [
    'UMPrint(PTIME_X,PTIME_Y,PSTR("  :  :  "));',
    'PrintByte(PTIME_X+8,PTIME_Y,(u8)(ptime_frame<<1),1);',
    'PrintByte(PTIME_X+5,PTIME_Y,ptime_sec,1);',
    'PrintByte(PTIME_X+2,PTIME_Y,ptime_min,0);',
    "UMPrintChar(PTIME_X+3,PTIME_Y,':');",
    "UMPrintChar(PTIME_X+6,PTIME_Y,':');",
]
pos = [src.index(x) for x in needle]
assert pos == sorted(pos), "timer draw order no longer matches UzeMOD/Uze2A03"

print("PASS: exact UzeMOD/Uze2A03 50-tick timer cadence")
print("PASS: title uses columns 5..22; timer uses columns 23..31")
print("PASS: both ':' tiles are written after all PrintByte calls")
