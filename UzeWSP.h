#include "player_common/title_scroll.h"
#ifndef UZEWSP_H
#define UZEWSP_H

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

extern u8 ram_tiles[];
extern u8 vram[];
extern u8 mix_buf[];
extern BYTE rcv_spi(void);
extern volatile u8 mix_bank;
extern u16 joypad1_status_lo, joypad1_status_hi;
extern u16 joypad2_status_lo, joypad2_status_hi;

#define SD_SELECT()     PORTD &= ~(1 << 6)
#define SD_DESELECT()   PORTD |=  (1 << 6)
#define Wait200ns()     asm volatile("lpm\n\tlpm\n\t")

/* UzeNet reserves EEPROM blocks 32 and 33.  The original player shares
 * block 33 so all UzeNet-aware applications use the same color setting.
 * Older kernels do not publish these identifiers, so keep local fallbacks. */
#ifndef UZENET_EEPROM_ID0
#define UZENET_EEPROM_ID0       32
#endif
#ifndef UZENET_EEPROM_ID1
#define UZENET_EEPROM_ID1       (UZENET_EEPROM_ID0 + 1)
#endif

#define BUFFER_SIZE             262
#define AUDIO_RATE_HZ           15720U
#define VGM_TIMEBASE_HZ         44100UL
#define VGM_BASE_ADDR           0x00001000UL
#define WSP_RAM_SIZE            0x00004000UL
#define VGM_RESERVED_TOP        (512UL + WSP_RAM_SIZE)
#define DIR_ENTRY_SIZE          32U
#define DIR_ENTRY_FILESIZE      28U

#define CURRENT_TITLE_LEN PLAYER_TITLE_BYTES
#define CURRENT_TITLE_ADDR      (detected_ram - 128UL)
#define SONG_TITLE_VISIBLE_CHARS PLAYER_TITLE_COLUMNS
#define SONG_TITLE_HOLD_START PLAYER_TITLE_HOLD
#define SONG_TITLE_SCROLL_RATE PLAYER_TITLE_RATE
#define SONG_TITLE_GAP PLAYER_TITLE_GAP

#ifndef WSP_OUTPUT_FILTER
#define WSP_OUTPUT_FILTER       1
#endif

#define VGM_LOADERR_NONE        0
#define VGM_LOADERR_TOO_LARGE   1
#define VGM_LOADERR_SIZE_CHANGE 2

#define CONT_BTN_W              16
#define CONT_BAR_X              40
#define CONT_BAR_W              (13 * CONT_BTN_W)
#define CONT_BTN_H              CONT_BTN_W
#define CONT_BAR_Y              0
#define CONT_BAR_H              CONT_BTN_H

#define TILE_CURSOR             129
#define TILE_WIN_TLC            (TILE_CURSOR + 1)
#define TILE_WIN_TRC            (TILE_WIN_TLC + 1)
#define TILE_WIN_BLC            (TILE_WIN_TRC + 3)
#define TILE_WIN_BRC            (TILE_WIN_BLC + 1)
#define TILE_WIN_TBAR           (TILE_WIN_TRC + 1)
#define TILE_WIN_BBAR           (TILE_WIN_TBAR + 1)
#define TILE_WIN_LBAR           (TILE_WIN_BRC + 1)
#define TILE_WIN_RBAR           (TILE_WIN_LBAR + 1)
#define TILE_WIN_SCRU           (TILE_WIN_RBAR + 1)
#define TILE_WIN_SCRD           (TILE_WIN_SCRU + 1)

#define PS_LOADED   1
#define PS_PLAYING  2
#define PS_STOP     4
#define PS_PAUSE    8
#define PS_SHUFFLE  16
#define PS_DRAWN    32

#define PTIME_X     (SCREEN_TILES_H - 9)
#define PTIME_Y     2
#define DEFAULT_COLOR_MASK 0b00000111

typedef struct {
    u16 period;
    u32 phase;
    u32 step;
    u8 volume;
} WspChannel;

typedef struct {
    WspChannel ch[4];
    u32 clock_hz;
    u16 audio_hz;
    u8 control;
    u8 output_control;
    u8 output_control_seen;
    u8 wave_page;
    u8 voice_volume;
    u8 sweep_step;
    s8 sweep_value;
    u8 noise_control;
    u8 hyper_voice;
    u16 noise_lfsr;
    u16 sweep_countdown;
    u8 master_volume;
    u8 noise_tap;
    s16 last_mix;
    u8 wave_data[64];
} WspState;

