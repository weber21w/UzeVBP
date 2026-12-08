# Development pass

This pass replaced the temporary VSU decoder with the standard compact VGM/VSU register map and corrected the playback pipeline.

## Playback

- Corrected the five waveform banks, modulation RAM, six channel blocks, and `SSTOP` address.
- Replaced the placeholder frequency interpretation with VSU clock/frequency-period conversion.
- Added envelope, interval, sweep/modulation, noise tap, and waveform-write-lock behavior.
- Advanced the noise LFSR with a fractional fixed-point clock accumulator instead of coarse whole-sample stepping.
- Corrected envelope timing to its separate 76,800-clock unit.
- Made VGM parsing event-accurate so writes after a wait are not applied early.
- Preserved fractional wait conversion between 44.1 kHz VGM time and the 15,720 Hz Uzebox buffer rate.
- Added bounded parsing and skipping for defined VGM command families and data blocks.
- Added VGM header, data-offset, loop-offset, and VSU-clock validation.

## Storage and browser

- Reserved independent SPI RAM regions for directory entries, VGM data, path state, and the displayed filename.
- Fixed file writes that cross a 64 KiB SPI RAM bank boundary.
- Added detected-RAM file-size enforcement.
- Fixed loading files from subdirectories by constructing a full path for `pf_open`.
- Added a bounded SD-card ready wait so an unresponsive card cannot trap the program forever.
- Added previous, restart, and next-file controls.
- Fixed pause/resume state and player rendering restoration after leaving the browser.
- Limited browser and title strings to their display widths.
- Added Super Mouse signed-delta clamping.
- Corrected the extended Super Mouse X/Y sign-bit decoding and accepted mouse clicks from either controller port.
- Added delays between SD mount retries and silenced both audio banks before direct previous/next loads.

## Memory and build

- Removed unused stream/cache mirrors and the 512-byte VSU register mirror.
- Replaced the 524-byte signed accumulator with one 256-byte browser/path/SD work buffer, saving 268 bytes of static RAM.
- Fixed an AVR-specific loader bug where `sizeof(pointer)` reduced each Petit FatFs read to two bytes.
- Disabled unused stock synth channels and default wave tables with `NO_CHANNELS` and `INCLUDE_DEFAULT_WAVES=0`.
- Adopted UzeMOD's temporary one-line rendering budget while synthesizing each audio bank.
- Removed unused UART kernel buffers from the Makefile.
- Corrected project metadata and added stricter compiler warnings.
- The latest pass removes another 268 bytes of source-level static RAM; exact AVR usage must be confirmed with the target toolchain.

## Custom mixer link fix

UzeVBP now links `UzeVBPSoundMixer.s`, derived from the working UzeMOD custom
mixer, instead of the kernel `soundMixerVsync.s`. The local mixer owns
`mix_buf`, `mix_pos`, and `mix_bank`, so their availability no longer depends on
kernel conditional assembly when `NO_CHANNELS=1`. The object has a unique name
to prevent a stale `soundMixerVsync.o` or `soundMixerCustom.o` from satisfying
the Make dependency.

## Playback performance pass

The VSU renderer was restructured to reduce the work performed while the
one-line rendering guard is active:

- Envelope, interval, sweep, and modulation automation is now advanced in
  spans between real events. The original implementation called all six
  automation handlers before every output sample.
- Wavetable phase uses the equivalent low 16-bit phase accumulator. Only bits
  11-15 select a waveform entry, so the discarded upper bits never affected
  output.
- Noise fixed-point stepping is split into whole and fractional fields,
  replacing a 32-bit add, shift, and mask in every active noise sample.
- Envelope/left/right gain is cached when a relevant register or envelope event
  changes. It is no longer recalculated twice per active channel per sample.
- An enabled-channel mask replaces repeated six-channel scans in waveform-lock
  and modulation-lock checks and gives the renderer a quick active-channel
  snapshot.
- Wave-bank selection stores a byte offset instead of requiring a bank multiply
  in the sample loop.
- The five wavetable channels are explicitly unrolled in the inner sample loop.
- Unchanged timer fields are no longer rewritten to VRAM every frame.
- The optimized channel structure is approximately 35 bytes smaller in AVR
  SRAM after accounting for the new enabled mask.

`tools/compare_renderers.py` reproduces both the previous and optimized
synthesis paths. On `default/TELEROB1.VGM`, all 647,243 output samples match
exactly at the default volume. Automation-handler calls fall from 3,883,458 to
20,556, a 99.47 percent reduction.

## Scrolling GD3 title pass

- Reads the first GD3 string (English track title) from the fully loaded VGM.
- Falls back to the selected 8.3 filename when GD3 metadata is missing or invalid.
- Uses the full 18-tile field between the controls and timer.
- Holds the first title position for 120 frames, advances one character every
  eight frames, and inserts a three-space gap before wrapping.
- Stores the active 63-character title in AVR SRAM. This costs 68 bytes with
  scroll state but avoids breaking the sequential SPI-RAM VGM read whenever
  the title moves.
- Redraws the title only when the scroll offset changes. Short titles are drawn
  once and remain stationary.
