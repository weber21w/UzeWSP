#include "UzeWSP.h"
#include "player_config.h"
#include "player_common/player_network_adapter.h"
#include "player_common/vgm_metadata.h"

static const u8 noise_tap[8] PROGMEM = {14,10,13,4,8,6,9,11};

static void SilenceBuffer(void){
    for(u16 i = 0; i < BUFFER_SIZE * 2U; i++) mix_buf[i] = 0x80;
}

static u32 wsp_step_from_period(u16 period){
    u16 clocks = (u16)(2048U - (period & 0x07FFU));
    if(clocks <= 4U) return 0;

    /* Wave position advances once per (2048-period) WonderSwan clocks. */
    u32 ticks_hz = wsp.clock_hz / clocks;
    u32 whole = ticks_hz / wsp.audio_hz;
    u32 rem = ticks_hz % wsp.audio_hz;
    return (whole << 16) + ((rem << 16) / wsp.audio_hz);
}

static void wsp_recalc_step(u8 ch){
    wsp.ch[ch].step = wsp_step_from_period(wsp.ch[ch].period);
}

static u16 wsp_sweep_reload(void){
    u32 clocks_per_sample = wsp.clock_hz / wsp.audio_hz;
    if(!clocks_per_sample) clocks_per_sample = 1;
    u32 samples = ((u32)(wsp.sweep_step + 1U) * 8192UL) / clocks_per_sample;
    if(!samples) samples = 1;
    if(samples > 65535UL) samples = 65535UL;
    return (u16)samples;
}

static void wsp_load_wave_page(u8 page){
    const u32 addr = wsp_ram_base + ((u32)page << 6);
    vgm_disown_seq();
    SpiRamReadInto((u8)(addr >> 16), (u16)addr, wsp.wave_data, sizeof(wsp.wave_data));
    wsp.wave_page = page;
}

static u8 wsp_wave_read(u8 ch, u8 sample_index){
    u8 packed = wsp.wave_data[(u8)((ch << 4) + (sample_index >> 1))];
    return (sample_index & 1U) ? (packed >> 4) : (packed & 0x0F);
}

static void WSP_ClearWaveRam(void){
    vgm_disown_seq();
    SpiRamSeqWriteStart((u8)(wsp_ram_base >> 16), (u16)wsp_ram_base);
    for(u16 i = 0; i < (u16)WSP_RAM_SIZE; i++) SpiRamSeqWriteU8(0);
    SpiRamSeqWriteEnd();
    memset(wsp.wave_data, 0, sizeof(wsp.wave_data));
    wsp.wave_page = 0;
}

void WSP_Reset(u32 clock_hz, u16 audio_rate_hz){
    memset(&wsp, 0, sizeof(wsp));
    wsp.clock_hz = clock_hz ? clock_hz : 3072000UL;
    wsp.audio_hz = audio_rate_hz ? audio_rate_hz : AUDIO_RATE_HZ;
    wsp.master_volume = masterVolume;
    wsp.noise_lfsr = 0;
    wsp.sweep_countdown = 1;
    wsp.noise_tap = pgm_read_byte(&noise_tap[0]);
    for(u8 i = 0; i < 4; i++) wsp_recalc_step(i);
    WSP_SetMasterVolume(masterVolume);
}

void WSP_SetMasterVolume(u8 mv){
    if(mv > 64) mv = 64;
    wsp.master_volume = mv;
}

void WSP_WriteReg(u8 reg, u8 val){
    /* Some tools store I/O offsets 00-15 instead of ports 80-95. */
    if(reg < 0x20) reg = (u8)(reg + 0x80);

    if(reg >= 0x80 && reg <= 0x87){
        u8 ch = (u8)((reg - 0x80) >> 1);
        if(reg & 1U)
            wsp.ch[ch].period = (u16)((wsp.ch[ch].period & 0x00FFU) | ((u16)(val & 7U) << 8));
        else
            wsp.ch[ch].period = (u16)((wsp.ch[ch].period & 0x0700U) | val);
        wsp_recalc_step(ch);
        return;
    }

    if(reg >= 0x88 && reg <= 0x8B){
        wsp.ch[reg - 0x88].volume = val;
        return;
    }

    switch(reg){
        case 0x8C:
            wsp.sweep_value = (s8)val;
            break;
        case 0x8D:
            wsp.sweep_step = val;
            wsp.sweep_countdown = wsp_sweep_reload();
            break;
        case 0x8E:
            wsp.noise_control = val & 0x17U;
            wsp.noise_tap = pgm_read_byte(&noise_tap[val & 7U]);
            if(val & 0x08U) wsp.noise_lfsr = 0;
            break;
        case 0x8F:
            wsp_load_wave_page(val);
            break;
        case 0x90:{
            u8 rising = (u8)((~wsp.control) & val & 0x0F);
            for(u8 ch = 0; ch < 4; ch++){
                if(rising & (1U << ch)) wsp.ch[ch].phase = (31UL << 16);
            }
            wsp.control = val;
        }break;
        case 0x91:
            wsp.output_control = val & 0x0F;
            wsp.output_control_seen = 1;
            break;
        case 0x92:
            wsp.noise_lfsr = (u16)((wsp.noise_lfsr & 0x7F00U) | val);
            break;
        case 0x93:
            wsp.noise_lfsr = (u16)(((u16)(val & 0x7F) << 8) | (wsp.noise_lfsr & 0x00FFU));
            break;
        case 0x94:
            wsp.voice_volume = val & 0x0F;
            break;
        case 0x95:
            wsp.hyper_voice = val;
            break;
        default:
            break;
    }
}

void WSP_WriteMem(u16 address, u8 val){
    if(address >= 0x4000U) return; /* The page selector addresses the first 16 KiB. */

    const u32 addr = wsp_ram_base + address;
    vgm_disown_seq();
    SpiRamWriteU8((u8)(addr >> 16), (u16)addr, val);

    if((u8)(address >> 6) == wsp.wave_page)
        wsp.wave_data[address & 0x003FU] = val;
}

