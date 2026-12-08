#include "UzeVBP.h"
#include "data/vsu_step_5mhz.inc"
#include "data/vgm_wait_15720.inc"

/* -------------------- Utility -------------------- */

static void SilenceBuffer(void){
    for(u16 i=0; i<SAMPLES_PER_FRAME*2u; i++)
        mix_buf[i] = 0x80;
}

static u8 SdWaitReadyAndRelease(void){
    u16 timeout = 0xFFFFu;
    while(timeout--){
        if(rcv_spi() == 0xFFu){
            SD_DESELECT();
            return 1;
        }
    }
    SD_DESELECT();
    return 0;
}

/* -------------------- VGM stream I/O -------------------- */

static inline void vgm_stream_open(u32 base_addr, u32 file_size, u32 start_off){
    vgs.base = base_addr;
    vgs.size = file_size;
    vgs.pos  = (start_off < file_size) ? start_off : (file_size ? file_size-1 : 0);

    u32 phys = vgs.base + vgs.pos;
    vgs.bank = (u8)(phys >> 16);
    vgs.off  = (u16)(phys & 0xFFFF);

    SpiRamSeqReadStart(vgs.bank, vgs.off);
    vgs.seq_open = 1;

}

static inline void vgm_disown_seq(void){
    if(vgs.seq_open){
        SpiRamSeqReadEnd();
        vgs.seq_open = 0;
    }
}


static inline void vgm_seek(u32 abs_off){
    if(abs_off > vgs.size) abs_off = vgs.size;
    if(abs_off == vgs.size){
        vgm_disown_seq();
        vgs.pos = abs_off;
        vgs.off = (u16)((vgs.base + abs_off) & 0xFFFFu);
        vgs.bank = (u8)((vgs.base + abs_off) >> 16);
        return;
    }

    u32 phys = vgs.base + abs_off;
    u8  nb   = (u8)(phys >> 16);
    u16 noff = (u16)(phys & 0xFFFF);

    if(!vgs.seq_open || nb != vgs.bank || noff != vgs.off){
        vgm_disown_seq();
        SpiRamSeqReadStart(nb, noff); seeks_per_frame++;
        vgs.seq_open = 1;
    }
    vgs.pos  = abs_off;
    vgs.bank = nb;
    vgs.off  = noff;
}

static inline u8 vgm_getc(void){
    if(!vgs.seq_open) vgm_seek(vgs.pos);

    u8 b = SpiRamSeqReadU8();
    vgs.pos++;

    if(++vgs.off == 0){ // crossed 64K boundary
        SpiRamSeqReadEnd();
        if(vgs.pos < vgs.size){
            vgs.bank++;
            SpiRamSeqReadStart(vgs.bank, 0); seeks_per_frame++;
        }else{
            vgs.seq_open = 0;
        }
    }
    return b;
}

static inline u16 vgm_get16le(void){
    u16 lo = (u16)vgm_getc();
    return (u16)(lo | ((u16)vgm_getc() << 8));
}

static inline u32 vgm_get32le(void){
    u32 b0 = (u32)vgm_getc();
    u32 b1 = (u32)vgm_getc();
    u32 b2 = (u32)vgm_getc();
    u32 b3 = (u32)vgm_getc();
    return b0 | (b1<<8) | (b2<<16) | (b3<<24);
}

static inline void vgm_skip(u32 n){
    if(n <= 8 && vgs.seq_open){
        while(n--) (void)vgm_getc();
    }else{
        vgm_seek(vgs.pos + n);
    }
}

/* -------------------- Small math -------------------- */

static inline s8 soft_clip_s8(s16 x){
    if (x > 127)  x = 127;
    if (x < -128) x = -128;
    return (s8)x;
}

/* -------------------- VGM feeder -------------------- */

static inline u16 vgm_get_wait_as_audio_samples(void){
    u16 wait = vgm_wait_44k;
    if (!wait) return 0;
    vgm_wait_44k = 0;

    /* 15720/44100 reduces exactly to 262/735.  Split whole 735-tick groups,
       then use a small flash table for the remainder.  This removes the
       32-bit multiply, divide, and modulo previously performed at every VGM
       timing command. */
    u16 samples = 0;
    while (wait >= 735u){
        wait = (u16)(wait - 735u);
        samples = (u16)(samples + 262u);
    }

    samples = (u16)(samples + pgm_read_byte(&vgm_wait_q_lo[wait]));
    if (wait >= 719u) samples = (u16)(samples + 256u);

    u16 frac = (u16)(vgm_wait_frac + pgm_read_word(&vgm_wait_remainder[wait]));
    if (frac >= 735u){
        frac = (u16)(frac - 735u);
        samples++;
    }
    vgm_wait_frac = frac;
    return samples;
}

static inline u8 vgm_skip_unsupported(u8 op){
    u8 skip = 0;

    if (op == 0x00u) return 1;

    if (op == 0x67u){
        if (6UL > (vgs.size - vgs.pos)) return 0;
        if (vgm_getc() != 0x66) return 0;
        (void)vgm_getc(); /* data block type */
        u32 bytes = vgm_get32le();
        if (bytes > (vgs.size - vgs.pos)) return 0;
        vgm_skip(bytes);
        return 1;
    }

    if (op == 0x68u){
        if (11UL > (vgs.size - vgs.pos)) return 0;
        if (vgm_getc() != 0x66) return 0;
        vgm_skip(10); /* chip, read offset, write offset, byte count */
        return 1;
    }

    if (op >= 0x80u && op <= 0x8Fu){
        vgm_wait_44k += (u8)(op & 0x0Fu);
        return 1;
    }

    switch(op){
        case 0x30: case 0x31: case 0x3F: case 0x4F: case 0x50:
            skip = 1; break;
        case 0x90: case 0x91:
            skip = 4; break;
        case 0x92:
            skip = 5; break;
        case 0x93:
            skip = 10; break;
        case 0x94:
            skip = 1; break;
        case 0x95:
            skip = 4; break;
        case 0xE0: case 0xE1:
            skip = 4; break;
        default:
            if (op >= 0x32u && op <= 0x3Eu) skip = 1;
            else if (op >= 0x40u && op <= 0x4Eu) skip = 2;
            else if (op >= 0x51u && op <= 0x5Fu) skip = 2;
            else if (op >= 0xA0u && op <= 0xBFu) skip = 2;
            else if (op >= 0xC0u && op <= 0xDFu) skip = 3;
            else if (op >= 0xE2u) skip = 4;
            else return 0;
            break;
    }

    if ((u32)skip > (vgs.size - vgs.pos)) return 0;
    vgm_skip(skip);
    return 1;
}

/* Apply writes only up to the next wait.  Parsing across a wait would make
   future register changes audible too early. */
static inline void vgm_feed_until_wait(void){
    u16 ops_budget = 4096;

    while (!vgm_wait_44k && ops_budget && !vgmEnded){
        ops_budget--;
        if (vgs.pos >= vgs.size){ vgmEnded = 1; break; }
        u8 op = vgm_getc();

        if (op == 0x66u){
            if (VBP_LOOPING && vgmLoopOfs){
                vgm_seek(vgmLoopOfs);
                continue;
            }
            vgmEnded = 1;
            break;
        }

        if (op == 0x61u){
            if (2UL > (vgs.size - vgs.pos)){ vgmEnded = 1; break; }
            vgm_wait_44k = vgm_get16le();
            continue;
        }
        if (op == 0x62u){ vgm_wait_44k = 735; continue; }
        if (op == 0x63u){ vgm_wait_44k = 882; continue; }
        if ((op & 0xF0u) == 0x70u){
            vgm_wait_44k = (u8)((op & 0x0Fu) + 1u);
            continue;
        }

        if (op == 0xC7u){
            if (3UL > (vgs.size - vgs.pos)){ vgmEnded = 1; break; }
            u8 page = (u8)vgm_getc();
            u8 addr = (u8)vgm_getc();
            u8 data = (u8)vgm_getc();
            vsu_write(page, addr, data);
            continue;
        }

        if (!vgm_skip_unsupported(op)){
            vgmEnded = 1;
            break;
        }
    }

    /* Malformed streams must not lock the audio loop forever. */
    if (!vgm_wait_44k && !vgmEnded && !ops_budget) vgm_wait_44k = 1;
}


static inline u32 vsu_clock_scaled(u32 clock, u16 scale){
    return (clock / AUDIO_RATE_HZ) * (u32)scale
         + ((clock % AUDIO_RATE_HZ) * (u32)scale) / AUDIO_RATE_HZ;
}

static inline u16 vsu_clocks_to_samples(u32 clocks){
    u32 samples = (clocks * AUDIO_RATE_HZ + (vsu_clock_hz / 2UL)) / vsu_clock_hz;
    if (!samples) samples = 1;
    if (samples > 65535UL) samples = 65535UL;
    return (u16)samples;
}

