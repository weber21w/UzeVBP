#include "player_common/title_scroll.h"
#include <avr/io.h>
#include <avr/pgmspace.h>
#include <stdlib.h>
#include <string.h>
#include <uzebox.h>
#include <spiram.h>
#include <petitfatfs/pffconf.h>
#include <petitfatfs/diskio.h>
#include <petitfatfs/pff.h>
#include "data/tiles.inc"

/* ========= externs provided by platform ========= */
extern u8 ram_tiles[];
extern u8 vram[];
extern u8 mix_buf[];
extern BYTE rcv_spi(void);
extern volatile u8 mix_bank;
extern u16 joypad1_status_lo,joypad1_status_hi,joypad2_status_lo,joypad2_status_hi;

/* ========= SD / SPI macros ========= */
#define SD_DESELECT()   PORTD |=  (1<<6)
#ifdef __AVR__
#define Wait200ns()     asm volatile("lpm\n\tlpm\n\t")
#else
#define Wait200ns()     do { } while(0)
#endif

/* ========= UI layout ========= */
#define SD_WORK_BYTES           256u
#define CONT_BTN_W              16
#define CONT_BAR_X              40
#define CONT_BAR_W              (13*CONT_BTN_W)
#define CONT_BTN_H              CONT_BTN_W
#define CONT_BAR_Y              0

#define TILE_CURSOR             129
#define TILE_WIN_TLC            (TILE_CURSOR+1)
#define TILE_WIN_TRC            (TILE_WIN_TLC+1)
#define TILE_WIN_BLC            (TILE_WIN_TRC+3)
#define TILE_WIN_BRC            (TILE_WIN_BLC+1)
#define TILE_WIN_TBAR           (TILE_WIN_TRC+1)
#define TILE_WIN_BBAR           (TILE_WIN_TBAR+1)
#define TILE_WIN_LBAR           (TILE_WIN_BRC+1)
#define TILE_WIN_RBAR           (TILE_WIN_LBAR+1)
#define TILE_WIN_SCRU           (TILE_WIN_RBAR+1)
#define TILE_WIN_SCRD           (TILE_WIN_SCRU+1)

/* ========= player state flags ========= */
#define PS_LOADED   1
#define PS_PLAYING  2
#define PS_PAUSE    8
#define PS_DRAWN    32

#define PTIME_X     (SCREEN_TILES_H-9)
#define PTIME_Y     2

/* Match the UzeMOD / Uze2A03 row-2 split exactly: title at columns 5..22,
   timer at columns 23..31. */
#define SONG_TITLE_X               (CONT_BAR_X/8)
#define CURRENT_TITLE_LEN PLAYER_TITLE_BYTES
#define SONG_TITLE_VISIBLE_CHARS PLAYER_TITLE_COLUMNS
#define SONG_TITLE_HOLD_START PLAYER_TITLE_HOLD
#define SONG_TITLE_SCROLL_RATE PLAYER_TITLE_RATE
#define SONG_TITLE_GAP PLAYER_TITLE_GAP
#define PLAYER_RENDER_LINES         24u  /* controls + title/timer row */

#define DEFAULT_COLOR_MASK  0b00000111

/* ========= globals (intentionally kept here) ========= */
static FATFS fs;
static u8   work_buf[SD_WORK_BYTES];
static u8   cony = 2;
static u32  detected_ram;
static u16  oldpad, pad;
static u8   play_state = 0;
static u8   masterVolume = 64;
static u16  total_files;
static u16  current_file_index;
static u8   playlist_valid;

/* Kept in AVR SRAM so title animation never interrupts the sequential VGM
   SPI-RAM stream.  Cost: 68 bytes including scroll state. */
static char current_title[CURRENT_TITLE_LEN];
static u8   song_title_len;
static u8   song_title_scroll;
static u8   song_title_hold;
static u8   song_title_tick;

static u8 ff_mul = 1; // 1x normal, 2x fast-forward

