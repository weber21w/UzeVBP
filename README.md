# UzeVBP

UzeVBP is an Uzebox player for uncompressed Virtual Boy VSU music logs in the VGM format. It loads a selected file from an SD card into expansion SPI RAM and synthesizes the six VSU channels into the Uzebox audio buffer.

## Current playback support

- VGM 1.71 Virtual Boy VSU streams using command `0xC7`
- Five shared 32-sample waveform banks and the modulation table
- Five wavetable channels plus the noise channel
- Left/right levels folded to mono
- Frequency, interval stop, envelope, sweep, modulation, noise taps, waveform write protection, and master stop
- Loop offsets
- Wait commands `0x61`, `0x62`, `0x63`, `0x70`-`0x7F`, and `0x80`-`0x8F`
- Safe skipping of defined commands for other sound chips and VGM data blocks
- GD3 track-title display with an 18-character scrolling field and filename fallback

UzeVBP rejects files without a VGM 1.71 VSU clock. `.VGZ` files are not decompressed and must be converted to uncompressed `.VGM` first.

The repository contains the player source, graphics, host tools and a bundled VSU VGM input at `vgm/TELEROB1.VGM`.

## Hardware

- Uzebox
- FAT16/FAT32 SD card
- Expansion SPI RAM

The first 4 KiB of SPI RAM is reserved for the directory list and the last 512 bytes for browser state. The remaining capacity stores the selected VGM. A 64 KiB module therefore accepts files up to roughly 60 KiB; a 128 KiB module accepts files up to roughly 124 KiB.

## Controls

Move the on-screen cursor with a controller D-pad or a Super Mouse on either port. Activate a button with `Y` or the left mouse button.

From left to right, the player buttons are:

1. Previous compatible file in the current directory
2. Restart the current file
3. Pause or resume
4. Play or resume
5. Fast-forward while held
6. Next compatible file in the current directory
7. Open the SD-card browser
8. Unused spacer
9. Volume down
10. Volume up
11. Previous color skin
12. Next color skin
13. Save the color preference

## Checking VGM files

A host-side checker is included:

```bash
python3 tools/vgm_check.py path/to/track.vgm
```

It validates the header and walks the complete command stream using the same command lengths accepted by the player. The title test verifies GD3 extraction and the scrolling cadence:

```bash
python3 tools/title_check.py path/to/track.vgm
```


## Performance

The player now renders 24 scanlines during normal playback, which is the
minimum height that includes the two-row control bar and the title/timer row.
During audio-bank generation it temporarily selects the one-line overrun guard.

The renderer uses event-spanned VSU automation, pre-scaled per-channel waveform
caches, 16-bit wave phase, split noise stepping, exact table-driven VGM wait
conversion, a fixed-5-MHz phase-step table, and two dominant-channel-mask span
renderers. The application is built at the normal AVR `-O2` setting with
`-mcall-prologues`; this restores substantial ATmega644 flash margin compared with the
overflowing all-mask build. The included comparison tools verify the optimized core against the
previous renderer:

```bash
python3 tools/compare_renderers.py path/to/track.vgm
python3 tools/optimization_check.py path/to/track.vgm
python3 tools/fastpath_check.py path/to/track.vgm
python3 tools/profile_vgm_masks.py path/to/track.vgm
```

For the local reference stream, all 647,243 samples match exactly. The first pass
reduces automation-call overhead by 99.47 percent. The second pass reduces
per-sample channel-gain multiplications from 3,005,044 to 86,498 cached-table
rebuild multiplications, a 97.12 percent reduction. The fixed VSU table also
removes normal wavetable pitch divisions, and wait conversion no longer uses
32-bit multiply/divide/modulo operations. The compact fast renderers cover 70.150 percent of the included track's
samples. All other channel combinations use the exact cached generic path.
This preserves most of the benefit of local phase/step variables without the
large flash cost of duplicating a renderer for every common mask.