static inline void vsu_update_timing_units(void){
    /* Effects tick every 4800 VSU clocks.  Interval divides that by 4;
       envelope divides the interval clock by another 4. */
    vsu_sweep_unit_samples = vsu_clocks_to_samples(4800UL);
    vsu_interval_unit_samples = vsu_clocks_to_samples(19200UL);
    vsu_envelope_unit_samples = vsu_clocks_to_samples(76800UL);
}

static inline void vsu_update_wave_step(VBChan *c){
    /* Virtual Boy hardware uses a fixed 5 MHz VSU clock.  The lookup removes
       an expensive 32/16 division from every normal pitch write and sweep
       event.  Keep the calculated fallback for unusual or malformed logs. */
    if (vsu_clock_hz == DEFAULT_VSU_CLOCK){
        c->phaseStep = pgm_read_word(&vsu_phase_step_5mhz[c->eff_fq & 0x07FFu]);
        return;
    }

    u16 period = (u16)(2048u - (c->eff_fq & 0x07FFu));
    if (!period) period = 1;
    c->phaseStep = (u16)(vsu_phase_num_q16 / period);
}

static inline void vsu_update_noise_step(VBChan *c){
    u16 period = (u16)(2048u - (c->eff_fq & 0x07FFu));
    if (!period) period = 1;
    u32 step = vsu_noise_num_q16 / period;
    c->noise_step_frac = (u16)step;
    c->noise_step_whole = (u8)(step >> 16);
}

static inline u16 vsu_sweep_period_samples(void){
    u8 units = (u8)((vsu_sweep_control >> 4) & 7u);
    if (!units) return 0;
    u16 samples = (u16)units * vsu_sweep_unit_samples;
    if (vsu_sweep_control & 0x80u) samples = (u16)(samples << 3);
    return samples ? samples : 1u;
}

static inline void vsu_set_effective_frequency(VBChan *c, u16 fq, u8 noise){
    c->eff_fq = (u16)(fq & 0x07FFu);
    if (noise) vsu_update_noise_step(c);
    else vsu_update_wave_step(c);
}

static inline void vsu_refresh_output(u8 idx){
    VBChan *c = &ch[idx];
    u8 l = (u8)(c->env_val * c->lvol);
    u8 r = (u8)(c->env_val * c->rvol);
    if (l) l = (u8)((l >> 3) + 1u);
    if (r) r = (u8)((r >> 3) + 1u);
    c->mix_amp = (u8)(l + r);

    if (idx < 5u){
        if (c->enabled && c->mix_amp && c->wave_offset != 0xFFu){
            s8 *dst = vsu_wave_mix[idx];
            const s8 *src = ((const s8 *)vsu_wave) + c->wave_offset;
            for (u8 i=0; i<32u; i++)
                dst[i] = (s8)(((s16)src[i] * (s16)c->mix_amp) >> 4);
            vsu_audible_mask |= (u8)(1u << idx);
        }else{
            vsu_audible_mask &= (u8)~(1u << idx);
        }
    }else{
        vsu_noise_mix_lo = (s8)(((s16)-32 * (s16)c->mix_amp) >> 4);
        vsu_noise_mix_hi = (s8)(((s16) 31 * (s16)c->mix_amp) >> 4);
        if (c->enabled && c->mix_amp) vsu_audible_mask |= (1u << 5);
        else                          vsu_audible_mask &= (u8)~(1u << 5);
    }
}

static inline void vsu_apply_dirty_steps(void){
    u8 dirty = vsu_step_dirty_mask;
    if (!dirty) return;
    vsu_step_dirty_mask = 0;

#define APPLY_WAVE_STEP(N) do { \
        if (dirty & (1u << (N))){ \
            ch[(N)].eff_fq = (u16)(ch[(N)].fq & 0x07FFu); \
            vsu_update_wave_step(&ch[(N)]); \
        } \
    } while(0)

    APPLY_WAVE_STEP(0);
    APPLY_WAVE_STEP(1);
    APPLY_WAVE_STEP(2);
    APPLY_WAVE_STEP(3);
    APPLY_WAVE_STEP(4);
#undef APPLY_WAVE_STEP

    if (dirty & (1u << 5)){
        ch[5].eff_fq = (u16)(ch[5].fq & 0x07FFu);
        vsu_update_noise_step(&ch[5]);
    }
}

static inline void vsu_disable_channel(u8 idx){
    ch[idx].enabled = 0;
    vsu_enabled_mask &= (u8)~(1u << idx);
    vsu_audible_mask &= (u8)~(1u << idx);
}

static inline void vsu_gate_on(u8 idx){
    if (idx >= VSU_CHANS) return;
    VBChan *c = &ch[idx];
    c->enabled = 1;
    vsu_enabled_mask |= (u8)(1u << idx);
    c->phaseAcc = 0;
    c->env_val = c->env_reload;
    c->eff_fq = c->fq;
    vsu_step_dirty_mask |= (u8)(1u << idx);
    vsu_refresh_output(idx);
    c->env_timer = (u16)c->env_int * vsu_envelope_unit_samples;
    c->interval_timer = c->interval_en
        ? (u16)c->interval_len * vsu_interval_unit_samples : 0;
    c->lfsr = 1;
    c->noise_phase = 0;

    if (idx == 4){
        vsu_mod_pos = 0;
        vsu_sweep_timer = vsu_sweep_period_samples();
    }
}

/* -32..+31 from the selected 32-entry, 6-bit wavetable.  The caller already
   checked the channel enable bit and waveform-bank validity. */
static inline u8 wave_index(VBChan *c){
    c->phaseAcc = (u16)(c->phaseAcc + c->phaseStep);
    return (u8)(c->phaseAcc >> 11);
}

static inline s8 noise_sample_mix(VBChan *c){
    u16 old_phase = c->noise_phase;
    c->noise_phase = (u16)(old_phase + c->noise_step_frac);
    u8 steps = (u8)(c->noise_step_whole + (c->noise_phase < old_phase));

    while(steps--){
        u16 feedback = (u16)(((c->lfsr >> 7) ^ (c->lfsr >> c->tap_bit) ^ 1u) & 1u);
        c->lfsr = (u16)(((c->lfsr << 1) & 0x7FFFu) | feedback);
    }
    return (c->lfsr & 1u) ? vsu_noise_mix_hi : vsu_noise_mix_lo;
}

/* VGM 0xC7 addresses are physical VSU offsets divided by four. */
static inline void vsu_write(u8 page, u8 addr, u8 val){
    /* Compact VGM addresses are the physical VSU address divided by four.
       Splitting the page and low byte avoids repeated 16-bit comparisons in
       the write-heavy command path. */
    if (page == 1u){
        /* Channel blocks: 0x100 + channel*0x10, registers 0..7. */
        if (addr < 0x60u){
            u8 chn = (u8)(addr >> 4);
            u8 reg = (u8)(addr & 0x0Fu);
            VBChan *c = &ch[chn];

            switch(reg){
                case 0: /* SxINT */
                    c->interval_en = (val & 0x20u) ? 1u : 0u;
                    c->interval_len = (u8)((val & 0x1Fu) + 1u);
                    if (val & 0x80u) vsu_gate_on(chn);
                    else vsu_disable_channel(chn);
                    break;

                case 1: /* SxLRV */
                    c->lvol = (u8)((val >> 4) & 0x0Fu);
                    c->rvol = (u8)(val & 0x0Fu);
                    vsu_refresh_output(chn);
                    break;

                case 2: /* SxFQL */
                    c->fq = (u16)((c->fq & 0x0700u) | val);
                    vsu_step_dirty_mask |= (u8)(1u << chn);
                    break;

                case 3: /* SxFQH */
                    c->fq = (u16)((c->fq & 0x00FFu) | ((u16)(val & 7u) << 8));
                    vsu_step_dirty_mask |= (u8)(1u << chn);
                    break;

                case 4: /* SxEV0 */
                    c->env_reload = (u8)((val >> 4) & 0x0Fu);
                    c->env_val = c->env_reload;
                    c->env_dir = (val & 0x08u) ? 1u : 0u;
                    c->env_int = (u8)((val & 7u) + 1u);
                    c->env_timer = (u16)c->env_int * vsu_envelope_unit_samples;
                    vsu_refresh_output(chn);
                    break;

                case 5: /* SxEV1 */
                    c->env_en = (val & 0x01u) ? 1u : 0u;
                    c->env_rep = (val & 0x02u) ? 1u : 0u;
                    if (chn == 4u){
                        vsu_modulation = (val & 0x10u) ? 1u : 0u;
                        vsu_mod_repeat = (val & 0x20u) ? 1u : 0u;
                        vsu_sweep_enabled = (val & 0x40u) ? 1u : 0u;
                    }else if (chn == 5u){
                        static const u8 taps[8] PROGMEM = {14,10,13,4,8,6,9,11};
                        c->tap_bit = pgm_read_byte(&taps[(val >> 4) & 7u]);
                        c->lfsr = 1;
                    }
                    break;

                case 6: /* SxRAM */
                    val &= 0x0Fu;
                    c->wave_offset = (val < 5u) ? (u8)(val << 5) : 0xFFu;
                    vsu_refresh_output(chn);
                    break;

                case 7: /* S5SWP only */
                    if (chn == 4u) vsu_sweep_control = val;
                    break;
            }
            return;
        }

        /* SSTOP at physical 0x580 -> compact address 0x160. */
        if (addr == 0x60u && (val & 1u)){
            for (u8 i=0; i<VSU_CHANS; i++) ch[i].enabled = 0;
            vsu_enabled_mask = 0;
            vsu_audible_mask = 0;
            vsu_step_dirty_mask = 0;
        }
        return;
    }

    if (page == 0u){
        /* Five 32-byte waveform banks: compact 0x000..0x09F. */
        if (addr < 0xA0u){
            if (vsu_enabled_mask) return;
            vsu_wave[addr >> 5][addr & 31u] = (s8)((s8)(val & 0x3Fu) - 32);
            return;
        }

        /* 32 signed modulation bytes: compact 0x0A0..0x0FF. */
        if (!(vsu_enabled_mask & (1u << 4))) vsu_mod[addr & 31u] = val;
    }
}