static void wsp_clock_noise(u16 ticks){
    while(ticks--){
        const u16 feedback = (u16)((1U ^ (wsp.noise_lfsr >> 7) ^
                                     (wsp.noise_lfsr >> wsp.noise_tap)) & 1U);
        wsp.noise_lfsr = (u16)(((wsp.noise_lfsr << 1) | feedback) & 0x7FFFU);
    }
}

static void wsp_clock_sweep(void){
    if((wsp.control & 0x44) != 0x44 || !wsp.sweep_value) return;
    if(--wsp.sweep_countdown) return;

    wsp.ch[2].period = (u16)((wsp.ch[2].period + wsp.sweep_value) & 0x07FFU);
    wsp_recalc_step(2);
    wsp.sweep_countdown = wsp_sweep_reload();
}

u8 WSP_MixCurrentSample(void){
    /*
     * WonderSwan wavetable and noise samples are unsigned.  Each side is
     * sample*volume, the four channels are summed, and the internal speaker
     * then combines left+right and applies the range shift from port 0x91.
     *
     * acc2 is kept in doubled, DC-centred units so a 4-bit waveform is
     * centred exactly at 7.5 without using fractions:
     *     (sample * 2 - 15) * (left_volume + right_volume)
     */
    s16 acc2 = 0;
    wsp_clock_sweep();

    for(u8 ch = 0; ch < 4; ch++){
        if(!(wsp.control & (1U << ch))) continue;

        if(ch == 1 && (wsp.control & 0x20U)){
            /* Port 0x89 is an unsigned 8-bit PCM sample in voice mode.
             * Port 0x94 independently selects full/half volume per side. */
            s16 pcm2 = (s16)(((s16)wsp.ch[ch].volume - 128) * 2);
            if(wsp.voice_volume & 0x04U) acc2 += pcm2;
            else if(wsp.voice_volume & 0x08U) acc2 += (s16)(pcm2 >> 1);
            if(wsp.voice_volume & 0x01U) acc2 += pcm2;
            else if(wsp.voice_volume & 0x02U) acc2 += (s16)(pcm2 >> 1);
            continue;
        }

        u16 old_tick = (u16)(wsp.ch[ch].phase >> 16);
        u8 wave_index = (u8)old_tick & 31U;
        u8 noise_clocking = (u8)(ch == 3 && (wsp.noise_control & 0x10U));
        u8 raw_sample;

        if(noise_clocking && (wsp.control & 0x80U))
            raw_sample = (wsp.noise_lfsr & 1U) ? 15U : 0U;
        else
            raw_sample = wsp_wave_read(ch, wave_index);

        u8 volume = wsp.ch[ch].volume;
        u8 volume_sum = (u8)((volume >> 4) + (volume & 0x0FU));
        acc2 += (s16)(((s16)raw_sample * 2 - 15) * volume_sum);

        wsp.ch[ch].phase += wsp.ch[ch].step;
        if(noise_clocking){
            u16 new_tick = (u16)(wsp.ch[ch].phase >> 16);
            wsp_clock_noise((u16)(new_tick - old_tick));
        }
    }

    /* Most logs write 0x91 and select enough speaker range to avoid wrap.
     * Older/minimal logs may omit it, so use a safe 25% fallback. */
    u8 speaker_shift = wsp.output_control_seen
                     ? (u8)((wsp.output_control >> 1) & 3U)
                     : 2U;

    s16 mixed = acc2;
    mixed >>= (speaker_shift + 1U); /* acc2 is doubled, hence the extra bit. */
    if(wsp.master_volume != 64U)
        mixed = (s16)(((s32)mixed * wsp.master_volume) >> 6);

    if(mixed < -128) mixed = -128;
    if(mixed > 127) mixed = 127;

#if WSP_OUTPUT_FILTER
    /* A one-sample moving average approximates the output filtering lost
     * when the WonderSwan's 24 kHz DAC is rendered at Uzebox's 15.72 kHz. */
    s16 filtered = (s16)((mixed + wsp.last_mix) >> 1);
    wsp.last_mix = mixed;
    mixed = filtered;
#endif
    return (u8)(mixed + 128);
}

/* -------------------- VGM stream -------------------- */

static void vgm_disown_seq(void){
    if(vgm.seq_open){
        SpiRamSeqReadEnd();
        vgm.seq_open = 0;
    }
}

static void vgm_stream_open(u32 base_addr, u32 file_size, u32 start_off){
    vgm_disown_seq();
    vgm.base = base_addr;
    vgm.size = file_size;
    vgm.pos = (start_off < file_size) ? start_off : file_size;
}

static void vgm_seek(u32 offset){
    vgm_disown_seq();
    vgm.pos = (offset < vgm.size) ? offset : vgm.size;
}

static s16 vgm_getc(void){
    if(vgm.pos >= vgm.size) return -1;
    if(!vgm.seq_open){
        u32 addr = vgm.base + vgm.pos;
        SpiRamSeqReadStart((u8)(addr >> 16), (u16)addr);
        vgm.seq_open = 1;
        seeks_per_frame++;
    }
    vgm.pos++;
    return SpiRamSeqReadU8();
}

static u16 vgm_get16le(void){
    s16 a = vgm_getc();
    s16 b = vgm_getc();
    if(a < 0 || b < 0) return 0;
    return (u16)((u16)a | ((u16)b << 8));
}

static u32 vgm_get32le(void){
    u32 v = 0;
    for(u8 i = 0; i < 4; i++){
        s16 c = vgm_getc();
        if(c < 0) return 0;
        v |= (u32)(u8)c << (i * 8);
    }
    return v;
}

static void vgm_skip(u32 n){
    u32 target = vgm.pos + n;
    if(target < vgm.pos || target > vgm.size) target = vgm.size;
    vgm_seek(target);
}

