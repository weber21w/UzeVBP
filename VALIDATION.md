# Validation

## Exact reference timer and balanced fast paths

- The timer increment and display now match UzeMOD/Uze2A03 exactly.
- `tools/timer_check.py` verifies the 50-step counter, title columns 5..22,
  timer columns 23..31, and that both colon writes occur after all three
  `PrintByte()` calls.
- The compact 0x2F and 0x3F render fast paths remain enabled.

## Passed

- Second performance-pass validation on `default/TELEROB1.VGM`:
  - All 647,243 samples match the prior optimized renderer exactly.
  - Per-sample channel-gain multiplications fall from 3,005,044 to 86,498
    cache-rebuild multiplications, a 97.12 percent reduction.
  - All 2,048 fixed-5-MHz phase-step entries match the original division.
  - Exact reduced-ratio wait conversion matches the former 44,100-denominator
    conversion over boundary cases and 10,000 deterministic random waits.
  - Cached waveform/noise products were exhaustively checked for every VSU
    sample value and every possible cached channel gain.
  - 5,538 frequency-byte writes consolidate to 4,172 channel step updates at
    wait boundaries on the reference stream.
- The player viewport is 24 scanlines, fully covering tile row 2 where the GD3
  title and timer are drawn.

- Scrolling-title validation:
  - `default/TELEROB1.VGM` yields the GD3 title `Basham`.
  - The visible field is 18 characters.
  - The initial hold is 120 frames, movement is one character per eight frames,
    and the wrap gap is three spaces.
  - Missing or invalid GD3 metadata falls back to the directory filename.
- Optimized-renderer equivalence test on `default/TELEROB1.VGM`:
  - All 647,243 output samples match the previous renderer exactly at the default volume.
  - Automation calls fell from 3,883,458 to 20,556.
  - Only 3,426 output samples required a per-sample automation event pass.
  - Randomized span-timer tests passed for 5,000 channel-state cases.
  - Randomized 16-bit waveform-phase and split noise-step equivalence tests passed.
- GCC and Clang host-side syntax checks pass with warnings treated as errors, including the scrolling-title pass.
- Clang static analysis reports no defects after the performance pass.
- GCC strict host-side syntax check with `-Wall -Wextra -Wstrict-prototypes -Wmissing-prototypes`.
- Re-ran GCC strict host-side syntax checking after the UzeMOD-reference pass.
- Verified that all SD reads now use the explicit 256-byte work-buffer size rather than `sizeof(pointer)`.
- Verified the Super Mouse sign mapping against the updated UzeMOD implementation.
- Clang static analyzer with no reported defects.
- Host playback harness on `default/TELEROB1.VGM`:
  - Parsed the complete stream and reached command `0x66`.
  - Produced 647,243 output samples, matching `floor(1,815,741 × 15,720 / 44,100)`.
  - Produced 635,500 non-silent samples.
- Synthetic parser coverage stream:
  - Exercised the supported fixed-length command families, VGM data blocks, PCM RAM skip, VSU writes, and waits.
  - Reached the end of stream and produced 1,431 samples.
- `vgm/SPIROU-1.VGM` was rejected as expected because it is a Game Boy DMG log without a Virtual Boy VSU clock.
- `tools/vgm_check.py default/TELEROB1.VGM` reports:

```text
OK: default/TELEROB1.VGM: VGM 1.71, VSU 5000000 Hz, 11160 writes, 1815741 waits (41.173 s), VSU addresses 0x000-0x155
```

## AVR build

A clean source checkout builds against unmodified upstream Uzebox commit
`0d8af44` with AVR GCC 5.4.0. The normal Makefile build completes and uses
54,500 bytes of flash and 2,363 bytes of static SRAM.

`default/Makefile` enables `NO_CHANNELS=1` and links the player-owned
`UzeVBPSoundMixer.s`, which supplies the PCM ring buffer and output path.
No kernel patches are required.

The reference-stream results above were recorded locally; the reference music
files are not part of this source repository.

## Warning cleanup pass

The project Makefile now keeps `-Wstrict-prototypes` enabled for `UzeVBP.c`,
while compiling the legacy Uzebox kernel translation units with
`-Wno-strict-prototypes`. Kernel headers are included as system headers for the
application compile, preventing legacy declarations from obscuring warnings in
project code. The stock Mode 3 `SCREEN_TILES_H * TILE_WIDTH == 256` sprite
initializer warning is suppressed only for `uzeboxVideoEngine.c`; UzeVBP
explicitly initializes its cursor sprite before use.

The generated graphics resources may be emitted as either `char` or `unsigned
char` by different `gconvert` revisions. Explicit read-only casts at the three
Uzebox graphics API boundaries remove those signedness warnings without changing
data or generated files.

## Shared-title and single-UZE update

The current build uses 55,478 bytes flash and 2,363 bytes static SRAM against
unmodified upstream `0d8af44`. The title reader and scroll timing use the common
headers shipped with PSG, GBP, WSP and POKEY. The default packrom dependency is
`vgm/TELEROB1.VGM`; only `UZEVBP.UZE` is required on the SD card.

A 128 KiB AVR emulator run verifies the exact embedded bytes in SPI RAM, the
GD3 title `Basham`, active audio/timer and shared scroll cadence. A fresh source
checkout produces an identical UZE.