static inline void vsu_reset_state(void){
    memset(ch, 0, sizeof(ch));
    memset(vsu_wave, -32, sizeof(vsu_wave));
    memset(vsu_wave_mix, 0, sizeof(vsu_wave_mix));
    memset(vsu_mod, 0, sizeof(vsu_mod));
    vsu_sweep_control = 0;
    vsu_sweep_enabled = 0;
    vsu_modulation = 0;
    vsu_mod_repeat = 0;
    vsu_mod_pos = 0;
    vsu_sweep_timer = 0;
    vsu_enabled_mask = 0;
    vsu_audible_mask = 0;
    vsu_step_dirty_mask = 0;
    vsu_noise_mix_lo = vsu_noise_mix_hi = 0;
    vsu_clock_hz = DEFAULT_VSU_CLOCK;
    vsu_phase_num_q16 = vsu_clock_scaled(vsu_clock_hz, 2048u);
    vsu_noise_num_q16 = (vsu_phase_num_q16 / 5UL) * 16UL
                      + ((vsu_phase_num_q16 % 5UL) * 16UL) / 5UL;
    vsu_update_timing_units();
    for (u8 i=0; i<VSU_CHANS; i++){
        ch[i].env_int = 1;
        ch[i].interval_len = 1;
        ch[i].lfsr = 1;
        ch[i].wave_offset = 0xFFu;
        ch[i].tap_bit = 14u;
    }
}

static void vbp_reset_state(void){
    vsu_reset_state();

    vgm_wait_44k = 0;
    vgm_wait_frac = 0;
    vgm_samples_to_event = 0;
    vgmEnded     = 0;
    VBP_PLAYING  = 0;
    ptime_min = ptime_sec = ptime_frame = 0;
}

static u8 start_vgm(u8 looping){
    if (vgm_size < 0x40u) return 2;

    vbp_reset_state();
    vgm_stream_open(VGM_BASE_ADDR, vgm_size, 0);

    if (vgm_getc()!='V' || vgm_getc()!='g' || vgm_getc()!='m' || vgm_getc()!=' '){
        vgm_disown_seq();
        return 3;
    }

    vgm_seek(0x08);
    u32 version = vgm_get32le();

    vgm_seek(0x1C);
    u32 loopRel = vgm_get32le();
    vgmLoopOfs = loopRel ? (0x1CUL + loopRel) : 0;
    if (vgmLoopOfs >= vgm_size) vgmLoopOfs = 0;

    vgm_seek(0x34);
    u32 dataRel = vgm_get32le();
    u32 dataPos = dataRel ? (0x34UL + dataRel) : 0x40UL;
    if (dataPos >= vgm_size){
        vgm_disown_seq();
        return 4;
    }
    if (vgmLoopOfs && vgmLoopOfs < dataPos) vgmLoopOfs = 0;

    if (version < 0x171UL || dataPos < 0xC8UL || vgm_size < 0xC8UL){
        vgm_disown_seq();
        return 5;
    }
    vgm_seek(0xC4);
    u32 clock = vgm_get32le() & 0x3FFFFFFFUL;
    if (!clock){
        vgm_disown_seq();
        return 5;
    }
    vsu_clock_hz = clock;
    vsu_phase_num_q16 = vsu_clock_scaled(vsu_clock_hz, 2048u);
    vsu_noise_num_q16 = (vsu_phase_num_q16 / 5UL) * 16UL
                      + ((vsu_phase_num_q16 % 5UL) * 16UL) / 5UL;
    vsu_update_timing_units();

    vgm_seek(dataPos);
    VBP_LOOPING = looping ? 1 : 0;
    VBP_PLAYING = 1;
    vgm_wait_44k = 0;
    vgm_samples_to_event = 0;
    vgmEnded = 0;
    return 0;
}

/* -------------------- Sequencing & mixing -------------------- */

static inline void vbp_tick_automation(VBChan *c, u8 idx){
    if (!c->enabled) return;

    if (c->env_en){
        if (!c->env_timer) c->env_timer = (u16)c->env_int * vsu_envelope_unit_samples;
        if (--c->env_timer == 0){
            if (c->env_dir){
                if (c->env_val < 15u) c->env_val++;
                else if (c->env_rep) c->env_val = c->env_reload;
            }else{
                if (c->env_val > 0u) c->env_val--;
                else if (c->env_rep) c->env_val = c->env_reload;
            }
            c->env_timer = (u16)c->env_int * vsu_envelope_unit_samples;
            vsu_refresh_output(idx);
        }
    }

    if (c->interval_en && c->interval_timer && --c->interval_timer == 0){
        vsu_disable_channel(idx);
        return;
    }

    if (idx == 4 && vsu_sweep_enabled && vsu_sweep_timer && --vsu_sweep_timer == 0){
        vsu_sweep_timer = vsu_sweep_period_samples();
        if (vsu_modulation){
            s16 next = (s16)c->fq + (s8)vsu_mod[vsu_mod_pos & 31u];
            vsu_set_effective_frequency(c, (u16)next & 0x07FFu, 0);
            if (++vsu_mod_pos >= 32u){
                if (vsu_mod_repeat) vsu_mod_pos = 0;
                else vsu_sweep_enabled = 0;
            }
        }else{
            u16 delta = (u16)(c->eff_fq >> (vsu_sweep_control & 7u));
            s16 next = (vsu_sweep_control & 0x08u)
                ? (s16)c->eff_fq + (s16)delta
                : (s16)c->eff_fq - (s16)delta;
            if (next < 0) next = 0;
            if (next > 0x07FF) vsu_disable_channel(idx);
            else vsu_set_effective_frequency(c, (u16)next, 0);
        }
    }
}

/* Return the number of samples that can be rendered before any envelope,
   interval, sweep, or modulation event is due.  The old renderer called all
   six automation handlers for all 262 samples.  Most VSU events are tens or
   hundreds of samples apart, so span processing removes nearly all of that
   work while preserving the exact sample on which each event occurs. */
static inline u16 vbp_stable_automation_run(u16 max_samples){
    u16 run = max_samples;

    for (u8 i=0; i<VSU_CHANS; i++){
        VBChan *c = &ch[i];
        if (!c->enabled) continue;

        if (c->env_en){
            if (!c->env_timer)
                c->env_timer = (u16)c->env_int * vsu_envelope_unit_samples;
            if (c->env_timer <= run) run = (u16)(c->env_timer - 1u);
        }

        if (c->interval_en && c->interval_timer && c->interval_timer <= run)
            run = (u16)(c->interval_timer - 1u);
    }

    if ((vsu_enabled_mask & (1u << 4)) && vsu_sweep_enabled &&
        vsu_sweep_timer && vsu_sweep_timer <= run)
        run = (u16)(vsu_sweep_timer - 1u);

    return run;
}

static inline void vbp_advance_automation(u16 samples){
    for (u8 i=0; i<VSU_CHANS; i++){
        VBChan *c = &ch[i];
        if (!c->enabled) continue;
        if (c->env_en) c->env_timer = (u16)(c->env_timer - samples);
        if (c->interval_en && c->interval_timer)
            c->interval_timer = (u16)(c->interval_timer - samples);
    }

    if ((vsu_enabled_mask & (1u << 4)) && vsu_sweep_enabled && vsu_sweep_timer)
        vsu_sweep_timer = (u16)(vsu_sweep_timer - samples);
}

static inline s16 vbp_mix_one_sample_mask(u8 active){
    s16 m = 0;

#define MIX_WAVE_CHANNEL(N) do { \
        if (active & (1u << (N))){ \
            VBChan *wc = &ch[(N)]; \
            m += vsu_wave_mix[(N)][wave_index(wc)]; \
        } \
    } while(0)

    MIX_WAVE_CHANNEL(0);
    MIX_WAVE_CHANNEL(1);
    MIX_WAVE_CHANNEL(2);
    MIX_WAVE_CHANNEL(3);
    MIX_WAVE_CHANNEL(4);