- Bounds-checks the GD3 offset, signature, declared data length, file length,
  and UTF-16LE character reads. Non-ASCII characters use `?` because the
  current font has no Unicode glyphs.


## Title-height and second performance pass

- Normal playback now restores exactly 24 scanlines rather than 16. The title
  and timer occupy tile row 2 (scanlines 16-23), so 16 lines could never show
  them. Twenty-four lines is the minimum complete viewport and matches UzeMOD.
- The one-line overrun viewport is selected immediately after input processing,
  before optional title/UI redraw work, increasing the time available for the
  next audio bank.
- Each of the five wavetable channels now has a 32-byte pre-scaled waveform
  cache. Gain is applied only when volume, envelope, gate, or waveform selection
  changes; the inner sample loop performs a signed lookup and addition instead
  of an 8x8 multiply and shift. Noise high/low contributions are cached too.
- `default/TELEROB1.VGM` drops from 3,005,044 per-sample channel-gain
  multiplications to 86,498 cache-rebuild multiplications, a 97.12 percent
  reduction, with byte-for-byte identical output.
- A 4 KiB PROGMEM table supplies exact waveform phase increments for the fixed
  5 MHz Virtual Boy VSU clock. Unusual non-5-MHz logs retain the calculated
  division fallback.
- Frequency low/high writes are marked dirty and consolidated at the next wait,
  avoiding duplicate step updates when a log writes both bytes before audio can
  advance. On the reference track, 5,538 frequency-byte writes become 4,172
  consolidated channel updates.
- VGM timing uses the exact reduced ratio 262/735. Flash tables replace the
  previous 32-bit multiply, divide, and modulo for every wait command.
- The five waveform banks are stored already centered as signed -32..31 values.
- The master-volume default path is selected outside the sample loop, removing
  a compare/branch from every output sample.
- Extended 16-bit mouse-axis data is clocked only when at least one controller
  port reports the mouse signature. Ordinary joypad use skips that fixed delay.

The added lookup tables occupy 6,301 bytes of flash. The pre-scaled waveform
cache and masks add approximately 164 bytes of SRAM, partly offset by reducing
`vgm_wait_44k` from 32 to 16 bits. Final AVR totals must be confirmed by `make`.


## Superseded all-mask third performance pass

- Restored the Uze2A03 timer cadence and display exactly: 50 sub-second ticks,
  rendered as even hundredths (`00`, `02`, ... `98`), with rollover at 60
  seconds and 99 minutes. Cached fields preserve the same display while
  avoiding unnecessary VRAM writes.
- Deferred scrolling-title VRAM updates until after audio generation and after
  restoring the normal 24-line viewport. This shortens the interval during
  which the one-line overrun guard is active.
- Added specialized span renderers for the dense channel masks most often used
  by VSU music. They choose the channel set once per span, keep waveform phase
  and step values local, and remove five channel-mask tests plus repeated
  structure loads/stores from each covered sample.
- The specialized masks cover 647,044 of 647,243 samples (99.969 percent) in
  `TELEROB1.VGM`; uncommon masks retain the exact generic renderer.
- Reworked compact VSU writes to dispatch on the already-separated address page
  and low byte, reducing 16-bit comparisons and address construction across the
  11,160-write reference stream.
- Unrolled dirty frequency-step application so only marked channels execute an
  update.
- Cached both joypad values during cursor processing rather than calling
  `ReadJoypad` again for mouse detection.
- This all-mask `-O3` configuration was superseded after it overflowed the
  ATmega644 text region. See the flash-balanced pass below.


## Flash-balanced fast-path pass

- The previous 13-mask `-O3` build overflowed ATmega644 program flash by 4,720 bytes.
- Retained only the two dominant span renderers, masks `0x2F` and `0x3F`.
  They cover 454,039 of 647,243 samples (70.150 percent) in the included VGM.
- Every other mask continues through the exact cached generic renderer.
- Restored normal `-O2` plus `-mcall-prologues` for `UzeVBP.c`.
- Kept the high-value shared optimizations: event-spanned automation, cached
  waveform/noise gain, fixed-clock phase table, table-driven waits, deferred
  frequency updates, compact VSU dispatch, and post-audio title drawing.
- A like-for-like host object comparison reduced the application text from
  61,902 to 45,938 bytes (15,964 bytes). This is a comparative host metric,
  not the final AVR memory total.
- Added `tools/profile_vgm_masks.py` so a difficult VGM can be profiled and a
  future fast path chosen from its actual dominant mask rather than guessed.


## Exact UzeMOD/Uze2A03 timer correction

- Restores `PTIME_X` to `SCREEN_TILES_H-9` and the title start to
  `CONT_BAR_X/8`, matching the reference columns exactly.
- Uses the reference 50-step per-frame timer increment without an added rate
  accumulator.
- Uses the reference draw order: template, fraction, seconds, minutes, then
  both `:` characters. This is required because `PrintByte()` writes three
  cells right-to-left and otherwise overwrites the separators with leading
  zeroes.
- `tools/timer_check.py` verifies both separator writes occur after every
  `PrintByte()` call.