typedef struct {
    u32 base;
    u32 size;
    u32 pos;
    u8 seq_open;
} VgmStream;

static FATFS fs;
static s16 accum_span[BUFFER_SIZE];
static u8 cony = 2;
static u32 detected_ram;
static u32 wsp_ram_base;
static u16 oldpad, pad;
static u8 play_state;
static u8 masterVolume = 64;
static u16 total_files;
static u8 dirty_sectors;
static u8 ff_mul = 1;
static u16 seeks_per_frame;
static u8 ptime_min, ptime_sec, ptime_frame;
static u8 song_title_len;
static u8 song_title_scroll;
static u8 song_title_hold;
static u8 song_title_tick;

static WspState wsp;
static VgmStream vgm;
static u32 vgm_size;
static u8 vgm_load_error;
static u32 vgm_data_pos;
static u32 vgm_loop_pos;
static u32 vgm_wait_44k;
static u16 vgm_wait_audio;
static u16 vgm_wait_fraction;
static u8 wsp_playing;
static u8 vgm_looping;
static u8 vgm_ended;

static const u8 bad_masks[] PROGMEM = {
    0,1,2,3,8,9,10,11,16,17,18,19,24,25,26,27,
    64,65,66,67,72,73,74,75,80,81,82,83,88,89,90,91
};

void WSP_Reset(u32 clock_hz, u16 audio_rate_hz);
void WSP_SetMasterVolume(u8 mv);
void WSP_WriteReg(u8 reg, u8 val);
void WSP_WriteMem(u16 address, u8 val);
static void WSP_ClearWaveRam(void);
u8 WSP_MixCurrentSample(void);

static void Intro(void);
static void update_wsp(void);
static u8 start_vgm(u8 looping);
static void SilenceBuffer(void);
static FRESULT load_vgm(u8 reload, u32 expected_size);
static u32 VgmCapacity(void);

static void vgm_stream_open(u32 base_addr, u32 file_size, u32 start_off);
static void vgm_disown_seq(void);
static void vgm_seek(u32 offset);
static s16 vgm_getc(void);
static u16 vgm_get16le(void);
static u32 vgm_get32le(void);
static void vgm_skip(u32 n);
static u8 vgm_probe_wonderswan(u32 start_pos);
static void vgm_parse_until_wait(void);
static void vgm_refill_audio_wait(void);

static void InputDeviceHandler(void);
static void UpdateCursor(u8 ylimit);
static void PlayerInterface(void);
static void DrawWindow(u8 x, u8 y, u8 w, u8 h,
                       const char *title, const char *lb, const char *rb);
static void UMPrintChar(u8 x, u8 y, char c);
static void UMPrint(u8 x, u8 y, const char *s);
static u8 ButtonHit(u8 x, u8 y, u8 w, u8 h);
static void BuildFallbackTitleFromName(char *out, u8 out_max, const char *name);
static u8 CurrentTitleLen(void);
static void ResetSongTitleScroll(void);
static void SaveCurrentTitle(const char *s);
static void LoadCurrentTitle(char *out, u8 out_max);
static void UpdateSongTitleScroll(void);
static u8 vgm_extract_title_loaded(char *out, u8 out_max);
static void UpdateCurrentTitleFromLoadedVGM(void);
static void PrintSongTitle(u8 x, u8 y, u8 len);

static void LoadPreferences(void);
static void SavePreferences(void);
static u8 IsRootDir(void);
static void PreviousDir(void);
static void NextDir(char *s);
static u8 LoadDirData(u8 entry);
static void FileSelectWindow(void);

static void SpiRamWriteStringEntryFlash(u32 pos, const char *s);
static void SpiRamWriteStringEntry(u32 pos, char prefix, char *s);
static void SpiRamWriteFileEntry(u32 pos, char *s, u32 file_size);
static u32 SpiRamReadEntrySize(u32 pos);
static u16 SpiRamStringLen(u32 pos);
static u8 SpiRamPrintString(u8 x, u8 y, u32 pos, u8 invert, u8 fill);
static void SpiRamCopyStringNoBuffer(u32 dst, u32 src, u8 max);

#endif