#undef MIX_WAVE_CHANNEL

    if (active & (1u << 5)) m += noise_sample_mix(&ch[5]);
    return m;
}

/* The two dominant channel combinations in the reference track account for
   most rendered samples.  Keep only these compact specializations: the prior
   all-mask pass duplicated too much code and overflowed the ATmega644 flash.
   Every other mask uses the exact cached generic renderer below. */
static void vbp_render_fast_2f(u8 *out, u16 nsmps){
    u16 p0 = ch[0].phaseAcc;
    const u16 s0 = ch[0].phaseStep;
    u16 p1 = ch[1].phaseAcc;
    const u16 s1 = ch[1].phaseStep;
    u16 p2 = ch[2].phaseAcc;
    const u16 s2 = ch[2].phaseStep;
    u16 p3 = ch[3].phaseAcc;
    const u16 s3 = ch[3].phaseStep;

    while(nsmps--){
        s16 m = 0;
        p0 = (u16)(p0 + s0);
        m += vsu_wave_mix[0][(u8)(p0 >> 11)];
        p1 = (u16)(p1 + s1);
        m += vsu_wave_mix[1][(u8)(p1 >> 11)];
        p2 = (u16)(p2 + s2);
        m += vsu_wave_mix[2][(u8)(p2 >> 11)];
        p3 = (u16)(p3 + s3);
        m += vsu_wave_mix[3][(u8)(p3 >> 11)];
        m += noise_sample_mix(&ch[5]);
        *out++ = (u8)((u8)soft_clip_s8(m) + 128u);
    }

    ch[0].phaseAcc = p0;
    ch[1].phaseAcc = p1;
    ch[2].phaseAcc = p2;
    ch[3].phaseAcc = p3;
}

static void vbp_render_fast_3f(u8 *out, u16 nsmps){
    u16 p0 = ch[0].phaseAcc;
    const u16 s0 = ch[0].phaseStep;
    u16 p1 = ch[1].phaseAcc;
    const u16 s1 = ch[1].phaseStep;
    u16 p2 = ch[2].phaseAcc;
    const u16 s2 = ch[2].phaseStep;
    u16 p3 = ch[3].phaseAcc;
    const u16 s3 = ch[3].phaseStep;
    u16 p4 = ch[4].phaseAcc;
    const u16 s4 = ch[4].phaseStep;

    while(nsmps--){
        s16 m = 0;
        p0 = (u16)(p0 + s0);
        m += vsu_wave_mix[0][(u8)(p0 >> 11)];
        p1 = (u16)(p1 + s1);
        m += vsu_wave_mix[1][(u8)(p1 >> 11)];
        p2 = (u16)(p2 + s2);
        m += vsu_wave_mix[2][(u8)(p2 >> 11)];
        p3 = (u16)(p3 + s3);
        m += vsu_wave_mix[3][(u8)(p3 >> 11)];
        p4 = (u16)(p4 + s4);
        m += vsu_wave_mix[4][(u8)(p4 >> 11)];
        m += noise_sample_mix(&ch[5]);
        *out++ = (u8)((u8)soft_clip_s8(m) + 128u);
    }

    ch[0].phaseAcc = p0;
    ch[1].phaseAcc = p1;
    ch[2].phaseAcc = p2;
    ch[3].phaseAcc = p3;
    ch[4].phaseAcc = p4;
}

static inline void vbp_render_generic(u8 *out, u16 nsmps, u8 active){
    if (masterVolume == 64u){
        while(nsmps--){
            s16 m = vbp_mix_one_sample_mask(active);
            *out++ = (u8)((u8)soft_clip_s8(m) + 128u);
        }
    }else{
        u8 volume = masterVolume;
        while(nsmps--){
            s16 m = vbp_mix_one_sample_mask(active);
            m = (s16)(((s32)m * volume) >> 6);
            *out++ = (u8)((u8)soft_clip_s8(m) + 128u);
        }
    }
}

static inline void vbp_render_static(u8 *out, u16 nsmps){
    u8 active = vsu_audible_mask;

    if (masterVolume != 64u){
        vbp_render_generic(out, nsmps, active);
        return;
    }

    switch(active){
        case 0x00u:
            while(nsmps--) *out++ = 0x80u;
            return;
        case 0x2Fu: vbp_render_fast_2f(out, nsmps); return;
        case 0x3Fu: vbp_render_fast_3f(out, nsmps); return;
        default:
            vbp_render_generic(out, nsmps, active);
            return;
    }
}

static inline void vbp_render_chunk(u8 *out, u16 nsmps){
    vsu_apply_dirty_steps();
    while(nsmps){
        u16 stable = vbp_stable_automation_run(nsmps);

        if (stable){
            vbp_render_static(out, stable);
            vbp_advance_automation(stable);
            out += stable;
            nsmps = (u16)(nsmps - stable);
            continue;
        }

        /* At least one event is due before the next output sample.  Run the
           original one-sample automation order for all channels, then emit
           that sample. */
        for (u8 i=0; i<VSU_CHANS; i++) vbp_tick_automation(&ch[i], i);
        vbp_render_static(out, 1u);
        out++;
        nsmps--;
    }
}


static void update_vbp(void){
    u8 redraw_title = 0;

    /* Select the emergency viewport before controller polling when playback
       was already active.  Re-evaluate after input because this frame may
       pause, resume, load, or leave the browser. */
    if (!(play_state & PS_PAUSE) && (play_state & PS_PLAYING))
        SetRenderingParameters(33, 1);

    PlayerInterface();

    if (!(play_state & PS_PAUSE) && (play_state & PS_PLAYING))
        SetRenderingParameters(33, 1);
    else
        SetRenderingParameters(33, PLAYER_RENDER_LINES);

    if(!(play_state & PS_DRAWN)){
        ClearVram();
        DrawMap(5,0,(const char *)buttons_map);
        PrintSongTitle(SONG_TITLE_X, (CONT_BAR_Y/8)+2, SONG_TITLE_VISIBLE_CHARS);
        play_state |= PS_DRAWN;
    }else{
        redraw_title = UpdateSongTitleScroll();
    }

    if ((play_state & PS_PAUSE) || !(play_state & PS_PLAYING)){
        SilenceBuffer();
        goto DRAW_TIMER;
    }

    /* The emergency one-line viewport was selected above before UI updates. */

    /* Match UzeMOD / Uze2A03 exactly. */
    if(++ptime_frame >= 50u){
        ptime_frame = 0;
        if(++ptime_sec > 59u){
            ptime_sec = 0;
            if(++ptime_min > 99u) ptime_min = 99u;
        }
    }

    u16 base = (mix_bank ? 0u : SAMPLES_PER_FRAME);
    u8 *out = &mix_buf[base];

    if (!VBP_PLAYING){
        for (u16 i=0; i<SAMPLES_PER_FRAME; i++) mix_buf[base + i] = 0x80u;
        goto DRAW_TIMER;
    }

    u16 remain = SAMPLES_PER_FRAME;
    while(remain){
        if (vgm_samples_to_event == 0u){
            do{
                vgm_feed_until_wait();
                vgm_samples_to_event = vgm_get_wait_as_audio_samples();
            }while(!vgm_samples_to_event && !vgmEnded);

            if (!vgm_samples_to_event && vgmEnded){
                while(remain--) *out++ = 0x80u;
                VBP_PLAYING = 0;
                play_state = (play_state & PS_DRAWN) | PS_LOADED;
                break;
            }
        }

        u16 chunk = (u16)((vgm_samples_to_event + ff_mul - 1u) / ff_mul);
        if (chunk > remain) chunk = remain;

        vbp_render_chunk(out, chunk);
        out += chunk;

        u16 dec = (ff_mul == 2) ? (u16)(chunk << 1) : chunk;
        vgm_samples_to_event = (dec >= vgm_samples_to_event) ? 0u
                              : (u16)(vgm_samples_to_event - dec);

        remain = (u16)(remain - chunk);
    }

DRAW_TIMER:
    SetRenderingParameters(33, PLAYER_RENDER_LINES);

    /* Title VRAM work happens only after the expensive audio bank is ready and
       the normal 24-line viewport has been restored. */
    if (redraw_title)
        PrintSongTitle(SONG_TITLE_X, (CONT_BAR_Y/8)+2, SONG_TITLE_VISIBLE_CHARS);

    /* Exact UzeMOD / Uze2A03 draw order.  PrintByte writes three cells
       right-to-left, so both separators must be restored after the numeric
       fields or their leading zero overwrites the ':' tiles. */
    UMPrint(PTIME_X,PTIME_Y,PSTR("  :  :  "));
    PrintByte(PTIME_X+8,PTIME_Y,(u8)(ptime_frame<<1),1);
    PrintByte(PTIME_X+5,PTIME_Y,ptime_sec,1);
    PrintByte(PTIME_X+2,PTIME_Y,ptime_min,0);
    UMPrintChar(PTIME_X+3,PTIME_Y,':');
    UMPrintChar(PTIME_X+6,PTIME_Y,':');
}

/* -------------------- UI / helpers -------------------- */