static u8 vgm_skip_known_command(u8 cmd){
    u8 n = 0;
    if(cmd >= 0x30 && cmd <= 0x3F) n = 1;
    else if(cmd >= 0x40 && cmd <= 0x4E) n = 2;
    else if(cmd == 0x4F || cmd == 0x50) n = 1;
    else if(cmd >= 0x51 && cmd <= 0x5F) n = 2;
    else if(cmd == 0x64) n = 3;
    else if(cmd >= 0xA0 && cmd <= 0xBF) n = 2;
    else if(cmd >= 0xC0 && cmd <= 0xDF) n = 3;
    else if(cmd >= 0xE0) n = 4;
    else if(cmd == 0x90 || cmd == 0x91 || cmd == 0x95) n = 4;
    else if(cmd == 0x92) n = 5;
    else if(cmd == 0x93) n = 10;
    else if(cmd == 0x94) n = 1;
    else return 0;
    vgm_skip(n);
    return 1;
}

static u8 vgm_probe_wonderswan(u32 start_pos){
    u32 saved = vgm.pos;
    vgm_seek(start_pos);

    while(vgm.pos < vgm.size){
        s16 cv = vgm_getc();
        if(cv < 0) break;
        u8 cmd = (u8)cv;
        if(cmd == 0xBC || cmd == 0xC6){
            vgm_seek(saved);
            return 1;
        }
        if(cmd == 0x66) break;
        if(cmd == 0x61) vgm_skip(2);
        else if(cmd == 0x62 || cmd == 0x63 || (cmd >= 0x70 && cmd <= 0x8F)) { }
        else if(cmd == 0x67){
            if(vgm_getc() < 0 || vgm_getc() < 0) break;
            u32 size = vgm_get32le() & 0x7FFFFFFFUL;
            vgm_skip(size);
        }else if(cmd == 0x68){
            vgm_skip(11);
        }else if(!vgm_skip_known_command(cmd)){
            break;
        }
    }

    vgm_seek(saved);
    return 0;
}

static void vgm_stop(void){
    wsp_playing = 0;
    play_state &= (u8)~PS_PLAYING;
    vgm_ended = 1;
    vgm_disown_seq();
}

static void vgm_parse_until_wait(void){
    while(wsp_playing && !vgm_wait_44k){
        s16 cv = vgm_getc();
        if(cv < 0){ vgm_stop(); return; }
        u8 cmd = (u8)cv;

        if(cmd == 0xBC){
            s16 reg = vgm_getc();
            s16 val = vgm_getc();
            if(reg < 0 || val < 0){ vgm_stop(); return; }
            WSP_WriteReg((u8)reg, (u8)val);
        }else if(cmd == 0xC6){
            s16 ah = vgm_getc();
            s16 al = vgm_getc();
            s16 val = vgm_getc();
            if(ah < 0 || al < 0 || val < 0){ vgm_stop(); return; }
            u16 address = (u16)(((u16)(u8)ah << 8) | (u8)al);
            WSP_WriteMem(address, (u8)val);
        }else if(cmd == 0x61){
            vgm_wait_44k = vgm_get16le();
        }else if(cmd == 0x62){
            vgm_wait_44k = 735;
        }else if(cmd == 0x63){
            vgm_wait_44k = 882;
        }else if(cmd >= 0x70 && cmd <= 0x7F){
            vgm_wait_44k = (cmd & 0x0F) + 1U;
        }else if(cmd >= 0x80 && cmd <= 0x8F){
            vgm_wait_44k = cmd & 0x0F;
        }else if(cmd == 0x66){
            if(vgm_looping && vgm_loop_pos && vgm_loop_pos < vgm.size)
                vgm_seek(vgm_loop_pos);
            else
                vgm_stop();
        }else if(cmd == 0x67){
            s16 compat = vgm_getc();
            s16 type = vgm_getc();
            (void)type;
            if(compat != 0x66){ vgm_stop(); return; }
            vgm_skip(vgm_get32le() & 0x7FFFFFFFUL);
        }else if(cmd == 0x68){
            vgm_skip(11);
        }else if(!vgm_skip_known_command(cmd)){
            vgm_stop();
        }
    }
}

static void vgm_refill_audio_wait(void){
    while(wsp_playing && !vgm_wait_audio){
        if(!vgm_wait_44k) vgm_parse_until_wait();
        if(vgm_wait_44k){
            u32 scaled = vgm_wait_44k * AUDIO_RATE_HZ + vgm_wait_fraction;
            vgm_wait_audio = (u16)(scaled / VGM_TIMEBASE_HZ);
            vgm_wait_fraction = (u16)(scaled % VGM_TIMEBASE_HZ);
            vgm_wait_44k = 0;
        }
    }
}

static u8 start_vgm(u8 looping){
    if(vgm_size < 0x40) return 1;
    vgm_stream_open(VGM_BASE_ADDR, vgm_size, 0);

    if(vgm_getc() != 'V' || vgm_getc() != 'g' || vgm_getc() != 'm' || vgm_getc() != ' '){
        vgm_disown_seq();
        return 2;
    }

    vgm_seek(0x08);
    u32 version = vgm_get32le();
    if(version < 0x00000150UL){
        vgm_data_pos = 0x40;
    }else{
        vgm_seek(0x34);
        u32 rel = vgm_get32le();
        vgm_data_pos = rel ? 0x34UL + rel : 0x40UL;
    }
    if(vgm_data_pos >= vgm_size){ vgm_disown_seq(); return 3; }

    vgm_seek(0x1C);
    u32 loop_rel = vgm_get32le();
    vgm_loop_pos = loop_rel ? 0x1CUL + loop_rel : 0;

    u32 clock = 0;
    if(version >= 0x00000171UL && vgm_data_pos >= 0xC4UL){
        vgm_seek(0xC0);
        clock = vgm_get32le() & 0x3FFFFFFFUL;
    }

    if(!clock && !vgm_probe_wonderswan(vgm_data_pos)){ vgm_disown_seq(); return 4; }
    if(!clock) clock = 3072000UL;

    WSP_ClearWaveRam();
    WSP_Reset(clock, AUDIO_RATE_HZ);
    WSP_SetMasterVolume(masterVolume);
    vgm_seek(vgm_data_pos);
    vgm_looping = looping;
    vgm_wait_44k = 0;
    vgm_wait_audio = 0;
    vgm_wait_fraction = 0;
    vgm_ended = 0;
    wsp_playing = 1;
    return 0;
}