The playback timer now copies UzeMOD/Uze2A03 exactly: a 50-step sub-second counter displayed as `00, 02, ... 98`, with the title in columns 5-22 and the timer in columns 23-31. `PrintByte()` writes a three-cell field right-to-left, so both `:` characters are explicitly redrawn after all three number fields on every timer update. Title-scroll VRAM updates still occur after audio generation.

## Building

Place the project at `uzebox-master/demos/UzeVBP`, then build from `default`:

```bash
cd uzebox-master/demos/UzeVBP/default
make clean
make
```

The Makefile expects the standard Uzebox kernel at `../../../kernel` and tools such as `gconvert` and `packrom` under `../../../bin`. Use upstream Uzebox commit `0d8af44` or newer, which provides `NO_CHANNELS` support. The player supplies its own PCM mixer and requires no kernel patches.

The build uses packrom's `dependency=` support to embed `vgm/TELEROB1.VGM` after the padded program. Override the source with `make BUNDLED_VGM=/path/to/song.vgm`.

Copy only **`UZEVBP.UZE`** to the SD-card root and launch it; the bundled track plays automatically. No separate runtime music/data file is required. The file browser can still select additional optional VGM files.

A clean build against that upstream kernel uses 55,478 bytes of flash and 2,363 bytes of static SRAM (AVR GCC 5.4.0).

## Known limitations

- Audio is synthesized at the Uzebox output-sample rate rather than with a cycle-exact VSU core.
- Stereo VSU output is folded to mono.
- The S5 frequency-byte modulation lock hardware quirk is not emulated.
- GD3 titles are limited to printable ASCII in the current tile font; other UTF-16 characters are displayed as `?`.
- Network browsing and search use the shared UNFS client.

## Shared metadata and title display

The identical headers in [`player_common/`](player_common/README.md) are shared with UzePSG, UzeVBP, UzeGBP, UzeWSP and UzePOKEY. VGM files use the same bounds-checked GD3 reader; metadata-free files fall back to their selected filename. Titles use an 18-column field, a 120-frame initial hold, one step per eight frames, and a three-space wrap gap. The common code allocates no persistent text buffer; each player retains its own storage and audio path.

## Shared networking

Open the SD browser and press **R** to browse the player’s UNFS music mount.
Use UNTool to configure the saved Wi-Fi/account/TLS connection. Search includes
filenames, embedded GD3 metadata and curated server descriptions; for example,
`author:alice` or `game:demo`. Transfers pause audio and validate packet and file
checksums. Cancelling a partial download reloads the bundled fallback.

`make -C default PLAYER_NETWORK=0` omits networking and its UART buffers.
The default uses 115200 baud temporarily; `PLAYER_NETWORK_BAUD=9600` keeps the
saved baud. Build flags, the PCM backend, GD3 decoding, title scrolling and the
network browser are maintained together in [player_common](player_common/README.md).
Every repository includes its own copy and builds with the unmodified upstream
kernel. Deploy only the padded `.uze`; packrom appends its bundled data using
`dependency=`. No separate runtime data file is required.

## Keyboard, mouse and joypad input

Port 1 accepts a joypad or SNES/Hyperkin mouse. Port 2 accepts an Uzebox keyboard
interface, or a second joypad/mouse. Mouse buttons and movement work on either
port; a mouse on port 1 can be used with the keyboard on port 2.

- **Arrows:** move the pointer; **Enter/Space:** activate the pointed control.
- **O:** open the bundled/SD browser; **Escape:** close the browser or cancel.
- **N:** open Network from the SD browser. In Network, **S** opens search
  and **Page Up/Page Down** change pages. Type the query directly; **Enter**
  accepts, **Backspace/Delete** erases, and **Escape** restores the old query.
- Shift and Caps Lock work for text, including punctuation such as `author:`.

Keyboard polling runs once per VSync and cannot relatch the controller bus
between a mouse's standard and extended words. Mouse events use separate UI
bits so a click cannot also become joypad X/A. The input implementation and
decoder are shared in `player_common/player_input.*` and `player_keyboard.*`.
Only the single padded `.uze` is needed on the SD card.