static void UMPrintChar(u8 x, u8 y, char c){
    if(c >= 'a' && c <= 'z') c -= 32;
    SetTile(x,y,(u8)(c-32));
}

static void UMPrint(u8 x, u8 y, const char *s){
    u8 soff = 0;
    for(;;){
        char c = pgm_read_byte(&s[soff++]);
        if(c == '\0') break;
        UMPrintChar(x++,y,c);
    }
}


static void DrawWindow(u8 x, u8 y, u8 w, u8 h, const char *title, const char *lb, const char *rb){
    SetTile(x+0,y+0,TILE_WIN_TLC);
    SetTile(x+w,y+0,TILE_WIN_TRC);
    SetTile(x+0,y+h,TILE_WIN_BLC);
    SetTile(x+w,y+h,TILE_WIN_BRC);

    for(u8 y2=y+1; y2<y+h; y2++){
        for(u8 x2=x+1; x2<(x+w); x2++) SetTile(x2, y2, 0);
    }
    for(u8 x2=x+1; x2<x+w; x2++){
        SetTile(x2,y,  TILE_WIN_TBAR);
        SetTile(x2,y+h,TILE_WIN_BBAR);
    }
    for(u8 y2=y+1; y2<y+h; y2++){
        SetTile(x,   y2,TILE_WIN_LBAR);
        SetTile(x+w, y2,TILE_WIN_RBAR);
    }
    if(title) UMPrint(x+1,y,  title);
    if(lb)    UMPrint(x+1,y+h,lb);
    if(rb){
        u8 xo = x+w;
        for(u8 i=0;i<16;i++){ if(pgm_read_byte(&rb[i])=='\0') break; xo--; }
        UMPrint(xo,y+h,rb);
    }
}

static u8 ButtonHit(u8 x, u8 y, u8 w, u8 h){
    if(sprites[0].x < (x<<3) || sprites[0].x > (x<<3)+(w<<3) ||
       sprites[0].y < (y<<3) || sprites[0].y > (y<<3)+(h<<3)) return 0;
    return 1;
}

/* ---- Preferences ---- */
static void LoadPreferences(void){
    struct EepromBlockStruct ebs;
    ebs.id = UZEVBP_EEPROM_ID; // reuse the existing Uzenet color-preference block
    if(EepromReadBlock(ebs.id, &ebs) == 0){
        DDRC = ebs.data[29];
        masterVolume = 64;
    }else{
        DDRC = DEFAULT_COLOR_MASK;
        masterVolume = 64;
    }
}

static void SavePreferences(void){
    struct EepromBlockStruct ebs;
    ebs.id = UZEVBP_EEPROM_ID;

    if(EepromReadBlock(ebs.id, &ebs)){ // create if missing
        for(u8 i=0;i<30;i++) ebs.data[i] = 0;
        ebs.data[29] = DDRC;
        EepromWriteBlock(&ebs);
    }

    if(EepromReadBlock(ebs.id, &ebs) == 0){
        ebs.data[29] = DDRC;
        EepromWriteBlock(&ebs);
    }
}

/* ---- SPI RAM string helpers ---- */
static void SpiRamWriteStringEntryFlash(u32 pos, const char *s){
    vgm_disown_seq();
    SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));
    u8 i=0, c;
    for(; i<32; i++){
        c = pgm_read_byte(s++);
        SpiRamSeqWriteU8(c);
        if(!c) break;
    }
    while(++i < 32) SpiRamSeqWriteU8('\0');
    SpiRamSeqWriteEnd();
}

static void SpiRamWriteStringEntry(u32 pos, char prefix, char *s){
    vgm_disown_seq();
    SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));
    u8 i=0;
    if(prefix){ SpiRamSeqWriteU8(prefix); i++; }
    for(; i<32; i++){
        u8 c = *s++;
        SpiRamSeqWriteU8(c);
        if(!c) break;
    }
    while(++i < 32) SpiRamSeqWriteU8('\0');
    SpiRamSeqWriteEnd();
}

static u16 SpiRamStringLen(u32 pos){
    vgm_disown_seq();
    SpiRamSeqReadStart((u8)(pos>>16),(u16)(pos&0xFFFF)); seeks_per_frame++;
    u16 len=0;
    while(SpiRamSeqReadU8()!=0 && len<4096) len++;
    SpiRamSeqReadEnd();
    return len;
}

static u8 SpiRamPrintString(u8 x, u8 y, u32 pos, u8 invert, u8 fill){
    vgm_disown_seq();
    SpiRamSeqReadStart((u8)(pos>>16),(u16)(pos&0xFFFF));  seeks_per_frame++;
    u8 ret = 255;
    u8 remaining = fill;
    for(;;){
        char c = SpiRamSeqReadU8();
        if(ret == 255) ret = (c == '/') ? 1 : 0;
        if(c == '\0'){
            while(remaining){ SetTile(x++, y, 0); remaining--; }
            break;
        }
        if(fill && !remaining) break; /* fixed-width field: truncate safely */
        if(invert) c += 64;
        if(fill) remaining--;
        UMPrintChar(x++, y, c);
    }
    SpiRamSeqReadEnd();
    return ret;
}


/* ---- Directory / file browser helpers ---- */

static u8 IsRootDir(void){
    u32 base = (u32)(detected_ram-512)+1; // assumes first char is '/'
    u8 c = SpiRamReadU8((u8)(base>>16),(u16)(base&0xFFFF));
    return (c==0)?1:0;
}

static void PreviousDir(void){
    vgm_disown_seq();
    u32 base = (u32)(detected_ram-512);
    u16 slen = SpiRamStringLen(base);
    if(slen <= 1u) return;

    u32 last_slash = 0;
    SpiRamSeqReadStart((u8)(base>>16),(u16)(base&0xFFFF)); seeks_per_frame++;
    for(u16 i=0; i<slen-1u; i++) if(SpiRamSeqReadU8()=='/') last_slash = i;
    SpiRamSeqReadEnd();
    if(last_slash == 0) last_slash = 1;
    base += last_slash;
    SpiRamWriteU8((u8)(base>>16),(u16)(base&0xFFFF),0);
}

static void NextDir(char *s){
    u32 path_base = detected_ram-512UL;
    if(s==NULL){ SpiRamWriteStringEntryFlash(path_base, PSTR("/")); return; }

    u16 len = SpiRamStringLen(path_base);
    if(len >= 255u) return;
    u8 isroot = IsRootDir();
    u32 write_pos = path_base + len;
    SpiRamSeqWriteStart((u8)(write_pos>>16),(u16)(write_pos&0xFFFF));
    if(!isroot && len < 255u){ SpiRamSeqWriteU8('/'); len++; }
    while(len < 254u){
        u8 c = *s++;
        SpiRamSeqWriteU8(c);
        if(c==0){ SpiRamSeqWriteEnd(); return; }
        len++;
    }
    SpiRamSeqWriteU8(0);
    SpiRamSeqWriteEnd();
}

static u8 LoadDirData(void){
    total_files = 0;
    playlist_valid = 0;
    u8 *as8 = work_buf;

    u32 base = (u32)(detected_ram-512);
    SpiRamReadInto((u8)(base>>16),(u16)(base&0xFFFF),as8,256);//load current directory
    FRESULT res;
    FILINFO fno;
    DIR dir;
    res = pf_opendir(&dir, (const char *)as8);
    if(res == FR_OK){
        while(1){
            res = pf_readdir(&dir, &fno);
            if(res != FR_OK || fno.fname[0] == 0)
                break;

            if (total_files >= DIR_MAX_ENTRIES) break;

            if((fno.fattrib & AM_DIR)){//directory?
                SpiRamWriteStringEntry((u32)(total_files*DIR_ENTRY_BYTES), '/', fno.fname);
                total_files++;
            }else{//file, require a .VGM suffix (Petit FatFs 8.3 name)
                u8 len = 0;
                while(len < 12u && fno.fname[len]) len++;
                u8 valid = 0;
                if(len >= 4u){
                    char c1 = fno.fname[len-3u];
                    char c2 = fno.fname[len-2u];
                    char c3 = fno.fname[len-1u];
                    if(c1 >= 'a' && c1 <= 'z') c1 -= 32;
                    if(c2 >= 'a' && c2 <= 'z') c2 -= 32;
                    if(c3 >= 'a' && c3 <= 'z') c3 -= 32;
                    valid = (fno.fname[len-4u] == '.' && c1 == 'V' && c2 == 'G' && c3 == 'M');
                }
                if(valid){
                    SpiRamWriteStringEntry((u32)(total_files*DIR_ENTRY_BYTES), 0, fno.fname);
                    total_files++;
                }
            }
        }
        return 0;
    }
    return res;
}