static void update_wsp(void){
    u8 previous_title_scroll = song_title_scroll;

    PlayerInterface();

    if(!(play_state & PS_DRAWN)){
        ClearVram();
        DrawMap(5, 0, buttons_map);
        PrintSongTitle((CONT_BAR_X / 8), (CONT_BAR_Y / 8) + 2,
                       SONG_TITLE_VISIBLE_CHARS);
        play_state |= PS_DRAWN;
    }else{
        UpdateSongTitleScroll();
        if(song_title_scroll != previous_title_scroll)
            PrintSongTitle((CONT_BAR_X / 8), (CONT_BAR_Y / 8) + 2,
                           SONG_TITLE_VISIBLE_CHARS);
    }

    if((play_state & PS_PAUSE) || !(play_state & PS_PLAYING)){
        SilenceBuffer();
        goto DRAW_TIMER;
    }

    if(++ptime_frame >= 60U){
        ptime_frame = 0;
        if(++ptime_sec > 59U){
            ptime_sec = 0;
            if(++ptime_min > 99U) ptime_min = 99U;
        }
    }

    /* Match UzeMOD's custom-mixer scheduling: minimize active rendering
     * while the next 262-sample bank is generated. */
    SetRenderingParameters(33, 1);

    u16 base = mix_bank ? 0U : BUFFER_SIZE;
    u8 *out = &mix_buf[base];
    u16 remain = BUFFER_SIZE;

    while(remain){
        if(!wsp_playing){
            while(remain--) *out++ = 0x80;
            break;
        }

        if(!vgm_wait_audio) vgm_refill_audio_wait();
        if(!wsp_playing) continue;

        u16 chunk = (u16)((vgm_wait_audio + ff_mul - 1U) / ff_mul);
        if(!chunk) chunk = 1;
        if(chunk > remain) chunk = remain;

        for(u16 i = 0; i < chunk; i++) *out++ = WSP_MixCurrentSample();

        u16 consumed = (ff_mul == 2) ? (u16)(chunk << 1) : chunk;
        vgm_wait_audio = (consumed >= vgm_wait_audio) ? 0 : (u16)(vgm_wait_audio - consumed);
        remain = (u16)(remain - chunk);
    }

DRAW_TIMER:
    UMPrint(PTIME_X, PTIME_Y, PSTR("  :  :  "));
    PrintByte(PTIME_X + 8, PTIME_Y, (u8)(ptime_frame << 1), 1);
    PrintByte(PTIME_X + 5, PTIME_Y, ptime_sec, 1);
    PrintByte(PTIME_X + 2, PTIME_Y, ptime_min, 0);
    UMPrintChar(PTIME_X + 3, PTIME_Y, ':');
    UMPrintChar(PTIME_X + 6, PTIME_Y, ':');
    SetRenderingParameters(33, 24);
}

/* -------------------- UI / helpers (unchanged) -------------------- */

static void UMPrintChar(u8 x, u8 y, char c){
    if(c >= 'a') c -= 32;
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
    ebs.id = UZENET_EEPROM_ID1; // reuse Uzenet color pref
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
    ebs.id = UZENET_EEPROM_ID1;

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
    for(; i<DIR_ENTRY_SIZE; i++){
        c = pgm_read_byte(s++);
        SpiRamSeqWriteU8(c);
        if(!c) break;
    }
    while(++i < DIR_ENTRY_SIZE) SpiRamSeqWriteU8('\0');
    SpiRamSeqWriteEnd();
}

static void SpiRamWriteStringEntry(u32 pos, char prefix, char *s){
    vgm_disown_seq();
    SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));
    u8 i=0;
    if(prefix){ SpiRamSeqWriteU8(prefix); i++; }
    for(; i<DIR_ENTRY_SIZE; i++){
        u8 c = *s++;
        SpiRamSeqWriteU8(c);
        if(!c) break;
    }
    while(++i < DIR_ENTRY_SIZE) SpiRamSeqWriteU8('\0');
    SpiRamSeqWriteEnd();
}

/* File entries keep the display/open name as a normal zero-terminated string,
 * plus the directory-reported size in the final four bytes.  Petit FatFs uses
 * 8.3 names here, so bytes 28..31 are safely outside the filename. */
static void SpiRamWriteFileEntry(u32 pos, char *s, u32 file_size){
    vgm_disown_seq();
    SpiRamSeqWriteStart((u8)(pos>>16),(u16)(pos&0xFFFF));

    u8 ended = 0;
    for(u8 i=0; i<DIR_ENTRY_FILESIZE; i++){
        u8 c = ended ? 0 : (u8)*s++;
        if(!c) ended = 1;
        SpiRamSeqWriteU8(c);
    }
    for(u8 i=0; i<4; i++)
        SpiRamSeqWriteU8((u8)(file_size >> (i * 8)));

    SpiRamSeqWriteEnd();
}

static u32 SpiRamReadEntrySize(u32 pos){
    pos += DIR_ENTRY_FILESIZE;
    u32 size = 0;
    for(u8 i=0; i<4; i++,pos++)
        size |= (u32)SpiRamReadU8((u8)(pos>>16),(u16)pos) << (i * 8);
    return size;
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
    u8 ret=255;
    for(;;){
        char c = SpiRamSeqReadU8();
        if(ret==255) ret = (c=='/')?1:0;
        if(c=='\0'){
            while(fill){ SetTile(x++,y,0); fill--; }
            break;
        }
        if(invert) c += 64;
        if(fill) fill--;
        UMPrintChar(x++,y,c);
    }
    SpiRamSeqReadEnd();
    return ret;
}