static const u8 bad_masks[] PROGMEM = {
    0,1,2,3,8,9,10,11,16,17,18,19,24,25,26,27,64,65,66,67,72,73,74,75,80,81,82,83,88,89,90,91,
};

/* ========= audio/stream constants ========= */
#define SAMPLES_PER_FRAME   262u
#define AUDIO_RATE_HZ       (SAMPLES_PER_FRAME*60u) // 15720 Hz
#define DIR_ENTRY_BYTES     32UL
#define VGM_BASE_ADDR       0x001000UL  /* reserves 128 directory entries */
#define DIR_MAX_ENTRIES     (VGM_BASE_ADDR / DIR_ENTRY_BYTES)

#define UZEVBP_EEPROM_ID    33

/* ========= time counters ========= */
u8 ptime_min, ptime_sec, ptime_frame;

/* ========= stream/cache types ========= */
typedef struct {
    u32 base, size, pos;  // file base in RAM, total size, current offset (0..size)
    u8  bank;             // current physical bank (base+pos >> 16)
    u16 off;              // current 16-bit offset within bank
    u8  seq_open;         // 1 if we have an active SpiRamSeqRead session
} VgmSeq;
static VgmSeq vgs;

/* ========= VSU (Virtual Boy Sound Unit) channel state ========= */
#define VSU_CHANS 6

typedef struct {
    u8  enabled;
    u8  interval_en;
    u8  interval_len;     /* SxINT bits 0..4, stored as 1..32 units */
    u16 interval_timer;   /* output samples until automatic stop */

    u8  lvol, rvol;       /* 0..15 */
    u8  env_en, env_dir, env_rep;
    u8  env_val;          /* 0..15 current */
    u8  env_reload;       /* EV0 initial level */
    u8  env_int;          /* EV0 bits 0..2, stored as 1..8 units */
    u8  mix_amp;          /* cached envelope*left/right mono gain */
    u16 env_timer;        /* output samples until next envelope step */

    u16 fq;               /* programmed 11-bit frequency */
    u16 eff_fq;           /* sweep/modulation-adjusted frequency */
    u16 phaseAcc;         /* waveform phase modulo one 32-sample cycle */
    u16 phaseStep;        /* phase increment modulo one cycle */
    u8  wave_offset;      /* bank*32, or 0xFF for an invalid bank */

    u16 lfsr;             /* 15-bit noise shift register */
    u16 noise_phase;      /* fractional LFSR-step accumulator */
    u16 noise_step_frac;  /* fractional part of LFSR steps/sample */
    u8  noise_step_whole; /* whole LFSR steps/sample */
    u8  tap_bit;          /* cached feedback tap bit */
} VBChan;

static VBChan ch[VSU_CHANS];
static s8 vsu_wave[5][32];
static s8 vsu_wave_mix[5][32]; /* cached (wave * channel gain) >> 4 */
static u8 vsu_mod[32];
static u8 vsu_sweep_control;
static u8 vsu_sweep_enabled;
static u8 vsu_modulation;
static u8 vsu_mod_repeat;
static u8 vsu_mod_pos;
static u16 vsu_sweep_timer;
static u8  vsu_enabled_mask;
static u8  vsu_audible_mask;
static u8  vsu_step_dirty_mask;
static s8  vsu_noise_mix_lo, vsu_noise_mix_hi;
static u32 vsu_clock_hz = 5000000UL;
static u32 vsu_phase_num_q16;
static u32 vsu_noise_num_q16;
static u16 vsu_interval_unit_samples;
static u16 vsu_envelope_unit_samples;
static u16 vsu_sweep_unit_samples;

/* ========= VGM playback state ========= */
static u32 vgm_size = 0;

static u16 vgm_samples_to_event = 0;
static u8  VBP_PLAYING = 0;
static u8  VBP_LOOPING = 0;

static u32 vgmLoopOfs      = 0;
static u16 vgm_wait_44k    = 0;  // pending time in 44.1k "samples"
static u16 vgm_wait_frac  = 0;  /* 44.1 kHz -> output-rate remainder */
static u8  vgmEnded        = 0;