static u8 BuildFilePath(u32 name_pos, char *dst, u16 capacity){
    if(capacity < 4u) return 0;

    vgm_disown_seq();
    u32 path_pos = detected_ram - 512UL;
    SpiRamSeqReadStart((u8)(path_pos>>16), (u16)(path_pos&0xFFFF));

    u16 len = 0;
    while(len + 1u < capacity && len < 255u){
        char c = SpiRamSeqReadU8();
        if(!c) break;
        dst[len++] = c;
    }
    SpiRamSeqReadEnd();

    if(!len){
        dst[len++] = '/';
    }else if(dst[len-1] != '/'){
        if(len + 1u >= capacity) return 0;
        dst[len++] = '/';
    }

    SpiRamSeqReadStart((u8)(name_pos>>16), (u16)(name_pos&0xFFFF));
    for(u8 i=0; i<31u && len + 1u < capacity; i++){
        char c = SpiRamSeqReadU8();
        if(!c) break;
        dst[len++] = c;
    }
    SpiRamSeqReadEnd();
    dst[len] = 0;
    return 1;
}

static u8 PlayFileIndex(u16 index){
    if(index >= total_files) return 1;

    vgm_disown_seq();
    u32 name_pos = (u32)index * DIR_ENTRY_BYTES;
    if(SpiRamReadU8((u8)(name_pos>>16), (u16)(name_pos&0xFFFF)) == '/') return 1;

    FRESULT fr = load_vgm(name_pos, 0);
    SetRenderingParameters(33,PLAYER_RENDER_LINES);
    if(fr != FR_OK){
        VBP_PLAYING = 0;
        play_state = 0;
        return 2;
    }

    u8 err = start_vgm(1);
    if(err){
        VBP_PLAYING = 0;
        play_state = 0;
        return err;
    }

    UpdateCurrentTitleFromLoadedVGM(name_pos);
    current_file_index = index;
    playlist_valid = 1;
    ff_mul = 1;
    play_state = PS_LOADED | PS_PLAYING;
    return 0;
}

static void PlayAdjacentFile(s8 direction){
    if(!playlist_valid || !total_files || !(play_state & PS_LOADED)) return;

    vgm_disown_seq();
    u16 index = current_file_index;
    for(u16 tried=0; tried<total_files; tried++){
        if(direction < 0)
            index = index ? (u16)(index-1u) : (u16)(total_files-1u);
        else
            index = (u16)((index+1u < total_files) ? index+1u : 0u);

        u32 pos = (u32)index * DIR_ENTRY_BYTES;
        if(SpiRamReadU8((u8)(pos>>16), (u16)(pos&0xFFFF)) == '/') continue;
        if(PlayFileIndex(index) == 0) return;
    }

    VBP_PLAYING = 0;
    play_state = 0;
    playlist_valid = 0;
    SetRenderingParameters(33,PLAYER_RENDER_LINES);
}

/* ---- Input & UI ---- */

static void InputDeviceHandler(void){ // requires kernel to NOT read controllers during VSYNC
    u8 i;
    joypad1_status_lo = joypad2_status_lo = joypad1_status_hi = joypad2_status_hi = 0;

    JOYPAD_OUT_PORT |= _BV(JOYPAD_LATCH_PIN);
    for(i=0;i<8+1;i++) Wait200ns();
    JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_LATCH_PIN));

    for(i=0;i<16;i++){
        joypad1_status_lo >>= 1;
        joypad2_status_lo >>= 1;
        JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_CLOCK_PIN));
        if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA1_PIN))==0) joypad1_status_lo |= (1<<15);
        if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA2_PIN))==0) joypad2_status_lo |= (1<<15);
        JOYPAD_OUT_PORT |= _BV(JOYPAD_CLOCK_PIN);
        for(u8 j=0;j<33+1;j++) Wait200ns();
    }

    if(joypad1_status_lo==(BTN_START+BTN_SELECT+BTN_Y+BTN_B) ||
       joypad2_status_lo==(BTN_START+BTN_SELECT+BTN_Y+BTN_B)) SoftReset();

    /* Ordinary joypads end after 16 bits.  Avoid clocking and delaying for the
       extended axis word unless at least one port identifies as a mouse. */
    if(!((joypad1_status_lo | joypad2_status_lo) & MOUSE_SIGNATURE)) return;

    for(i=0;i<8+1;i++) Wait200ns();

    for(i=0;i<16;i++){
        joypad1_status_hi <<= 1;
        joypad2_status_hi <<= 1;
        JOYPAD_OUT_PORT &= ~(_BV(JOYPAD_CLOCK_PIN));
        if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA1_PIN))==0) joypad1_status_hi |= 1;
        if((JOYPAD_IN_PORT&(1<<JOYPAD_DATA2_PIN))==0) joypad2_status_hi |= 1;
        JOYPAD_OUT_PORT |= _BV(JOYPAD_CLOCK_PIN);
        for(u8 j=0;j<33+1;j++) Wait200ns();
    }
}

static void UpdateCursor(u8 ylimit){
    InputDeviceHandler();
    oldpad = pad;
    u16 pad1 = ReadJoypad(0);
    u16 pad2 = ReadJoypad(1);
    pad = pad1;
    if(pad2 & MOUSE_SIGNATURE)
        pad |= pad2 & (BTN_MOUSE_LEFT|BTN_MOUSE_RIGHT);

    u8 speed = (pad & BTN_SR) ? 1 : 2;

    if(pad & BTN_LEFT){
        if(sprites[0].x < speed) sprites[0].x = 0;
        else sprites[0].x -= speed;
    }else if(pad & BTN_RIGHT){
        if(sprites[0].x+speed > (SCREEN_TILES_H*TILE_WIDTH)-9)
            sprites[0].x = (SCREEN_TILES_H*TILE_WIDTH)-9;
        else sprites[0].x += speed;
    }

    if(pad & BTN_UP){
        if(sprites[0].y < speed) sprites[0].y = 0;
        else sprites[0].y -= speed;
    }else if(pad & BTN_DOWN){
        if(sprites[0].y+8+speed > ylimit+3)
            sprites[0].y = ylimit-8+3;
        else sprites[0].y += speed;
    }

    for(u8 i=0;i<2;i++){
        u16 p = i ? pad2 : pad1;
        if(!(p & MOUSE_SIGNATURE)) continue;

        u16 motion = (i == 0) ? joypad1_status_hi : joypad2_status_hi;
        s16 deltax = (s16)(motion & 0x007fu);
        s16 deltay = (s16)((motion >> 8) & 0x007fu);
        if(motion & 0x0080u) deltax = -deltax;
        if(motion & 0x8000u) deltay = -deltay;

        s16 nx = (s16)sprites[0].x + deltax;
        s16 ny = (s16)sprites[0].y + deltay;
        s16 xmax = (SCREEN_TILES_H*TILE_WIDTH)-8;
        s16 ymax = ylimit-4;
        if (nx < 0) nx = 0; else if (nx > xmax) nx = xmax;
        if (ny < 0) ny = 0; else if (ny > ymax) ny = ymax;
        sprites[0].x = (u8)nx;
        sprites[0].y = (u8)ny;
    }
}