static void SpiRamCopyStringNoBuffer(u32 dst, u32 src, u8 max){
    while(max--){
        char c = SpiRamReadU8(0,(u16)(src&0xFFFF));
        SpiRamWriteU8((u8)(dst>>16),(u16)(dst&0xFFFF), c);
        if(!c) return;
        src++; dst++;
    }
    dst--;
    SpiRamWriteU8(0,(u16)(dst&0xFFFF), '\0');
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
    u32 last_slash = 0;
    SpiRamSeqReadStart((u8)(base>>16),(u16)(base&0xFFFF)); seeks_per_frame++;
    for(u16 i=0;i<slen-1;i++) if(SpiRamSeqReadU8()=='/') last_slash = i;
    SpiRamSeqReadEnd();
    if(last_slash == 0) last_slash = 1;
    base += (u32)last_slash;
    SpiRamWriteU8((u8)(base>>16),(u16)(base&0xFFFF),0);
}

static void NextDir(char *s){
    u32 base = (u32)(detected_ram-512);
    if(s==NULL){ SpiRamWriteStringEntryFlash(base, PSTR("/")); return; }
    base += (u32)SpiRamStringLen(base);
    u8 isroot = IsRootDir();
    SpiRamSeqWriteStart((u8)(base>>16),(u16)(base&0xFFFF));
    if(!isroot) SpiRamSeqWriteU8('/');
    while(1){
        u8 c = *s++;
        SpiRamSeqWriteU8(c);
        if(c==0)
            break;

    }
    SpiRamSeqWriteEnd();
}