u16 seeks_per_frame = 0;

/* ========= VB timing ========= */
#define DEFAULT_VSU_CLOCK   5000000UL

/* ========= FUNCTION DECLARATIONS ========= */

/* ---- Entry points / main loop ---- */
static void Intro(void);
static void update_vbp(void);
int        main(void);

/* ---- Player control (VB VGM) ---- */
static u8  start_vgm(u8 looping);
static void SilenceBuffer(void);

/* ---- VGM stream helpers ---- */
static inline void vgm_stream_open(u32 base_addr, u32 file_size, u32 start_off);
static inline void vgm_disown_seq(void);
static inline void vgm_seek(u32 abs_off);
static inline u8   vgm_getc(void);
static inline u16  vgm_get16le(void);
static inline u32  vgm_get32le(void);
static inline void vgm_skip(u32 n);

static inline void vgm_feed_until_wait(void);
static inline u16  vgm_get_wait_as_audio_samples(void);

/* ---- SD/PFF → SPI RAM loader ---- */
static FRESULT load_vgm(u32 name_pos, u8 reload);

/* ---- VSU helpers / synthesis ---- */
static inline void vsu_update_wave_step(VBChan *c);
static inline void vsu_update_noise_step(VBChan *c);
static inline void vsu_gate_on(u8 chx);
static inline void vsu_reset_state(void);

/* Compact VGM write: off = 0x000.. (waves/registers) */
static inline void vsu_write(u8 page, u8 addr, u8 val);

/* ---- Mix helpers ---- */
static inline s8  soft_clip_s8(s16 x);
static inline u8 wave_index(VBChan *c);
static inline s8 noise_sample_mix(VBChan *c);
static inline void vsu_refresh_output(u8 idx);
static inline void vsu_apply_dirty_steps(void);

static inline void vbp_tick_automation(VBChan *c, u8 idx);
static inline u16 vbp_stable_automation_run(u16 max_samples);
static inline void vbp_advance_automation(u16 samples);
static inline s16 vbp_mix_one_sample_mask(u8 active);
static inline void vbp_render_generic(u8 *out, u16 nsmps, u8 active);
static inline void vbp_render_static(u8 *out, u16 nsmps);
static inline void vbp_render_chunk(u8 *out, u16 nsmps);

/* ---- UI / Input and small utilities ---- */
static void InputDeviceHandler(void);
static void UpdateCursor(u8 ylimit);
static void PlayerInterface(void);

static void DrawWindow(u8 x, u8 y, u8 w, u8 h,
                       const char *title, const char *lb, const char *rb);
static void UMPrintChar(u8 x, u8 y, char c);
static void UMPrint(u8 x, u8 y, const char *s);
static u8   ButtonHit(u8 x, u8 y, u8 w, u8 h);
static void BuildFallbackTitleFromName(u32 name_pos);
static u8   ExtractLoadedVgmTitle(void);
static void ResetSongTitleScroll(void);
static u8   UpdateSongTitleScroll(void);
static void UpdateCurrentTitleFromLoadedVGM(u32 name_pos);
static void PrintSongTitle(u8 x, u8 y, u8 len);

/* ---- Preferences ---- */
static void LoadPreferences(void);
static void SavePreferences(void);

/* ---- Directory / file browser helpers ---- */
static u8   IsRootDir(void);
static void PreviousDir(void);
static void NextDir(char *s);
static u8   LoadDirData(void);
static u8   BuildFilePath(u32 name_pos, char *dst, u16 capacity);
static u8   PlayFileIndex(u16 index);
static void PlayAdjacentFile(s8 direction);
static void FileSelectWindow(void);

/* ---- SPI RAM string helpers ---- */
static void SpiRamWriteStringEntryFlash(u32 pos, const char *s);
static void SpiRamWriteStringEntry(u32 pos, char prefix, char *s);
static u16  SpiRamStringLen(u32 pos);
static u8   SpiRamPrintString(u8 x, u8 y, u32 pos, u8 invert, u8 fill);