static void PlayerInterface(void){
    UpdateCursor(24);

    u8 btn, newclick = 0;
    if(sprites[0].y >= (CONT_BAR_Y+CONT_BTN_H) || sprites[0].x < CONT_BAR_X || sprites[0].x >= CONT_BAR_X+CONT_BAR_W)
        btn = 255;
    else
        btn = (u8)((sprites[0].x-CONT_BAR_X)/CONT_BTN_W);

    static u8 lastbtn = 255;
    if((pad & (BTN_Y|BTN_MOUSE_LEFT)) && !(oldpad & (BTN_Y|BTN_MOUSE_LEFT))){
        lastbtn = btn;
        newclick = 1;
    }

    if(lastbtn != 255){
        u8 moff = (u8)(2+(lastbtn*2));
        u8 xoff = (u8)((CONT_BAR_X/8)+(lastbtn*(CONT_BTN_W/8)));
        if(pad & (BTN_Y|BTN_MOUSE_LEFT)){
            SetTile(xoff+0,(CONT_BAR_Y/8)+0,pgm_read_byte(&pressed_map[moff++]));
            SetTile(xoff+1,(CONT_BAR_Y/8)+0,pgm_read_byte(&pressed_map[moff]));
            moff += (CONT_BAR_W/TILE_WIDTH)-1;
            SetTile(xoff+0,(CONT_BAR_Y/8)+1,pgm_read_byte(&pressed_map[moff++]));
            SetTile(xoff+1,(CONT_BAR_Y/8)+1,pgm_read_byte(&pressed_map[moff]));
        }else{
            SetTile(xoff+0,(CONT_BAR_Y/8)+0,pgm_read_byte(&buttons_map[moff++]));
            SetTile(xoff+1,(CONT_BAR_Y/8)+0,pgm_read_byte(&buttons_map[moff]));
            moff += (CONT_BAR_W/TILE_WIDTH)-1;
            SetTile(xoff+0,(CONT_BAR_Y/8)+1,pgm_read_byte(&buttons_map[moff++]));
            SetTile(xoff+1,(CONT_BAR_Y/8)+1,pgm_read_byte(&buttons_map[moff]));
            lastbtn = 255;
        }
    }

    ff_mul = 1;

    if(newclick){
        if(play_state & PS_LOADED){
            if(btn == 0){ // previous file
                PlayAdjacentFile(-1);
            }else if(btn == 1){ // rewind/restart current file
                if(start_vgm(1) == 0){
                    ff_mul = 1;
                    play_state = PS_LOADED | PS_PLAYING;
                }
            }else if(btn == 2){ // pause/resume
                if(play_state & PS_PAUSE)
                    play_state = (play_state & PS_DRAWN) | PS_LOADED | PS_PLAYING;
                else
                    play_state = (play_state & PS_DRAWN) | PS_LOADED | PS_PAUSE;
            }else if(btn == 3){ // play
                if(VBP_PLAYING || start_vgm(1) == 0)
                    play_state = (play_state & PS_DRAWN) | PS_LOADED | PS_PLAYING;
            }else if(btn == 4){ // ffwd
                if(VBP_PLAYING || start_vgm(1) == 0)
                    play_state = (play_state & PS_DRAWN) | PS_LOADED | PS_PLAYING;
            }else if(btn == 5){ // next file
                PlayAdjacentFile(1);
            }
        }
        if(btn == 6){
            WaitVsync(1);
            FileSelectWindow();
            pad = oldpad = 0b0000111111111111;
            WaitVsync(1);
            play_state &= ~PS_DRAWN;
        }else if(btn == 8){ // vol-
            if(masterVolume) masterVolume--;
        }else if(btn == 9){ // vol+
            if(masterVolume < 64u) masterVolume++;
        }else if(btn == 10){ // skin prev
            DDRC = DDRC-1;
            u8 bad=1;
            while(bad){
                bad=0;
                for(u8 i=0;i<sizeof(bad_masks);i++){
                    if(DDRC == pgm_read_byte(&bad_masks[i])){ bad=1; DDRC=DDRC-1; break; }
                }
            }
        }else if(btn == 11){ // skin next
            DDRC = DDRC+1;
            u8 bad=1;
            while(bad){
                bad=0;
                for(u8 i=0;i<sizeof(bad_masks);i++){
                    if(DDRC == pgm_read_byte(&bad_masks[i])){ bad=1; DDRC=DDRC+1; break; }
                }
            }
        }else if(btn == 12){ // save pref
            SavePreferences();
        }
    }
    if(lastbtn != 255){
        if(lastbtn == 4) ff_mul = 2; // fast-forward while holding
    }
}

static void BuildFallbackTitleFromName(u32 name_pos){
    u8 i = 0;
    vgm_disown_seq();

    SpiRamSeqReadStart((u8)(name_pos >> 16), (u16)(name_pos & 0xFFFF));
    while(i < (CURRENT_TITLE_LEN - 1u)){
        char c = SpiRamSeqReadU8();
        if(!c) break;
        current_title[i++] = c;
    }
    SpiRamSeqReadEnd();

    if(i == 0u){
        static const char unknown[] PROGMEM = "Unknown";
        while(i < (CURRENT_TITLE_LEN - 1u)){
            char c = pgm_read_byte(&unknown[i]);
            if(!c) break;
            current_title[i++] = c;
        }
    }
    current_title[i] = 0;
}

static u32 ReadSpiRam32LE(u32 addr){
    u32 v = 0;
    v |= (u32)SpiRamReadU8((u8)(addr >> 16), (u16)(addr & 0xFFFF)); addr++;
    v |= (u32)SpiRamReadU8((u8)(addr >> 16), (u16)(addr & 0xFFFF)) << 8; addr++;
    v |= (u32)SpiRamReadU8((u8)(addr >> 16), (u16)(addr & 0xFFFF)) << 16; addr++;
    v |= (u32)SpiRamReadU8((u8)(addr >> 16), (u16)(addr & 0xFFFF)) << 24;
    return v;
}

static u8 ExtractLoadedVgmTitle(void){
    if(vgm_size < 0x20u) return 0;
    vgm_disown_seq();

    if(ReadSpiRam32LE(VGM_BASE_ADDR) != 0x206D6756UL) return 0; /* "Vgm " */

    u32 gd3_rel = ReadSpiRam32LE(VGM_BASE_ADDR + 0x14UL);
    if(!gd3_rel || gd3_rel > (vgm_size - 0x14UL)) return 0;

    u32 gd3_off = 0x14UL + gd3_rel;
    if(gd3_off > vgm_size || (vgm_size - gd3_off) < 12UL) return 0;

    u32 gd3_addr = VGM_BASE_ADDR + gd3_off;
    if(ReadSpiRam32LE(gd3_addr) != 0x20336447UL) return 0; /* "Gd3 " */

    u32 text_bytes = ReadSpiRam32LE(gd3_addr + 8UL);
    u32 available = vgm_size - gd3_off - 12UL;
    if(text_bytes > available) text_bytes = available;

    gd3_addr += 12UL;
    u8 i = 0;
    SpiRamSeqReadStart((u8)(gd3_addr >> 16), (u16)(gd3_addr & 0xFFFF));
    while(i < (CURRENT_TITLE_LEN - 1u) && text_bytes >= 2u){
        u8 lo = SpiRamSeqReadU8();
        u8 hi = SpiRamSeqReadU8();
        text_bytes -= 2u;

        if(lo == 0u && hi == 0u) break;
        current_title[i++] = (hi == 0u && lo >= 32u && lo < 127u) ? (char)lo : '?';
    }
    SpiRamSeqReadEnd();
    current_title[i] = 0;
    return (i != 0u);
}

static void ResetSongTitleScroll(void){
    song_title_len = 0;
    while(song_title_len < (CURRENT_TITLE_LEN - 1u) && current_title[song_title_len])
        song_title_len++;
    song_title_scroll = 0;
    song_title_hold = SONG_TITLE_HOLD_START;
    song_title_tick = 0;
}

/* Returns nonzero only when the visible title window has changed. */
static u8 UpdateSongTitleScroll(void){
    if(song_title_len <= SONG_TITLE_VISIBLE_CHARS){
        song_title_scroll = 0;
        song_title_hold = SONG_TITLE_HOLD_START;
        song_title_tick = 0;
        return 0;
    }

    if(song_title_scroll == 0u && song_title_hold){
        song_title_hold--;
        return 0;
    }

    if(++song_title_tick < SONG_TITLE_SCROLL_RATE) return 0;
    song_title_tick = 0;

    u8 cycle_len = (u8)(song_title_len + SONG_TITLE_GAP);
    song_title_scroll++;
    if(song_title_scroll >= cycle_len){
        song_title_scroll = 0;
        song_title_hold = SONG_TITLE_HOLD_START;
    }
    return 1;
}

static void UpdateCurrentTitleFromLoadedVGM(u32 name_pos){
    if(!ExtractLoadedVgmTitle()) BuildFallbackTitleFromName(name_pos);
    ResetSongTitleScroll();
}

static void PrintSongTitle(u8 x, u8 y, u8 len){
    u8 i;
    if(!(play_state & PS_LOADED) || song_title_len == 0u){
        for(i=0; i<len; i++) SetTile((u8)(x+i), y, 0);
        return;
    }

    if(song_title_len <= len){
        for(i=0; i<song_title_len; i++) UMPrintChar((u8)(x+i), y, current_title[i]);
        while(i < len){ SetTile((u8)(x+i), y, 0); i++; }
        return;
    }

    u8 cycle_len = (u8)(song_title_len + SONG_TITLE_GAP);
    for(i=0; i<len; i++){
        u8 idx = (u8)(song_title_scroll + i);
        while(idx >= cycle_len) idx = (u8)(idx - cycle_len);
        UMPrintChar((u8)(x+i), y, (idx < song_title_len) ? current_title[idx] : ' ');
    }
}

/* ---- File selection ---- */