static u8 LoadDirData(u8 entry){
    total_files = 0;
    u8 *as8 = (u8 *)accum_span;

    SpiRamReadInto(0,0,as8,64);//save last loaded song, if any
    u32 base = (u32)(detected_ram-64);
    SpiRamWriteFrom((u8)(base>>16),(u16)(base&0xFFFF),as8,64);

    base = (u32)(entry*DIR_ENTRY_SIZE);
    SpiRamReadInto((u8)(base>>16),(u16)(base&0xFFFF),as8,DIR_ENTRY_SIZE);//load selected filename from GUI
    base = (u32)(detected_ram-512);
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

            if(total_files >= (VGM_BASE_ADDR / DIR_ENTRY_SIZE)) continue;
            if((fno.fattrib & AM_DIR)){//directory?
                SpiRamWriteStringEntry((u32)(total_files*DIR_ENTRY_SIZE), '/', fno.fname);
                total_files++;
            }else{//file, make sure it's a VGM
                u8 valid = 0;
                for(u8 i=0; i<13-3; i++){
                    if(fno.fname[i+0] == 0) break;
                    if((fno.fname[i+0] == '.') && (fno.fname[i+1] == 'V') && (fno.fname[i+2] == 'G') && (fno.fname[i+3] == 'M')){
                        valid = 1; break;
                    }
                }
                if(valid){
                    SpiRamWriteFileEntry((u32)(total_files*DIR_ENTRY_SIZE), fno.fname, (u32)fno.fsize);
                    total_files++;
                }
            }
        }
        dirty_sectors = 1+((total_files*64)/512);
        return 0;
    }
    dirty_sectors = 1+((total_files*64)/512);
    return res;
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
    u16 port_pad[2];
    port_pad[0] = ReadJoypad(0);
    port_pad[1] = ReadJoypad(1);
    pad = port_pad[0] | port_pad[1];

    u8 speed = (pad & BTN_SR) ? 1 : 2;

    const s16 max_x = (s16)(SCREEN_TILES_H*TILE_WIDTH-TILE_WIDTH);
    const s16 max_y = (ylimit > TILE_HEIGHT) ? (s16)(ylimit-TILE_HEIGHT) : 0;
    s16 cursor_x = sprites[0].x;
    s16 cursor_y = sprites[0].y;

    if(pad & BTN_LEFT)       cursor_x -= speed;
    else if(pad & BTN_RIGHT) cursor_x += speed;

    if(pad & BTN_UP)         cursor_y -= speed;
    else if(pad & BTN_DOWN)  cursor_y += speed;

    for(u8 i=0;i<2;i++){
        u16 p = port_pad[i];
        if(!(p & MOUSE_SIGNATURE)) continue;

        s16 deltax, deltay;
        u16 mouse_data;
        if(i==0){
            mouse_data = joypad1_status_hi;
        }else{
            mouse_data = joypad2_status_hi;
        }

        deltax = (s16)(mouse_data & 0x007F);
        deltay = (s16)((mouse_data >> 8) & 0x007F);
        if(mouse_data & 0x8000) deltax = -deltax;
        if(mouse_data & 0x0080) deltay = -deltay;

        cursor_x += deltax;
        cursor_y += deltay;
    }

    if(cursor_x < 0) cursor_x = 0;
    else if(cursor_x > max_x) cursor_x = max_x;
    if(cursor_y < 0) cursor_y = 0;
    else if(cursor_y > max_y) cursor_y = max_y;

    sprites[0].x = (u8)cursor_x;
    sprites[0].y = (u8)cursor_y;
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
        if(pad & BTN_Y){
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
            if(btn == 2){ // pause
                if(play_state & PS_PAUSE) play_state ^= PS_PAUSE;
                else play_state = PS_LOADED|PS_PAUSE;
            }else if(btn == 3){ // play/restart
                if(!wsp_playing) start_vgm(1);
                play_state = PS_LOADED|PS_DRAWN|PS_PLAYING;
            }else if(btn == 4){ // ffwd
                if(!wsp_playing) start_vgm(1);
                play_state = PS_LOADED|PS_DRAWN|PS_PLAYING;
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
            WSP_SetMasterVolume(masterVolume);
        }else if(btn == 9){ // vol+
            masterVolume++;
            if(masterVolume > 64) masterVolume = 64;
            WSP_SetMasterVolume(masterVolume);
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

static void BuildFallbackTitleFromName(char *out, u8 out_max, const char *name){
    u8 i = 0;

    if(!out_max) return;

    if(name){
        while(i < (u8)(out_max - 1U) && name[i]){
            out[i] = name[i];
            i++;
        }
    }

    if(!i){
        static const char unknown[] PROGMEM = "Unknown";
        while(i < (u8)(out_max - 1U)){
            char value = (char)pgm_read_byte(&unknown[i]);
            if(!value) break;
            out[i++] = value;
        }
    }

    out[i] = 0;
}

static u8 CurrentTitleLen(void){
    u8 i;
    u32 pos = CURRENT_TITLE_ADDR;

    vgm_disown_seq();
    for(i = 0; i < (CURRENT_TITLE_LEN - 1U); i++){
        if(SpiRamReadU8((u8)(pos >> 16), (u16)pos) == 0) break;
        pos++;
    }
    return i;
}

static void ResetSongTitleScroll(void){
    song_title_len = CurrentTitleLen();
    song_title_scroll = 0;
    song_title_hold = SONG_TITLE_HOLD_START;
    song_title_tick = 0;
}

static void SaveCurrentTitle(const char *s){
    u8 i = 0;
    u32 pos = CURRENT_TITLE_ADDR;

    vgm_disown_seq();
    while(i < (CURRENT_TITLE_LEN - 1U)){
        char value = s[i];
        SpiRamWriteU8((u8)(pos >> 16), (u16)pos, (u8)value);
        i++;
        pos++;
        if(!value) break;
    }

    if(i == (CURRENT_TITLE_LEN - 1U)){
        SpiRamWriteU8((u8)(pos >> 16), (u16)pos, 0);
        i++;
        pos++;
    }

    while(i < CURRENT_TITLE_LEN){
        SpiRamWriteU8((u8)(pos >> 16), (u16)pos, 0);
        i++;
        pos++;
    }
}

static void LoadCurrentTitle(char *out, u8 out_max){
    u8 i = 0;
    u32 pos = CURRENT_TITLE_ADDR;

    if(!out_max) return;

    vgm_disown_seq();
    while(i < (u8)(out_max - 1U)){
        char value = (char)SpiRamReadU8((u8)(pos >> 16), (u16)pos);
        out[i++] = value;
        pos++;
        if(!value) break;
    }
    out[out_max - 1U] = 0;
}

static void UpdateSongTitleScroll(void){
    PlayerTitleAdvance(song_title_len, SONG_TITLE_VISIBLE_CHARS,
        &song_title_scroll, &song_title_hold, &song_title_tick);
}

static u8 wsp_ram_read8(u32 address){
    return SpiRamReadU8((u8)(address >> 16), (u16)address);
}



static u8 vgm_extract_title_loaded(char *out, u8 out_max){
    vgm_disown_seq();
    return VgmGd3ReadField(wsp_ram_read8, VGM_BASE_ADDR, vgm_size,
                          VGM_GD3_TRACK_EN, out, out_max);
}

static void UpdateCurrentTitleFromLoadedVGM(void){
    char *title = (char *)(void *)accum_span;
    char *name = title + CURRENT_TITLE_LEN;

    if(!vgm_extract_title_loaded(title, CURRENT_TITLE_LEN)){
        SpiRamReadInto(0, 0, (u8 *)name, DIR_ENTRY_SIZE);
        name[DIR_ENTRY_SIZE - 1U] = 0;
        BuildFallbackTitleFromName(title, CURRENT_TITLE_LEN, name);
    }

    SaveCurrentTitle(title);
    LoadCurrentTitle(title, CURRENT_TITLE_LEN);
    ResetSongTitleScroll();
}

static void PrintSongTitle(u8 x, u8 y, u8 len){
    char *title = (char *)(void *)accum_span;
    for(u8 i = 0; i < len; i++){
        u8 index = PlayerTitleIndex(song_title_len, song_title_scroll, i, len);
        if(index == PLAYER_TITLE_BLANK) SetTile(x + i, y, 0);
        else UMPrintChar(x + i, y, title[index]);
    }
}

/* ---- File select (your version, unchanged aside from comments) ---- */

static void FileSelectWindow(){
    SilenceBuffer();
    ClearVram();
    SetRenderingParameters(33, SCREEN_TILES_V*TILE_HEIGHT);

    u8 layer = 1;
    u8 loaded_dir = 0;
    u8 notroot = 0;
    u16 foff = 0;
    u8 lastclick = 255;
    u8 last_line = 255;
    while(1){
        WaitVsync(1);
        UpdateCursor(SCREEN_TILES_V*TILE_HEIGHT);
#if PLAYER_NETWORK
        if((pad & BTN_SR) && !(oldpad & BTN_SR)){
            PlayerBrowseNetwork();
            goto FILE_SELECT_END;
        }
#endif
        u8 line = sprites[0].y/8;
        u8 click = 0;
        if(lastclick < 20) lastclick++;
        if(pad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT) && !(oldpad & (BTN_Y|BTN_SL|BTN_SR|BTN_MOUSE_LEFT)))
            click = 1;

        if(layer == 0){
            DrawWindow(8,2,14,5,PSTR("Open File"),PSTR("Cancel"),NULL);
            UMPrint(10,4,PSTR("SD Card(L)"));
            UMPrint(10,5,PSTR("Network(R)"));
            if(line == 4 || line == 5){
                for(u8 i=9; i<8+14; i++)
                    vram[(line*VRAM_TILES_H)+i] += 64;
            }

            if(click){
                if(pad & (BTN_SL|BTN_SR)){
                    layer = (pad&BTN_SL)?1:2;
                }else if(line == 7 && sprites[0].x > 9*8 && sprites[0].x < 15*8){//cancel
                    goto FILE_SELECT_END;
                }else if(line == 4){//SD card
                    layer = 1;
                }else if(line == 5){//network
                    layer = 2;
                }
            }
        }else if(layer == 1){//SD load
            u8 *as8 = (u8 *)accum_span;
            DrawWindow(4,2,22,SCREEN_TILES_V-3,PSTR("Select File"),PSTR("Cancel"),NULL);
#if PLAYER_NETWORK
            PlayerTextFlash(19,2,PSTR("R:NET"));
#endif
            u8 fline = 0;
            if(line < 4)
                fline = (foff)?foff+1:0;
            else if(line > 3 && line < 4+10 && (foff+(line-4)) < total_files)
                fline = (foff+(line-3));
            else
                fline = ((foff+10)>total_files)?total_files:foff+10;
            PrintInt(16,SCREEN_TILES_V-1,fline,1);
            PrintInt(25,SCREEN_TILES_V-1,total_files,1);
            UMPrint(18,SCREEN_TILES_V-1,PSTR("of"));
            SetTile(26,2,TILE_WIN_SCRU);
            SetTile(26,SCREEN_TILES_V-1,TILE_WIN_SCRD);
            if(!loaded_dir){
                LoadDirData(0);
                loaded_dir = 1;
                notroot = !IsRootDir();
                UMPrint(0,0,PSTR("Dir: "));
                SpiRamPrintString(5,0,(u32)(detected_ram-512),0,SCREEN_TILES_H-6);//current path
            }
            UMPrint(5,3,notroot?PSTR(".."):PSTR("."));

            for(u16 i=0; i<10; i++){
                if(foff+i >= total_files)
                    break;
                SpiRamPrintString(5,4+i,((foff+i)*DIR_ENTRY_SIZE),0,0);
                if(line == i+4){
                    for(u8 k=5; k<26; k++)
                        vram[(line*VRAM_TILES_H)+k] += 64;
                }
            }
            if(last_line != line){
                last_line = line;
                if(line > 3 && line < 4+10 && (foff+(line-4)) < total_files){
                    u32 fbase = (u32)((foff+(line-4))*DIR_ENTRY_SIZE);
                    SpiRamReadInto((u8)(fbase>>16), (u16)(fbase&0xFFFF), as8, DIR_ENTRY_SIZE);
                    if(as8[0] != '/'){
                        UMPrint(0,1,PSTR("File: "));
                        SpiRamPrintString(6,1,fbase,0,20);
                    }else{
                        UMPrint(0,1,PSTR("(Directory)"));
                        for(u8 i=11; i<7+20; i++) SetTile(i,1,0);
                    }
                }else{
                    for(u8 i=0; i<7+20; i++) SetTile(i,1,0);
                }
            }
            if(click){
                if(ButtonHit(4, SCREEN_TILES_V-1, 6, 1)){//cancel
                    goto FILE_SELECT_END;
                }else if(ButtonHit(26,2,1,1)){//up scroll
                    if(foff < 10) foff = 0; else foff -= 10;
                }else if(ButtonHit(26,SCREEN_TILES_V-1,1,1)){//down scroll
                    if(foff+10 <= total_files) foff += 10;
                }else if(ButtonHit(5,4,20,10)){//filename area?
                    if(foff+(line-4) < total_files){
                        u32 entry_pos = (u32)((foff+(line-4))*DIR_ENTRY_SIZE);
                        u32 listed_size = SpiRamReadEntrySize(entry_pos);
                        SpiRamCopyStringNoBuffer(0, entry_pos, DIR_ENTRY_SIZE);//copy filename only to first entry
                        char c = SpiRamReadU8(0, 0);
                        if(c == '/'){//enter directory
                            loaded_dir = 0;
                            SpiRamReadInto(0,1,as8,64);//skip '/'
                            NextDir((char *)as8);
                        }else { //file
                            FRESULT fr = load_vgm(0, listed_size);
                            u8 start_error = (fr == FR_OK) ? start_vgm(1) : 0xFF;
                            if(fr == FR_OK && start_error == 0){
                                UpdateCurrentTitleFromLoadedVGM();
                                ff_mul = 1;
                                play_state = PS_LOADED | PS_PLAYING;
                                goto FILE_SELECT_END;
                            }

                            wsp_playing = 0;
                            play_state = 0;
                            ClearVram();
                            DrawWindow(5,4,20,4,PSTR("VGM Error"),NULL,NULL);
                            if(start_error == 4)
                                UMPrint(7,6,PSTR("Not WonderSwan VGM"));
                            else if(vgm_load_error == VGM_LOADERR_TOO_LARGE)
                                UMPrint(7,6,PSTR("File too large"));
                            else if(vgm_load_error == VGM_LOADERR_SIZE_CHANGE)
                                UMPrint(7,6,PSTR("File size changed"));
                            else if(fr != FR_OK)
                                UMPrint(7,6,PSTR("File load failed"));
                            else
                                UMPrint(7,6,PSTR("Invalid VGM file"));
                            WaitVsync(90);
                            loaded_dir = 0;
                            last_line = 255;
                            continue;
                        }
                    }
                }else if(ButtonHit(5,3,20,1)){//previous directory?
                    if(notroot){
                        PreviousDir();
                        loaded_dir = 0;
                    }
                }
            }
        }else{//network load (not implemented)
            break;
        }
    }
FILE_SELECT_END:
    SpiRamCopyStringNoBuffer((u32)(detected_ram-64), 0, 64);//save currently playing file
    LoadCurrentTitle((char *)(void *)accum_span, CURRENT_TITLE_LEN);
    play_state &= (u8)~PS_DRAWN;
    PrintSongTitle((CONT_BAR_X/8),(CONT_BAR_Y/8)+2,SONG_TITLE_VISIBLE_CHARS);
    if(sprites[0].y > 20) sprites[0].y = 18;
    WaitVsync(1);
}

/* ---- Intro & main ---- */

static void Intro(void){
    return; // instant start
    UMPrint(2,8,PSTR("UzeWSP - WS Audio"));
    FadeIn(4,1);
    WaitVsync(120);
    FadeOut(3,1);
    FadeIn(1,0);
}

int main(void){
    SetFontTilesIndex(0);
    SetTileTable(tile_data);
    SetSpritesTileTable(tile_data);
    ClearVram();
    Intro();
    DrawWindow(1, 1, 28, 10, NULL, NULL, NULL);
    do{ WaitVsync(1); }while(DDRC != 255);
    LoadPreferences();

    FRESULT res;
    u8 i;
    for(i = 0; i < 10; i++){
        res = pf_mount(&fs);
        if(!res){
            UMPrint(3, cony++, PSTR("Mounted SD Card"));
            i = 0;
            break;
        }
    }
    if(i){
        PrintByte(20, cony, res, 0);
        UMPrint(3, cony++, PSTR("ERROR: SD Mount:"));
        goto MAIN_FAIL;
    }

    u8 bank_count = SpiRamInitGetSize();
    if(!bank_count){
        UMPrint(3, cony++, PSTR("ERROR: No SPI RAM detected"));
        goto MAIN_FAIL;
    }

    detected_ram = (u32)bank_count * 65536UL;
    if(detected_ram <= VGM_BASE_ADDR + VGM_RESERVED_TOP){
        UMPrint(3, cony++, PSTR("ERROR: SPI RAM too small"));
        goto MAIN_FAIL;
    }
    wsp_ram_base = detected_ram - VGM_RESERVED_TOP;

    u8 moff = 21;
    if(bank_count > 1) moff++;
    if(bank_count > 15) moff++;
    PrintLong(moff, cony, detected_ram / 1024UL);
    UMPrintChar(moff + 1, cony, 'K');
    UMPrint(3, cony++, PSTR("SPI RAM Detected:"));
    WaitVsync(60);

    wsp_playing = 0;
    play_state = 0;
    ff_mul = 1;
    vgm_stream_open(VGM_BASE_ADDR, 0, 0);
    WSP_Reset(3072000UL, AUDIO_RATE_HZ);
    ((char *)(void *)accum_span)[0] = 0;
    SaveCurrentTitle((char *)(void *)accum_span);
    LoadCurrentTitle((char *)(void *)accum_span, CURRENT_TITLE_LEN);
    ResetSongTitleScroll();

    NextDir(NULL);
    SpiRamWriteStringEntryFlash(0, PSTR("/UZEWSP.UZE"));
    if(load_vgm(0, 0) == FR_OK && start_vgm(1) == 0){
        UpdateCurrentTitleFromLoadedVGM();
        play_state = PS_LOADED | PS_PLAYING;
    }
    SpiRamPrintString(4, 0, detected_ram - 512UL, 0, 4);
    SetRenderingParameters(33, 16);

    sprites[0].tileIndex = TILE_CURSOR;
    sprites[0].flags = sprites[0].x = sprites[0].y = 0;

    while(1){
        WaitVsync(1);
        seeks_per_frame = 0;
        update_wsp();
    }

MAIN_FAIL:
    WaitVsync(240);
    SoftReset();
    return 0;
}

static u32 VgmCapacity(void){
    if(detected_ram <= VGM_BASE_ADDR + VGM_RESERVED_TOP) return 0;
    return detected_ram - VGM_BASE_ADDR - VGM_RESERVED_TOP;
}

static FRESULT load_vgm(u8 reload, u32 expected_size){
    vgm_disown_seq();
    wsp_playing = 0;
    vgm_load_error = VGM_LOADERR_NONE;
    u8 *buffer = (u8 *)accum_span; /* 524-byte shared scratch area, avoids AVR stack use. */

    const u32 capacity = VgmCapacity();
    if(expected_size > capacity){
        vgm_size = 0;
        vgm_load_error = VGM_LOADERR_TOO_LARGE;
        return FR_DISK_ERR;
    }

    if(!reload) ptime_min = ptime_sec = ptime_frame = 0;
    SetRenderingParameters(33, 10 * 8);
    cony = 1;
    DrawWindow(1, 0, 28, 8, NULL, NULL, NULL);
    SpiRamReadInto(0, 0, buffer, DIR_ENTRY_SIZE);

    u32 file_offset = strcmp_P((char *)buffer, PSTR("/UZEWSP.UZE")) == 0 ? 61952UL : 0;
    FRESULT fr = pf_open((const char *)buffer);
    if(fr) return fr;
    if(fs.fsize <= file_offset || fs.fsize - file_offset > capacity){
        vgm_load_error = VGM_LOADERR_TOO_LARGE;
        return FR_DISK_ERR;
    }
    fr = pf_lseek(file_offset);
    if(fr) return fr;

    while(rcv_spi() != 0xFF);
    SD_DESELECT();

    u32 addr = VGM_BASE_ADDR;
    UINT br;
    vgm_size = 0;

    for(;;){
        fr = pf_read(buffer, 512, &br);
        while(rcv_spi() != 0xFF);
        SD_DESELECT();
        if(fr) return fr;
        if(!br) break;

        if((u32)br > capacity - vgm_size){
            vgm_size = 0;
            vgm_load_error = VGM_LOADERR_TOO_LARGE;
            return FR_DISK_ERR;
        }

        SpiRamSeqWriteStart((u8)(addr >> 16), (u16)addr);
        for(u16 i = 0; i < br; i++) SpiRamSeqWriteU8(buffer[i]);
        SpiRamSeqWriteEnd();
        addr += br;
        vgm_size += br;
    }

    if(expected_size && vgm_size != expected_size){
        vgm_size = 0;
        vgm_load_error = VGM_LOADERR_SIZE_CHANGE;
        return FR_DISK_ERR;
    }

    vgm_stream_open(VGM_BASE_ADDR, vgm_size, 0);
    return FR_OK;
}

#if PLAYER_NETWORK
static void PlayerPrepareNetwork(void){vgm_disown_seq();}
static u8 PlayerStartNetworkFile(u32 size){vgm_size=size; if(start_vgm(1)) return 0; UpdateCurrentTitleFromLoadedVGM(); play_state=PS_LOADED|PS_PLAYING; return 1;}
static void PlayerRestoreBundledFile(void){SpiRamWriteStringEntryFlash(0,PSTR(PLAYER_ROM_PATH)); if(load_vgm(0,0)==FR_OK) PlayerStartNetworkFile(vgm_size);}
#endif