static void FileSelectWindow(void){
    vgm_disown_seq();
    SilenceBuffer();
    ClearVram();
    SetRenderingParameters(33, SCREEN_TILES_V*TILE_HEIGHT);

    u8 *as8 = work_buf;
    u8 loaded_dir = 0;
    u8 notroot = 0;
    u16 foff = 0;
    u8 last_line = 255;

    while(1){
        WaitVsync(1);
        UpdateCursor(SCREEN_TILES_V*TILE_HEIGHT);
        u8 line = sprites[0].y/8;
        u8 click = 0;
        if(pad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT) &&
           !(oldpad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT))) click = 1;

        DrawWindow(4,2,22,SCREEN_TILES_V-3,PSTR("Select File"),PSTR("Cancel"),NULL);
        SetTile(26,2,TILE_WIN_SCRU);
        SetTile(26,SCREEN_TILES_V-1,TILE_WIN_SCRD);

        if(!loaded_dir){
            if(LoadDirData() != 0){
                ClearVram();
                DrawWindow(4,4,22,4,PSTR("Directory Error"),NULL,NULL);
                UMPrint(8,6,PSTR("READ FAILED"));
                WaitVsync(90);
                goto FILE_SELECT_END;
            }
            loaded_dir = 1;
            notroot = !IsRootDir();
            last_line = 255;
        }

        UMPrint(0,0,PSTR("Dir: "));
        SpiRamPrintString(5,0,detected_ram-512UL,0,SCREEN_TILES_H-6);
        UMPrint(5,3,notroot?PSTR(".."):PSTR("."));

        u16 shown = foff;
        if(line >= 4u && line < 14u && foff+(line-4u) < total_files)
            shown = (u16)(foff + (line-4u) + 1u);
        else if(total_files && shown < total_files)
            shown++;
        if(shown > total_files) shown = total_files;
        PrintInt(16,SCREEN_TILES_V-1,shown,1);
        PrintInt(25,SCREEN_TILES_V-1,total_files,1);
        UMPrint(18,SCREEN_TILES_V-1,PSTR("of"));

        for(u8 i=0; i<10u && foff+i<total_files; i++){
            SpiRamPrintString(5,(u8)(4u+i),(u32)(foff+i)*DIR_ENTRY_BYTES,0,20);
            if(line == (u8)(i+4u)){
                for(u8 k=5; k<26; k++) vram[(line*VRAM_TILES_H)+k] += 64;
            }
        }

        if(last_line != line){
            last_line = line;
            if(line >= 4u && line < 14u && foff+(line-4u) < total_files){
                u32 fbase = (u32)(foff+(line-4u))*DIR_ENTRY_BYTES;
                char first = SpiRamReadU8((u8)(fbase>>16),(u16)(fbase&0xFFFF));
                if(first != '/'){
                    UMPrint(0,1,PSTR("File:"));
                    SpiRamPrintString(6,1,fbase,0,20);
                }else{
                    UMPrint(0,1,PSTR("(Directory)"));
                    for(u8 i=11; i<27; i++) SetTile(i,1,0);
                }
            }else{
                for(u8 i=0; i<27; i++) SetTile(i,1,0);
            }
        }

        if(!click) continue;

        if(ButtonHit(4, SCREEN_TILES_V-1, 6, 1)){
            goto FILE_SELECT_END;
        }
        if(ButtonHit(26,2,1,1)){
            foff = (foff < 10u) ? 0u : (u16)(foff-10u);
            last_line = 255;
            continue;
        }
        if(ButtonHit(26,SCREEN_TILES_V-1,1,1)){
            if(foff+10u < total_files) foff = (u16)(foff+10u);
            last_line = 255;
            continue;
        }
        if(ButtonHit(5,3,20,1)){
            if(notroot){
                PreviousDir();
                foff = 0;
                loaded_dir = 0;
            }
            continue;
        }
        if(!ButtonHit(5,4,20,10) || line < 4u || line >= 14u) continue;

        u16 selected = (u16)(foff + (line-4u));
        if(selected >= total_files) continue;
        u32 selected_pos = (u32)selected * DIR_ENTRY_BYTES;
        char first = SpiRamReadU8((u8)(selected_pos>>16),(u16)(selected_pos&0xFFFF));
        if(first == '/'){
            SpiRamReadInto((u8)(selected_pos>>16),(u16)(selected_pos+1u),as8,32);
            NextDir((char *)as8);
            foff = 0;
            loaded_dir = 0;
            continue;
        }

        if(PlayFileIndex(selected) == 0) goto FILE_SELECT_END;

        SetRenderingParameters(33, SCREEN_TILES_V*TILE_HEIGHT);
        ClearVram();
        DrawWindow(4,4,22,4,PSTR("Load Error"),NULL,NULL);
        UMPrint(9,6,PSTR("LOAD FAILED"));
        WaitVsync(90);
        loaded_dir = 0;
        last_line = 255;
        play_state = 0;
    }

FILE_SELECT_END:
    SetRenderingParameters(33,PLAYER_RENDER_LINES);
    play_state &= ~PS_DRAWN;
    PrintSongTitle(SONG_TITLE_X,(CONT_BAR_Y/8)+2,SONG_TITLE_VISIBLE_CHARS);
    if(sprites[0].y > 20) sprites[0].y = 18;
    WaitVsync(1);
}

/* ---- Intro & main ---- */

static void Intro(void){
    return; // instant start
    UMPrint(2,8,PSTR("UzeVBP - VB Audio"));
    FadeIn(4,1);
    WaitVsync(120);
    FadeOut(3,1);
    FadeIn(1,0);
}

int main(void){
    SetFontTilesIndex(0);
    SetTileTable((const char *)tile_data);
    SetSpritesTileTable((const char *)tile_data);
    ClearVram();
    Intro();
    DrawWindow(1, 1, 28,10,NULL,NULL,NULL);
    do{
        WaitVsync(1);
    }while(DDRC != 255);
    LoadPreferences();

    //Mount SD
    FRESULT res;
    u8 i;
    for(i=0; i<10 ; i++){
        res = pf_mount(&fs);
        if(!res){
            UMPrint(3,cony++,PSTR("Mounted SD Card"));
            i = 0;
            break;
        }else if(i < 9u){
            WaitVsync(30);
        }
    }
    if(i){
        PrintByte(20,cony,res,0);
        UMPrint(3,cony++,PSTR("ERROR: SD Mount:"));
        goto MAIN_FAIL;
    }

    u8 bank_count = SpiRamInitGetSize();
    if(!bank_count){
        UMPrint(3,cony++,PSTR("ERROR: No SPI RAM detected"));
        goto MAIN_FAIL;
    }else{
        detected_ram = (u32)(bank_count*(64UL*1024UL));
        u8 moff = 21;  //>=65536
        if(bank_count > 1)   moff++;
        if(bank_count > 15)  moff++;

        PrintLong(moff,cony,(u32)detected_ram/1024UL);
        UMPrintChar(moff+1,cony,'K');
        UMPrint(3,cony++,PSTR("SPI RAM Detected:"));
        WaitVsync(60);
    }

    VBP_PLAYING = 0;
    play_state = 0;
    current_file_index = 0;
    playlist_valid = 0;
    ff_mul = 1;

    vgmEnded = 0;
    vgm_wait_44k = 0;
    vgm_samples_to_event = 0;
    vgm_wait_frac = 0;

    vbp_reset_state();

    SpiRamWriteStringEntryFlash(0, PSTR("Select File ^"));
    BuildFallbackTitleFromName(0);
    ResetSongTitleScroll();
    NextDir(NULL);
    SpiRamPrintString(4,0,(u32)(detected_ram-512),0,4);
    SetRenderingParameters(33,PLAYER_RENDER_LINES);

    sprites[0].tileIndex = TILE_CURSOR;
    sprites[0].flags = sprites[0].x = sprites[0].y = 0;

    while(1){
        WaitVsync(1);
        seeks_per_frame = 0;
        update_vbp();
        // PrintLong(8,0,seeks_per_frame);
    }
MAIN_FAIL:
    WaitVsync(240);
    SoftReset();
    return 0;
}


static FRESULT load_vgm(u32 name_pos, u8 reload){
    vgm_disown_seq();         // ensure no active SpiRamSeqRead session
    VBP_PLAYING = 0;          // we’re not playing while loading
    SilenceBuffer();          // next/previous loads must not repeat stale audio
    u8 *as8 = work_buf;
    if(!reload)
        ptime_min = ptime_sec = ptime_frame = 0;
    SetRenderingParameters(33, 10*8);
    cony = 1;
    DrawWindow(1, 0, 28,8,NULL,NULL,NULL);
    if(!BuildFilePath(name_pos, (char *)as8, SD_WORK_BYTES)) return FR_DISK_ERR;

    FRESULT fr = pf_open((const char *)as8);
    if(fr) return fr;

    if(!SdWaitReadyAndRelease()) return FR_DISK_ERR;

    u32 addr = VGM_BASE_ADDR;
    u8 bank = (u8)(addr >> 16);
    u16 off16 = (u16)(addr & 0xFFFF);

    UINT br;
    u8 *buf = as8; /* shared browser/path/SD work buffer */
    vgm_size = 0;
    u32 max_vgm_size = (detected_ram > (VGM_BASE_ADDR + 512UL))
        ? detected_ram - VGM_BASE_ADDR - 512UL : 0;

    while(1){
        fr = pf_read(buf, SD_WORK_BYTES, &br);
        if(!SdWaitReadyAndRelease()) return FR_DISK_ERR;
        if(fr) return fr;
        if(br == 0) break; // EOF
        if(vgm_size + br > max_vgm_size) return FR_DISK_ERR;

        u16 done = 0;
        while(done < br){
            u16 left = (u16)(br - done);
            u32 room32 = 0x10000UL - (u32)off16;
            u16 chunk = (room32 < left) ? (u16)room32 : left;

            SpiRamSeqWriteStart(bank, off16);
            for(u16 i=0; i<chunk; i++) SpiRamSeqWriteU8(buf[done+i]);
            SpiRamSeqWriteEnd();

            done = (u16)(done + chunk);
            off16 = (u16)(off16 + chunk);
            if (!off16 && done < br) bank++;
        }
        if (!off16) bank++;
        vgm_size += br;
    }

    return FR_OK;
}

