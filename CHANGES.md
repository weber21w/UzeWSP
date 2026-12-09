# Checkpoint 6

- Reworked the final WonderSwan mixer around the hardware's unsigned channel
  outputs instead of centering and independently scaling every channel.
- Preserves left/right volume nibbles through the mono sum and applies the
  internal-speaker range shift from sound port `0x91` before master volume.
- Added a safe 25% range fallback for minimal VGMs that never write `0x91`.
- Corrected channel-2 voice PCM: port `0x89` is now treated as unsigned 8-bit
  sample data, while the full/half left/right routing bits in `0x94` are
  applied independently.
- Removed the old per-channel gain fields and pre-master hard-clipping path.
- Added a lightweight one-sample output filter to reduce harsh aliasing when
  reducing the WonderSwan's 24 kHz output to Uzebox's 15.72 kHz stream. It can
  be disabled at compile time with `-DWSP_OUTPUT_FILTER=0`.
- Matches UzeMOD's custom-mixer scheduling by minimizing rendered scanlines
  while generating the next 262-byte audio bank.
- Updated the existing diagnostics to write valid speaker-range settings.
- Added `WSMIX.VGM`, a four-channel chord intended to expose mixer clipping.

# Checkpoint 5

- Added a current-song title scroller based on the attached Uze2A03 player.
- Reads the English track title from the loaded VGM GD3 block.
- Falls back to the selected 8.3 filename when GD3 metadata is absent or invalid.
- Stores the persistent 64-byte title in the browser-reserved top 512 bytes of
  SPI RAM, immediately below the saved filename, without reducing VGM capacity.
- Reuses `accum_span` as the on-screen title cache, adding only four bytes of
  persistent AVR state for the length, position, hold timer, and frame divider.
- Long titles hold at the beginning, scroll every eight frames, wrap through a
  three-space gap, and pause again after each complete cycle.
- Added long GD3 titles to `WSTEST.VGM` and `WSPAGES.VGM` for visible testing.

# Checkpoint 4

- Replaced the eight-page AVR wave-RAM cache with a complete 16 KiB WonderSwan
  sound-RAM image stored in SPI RAM.
- Reserved a non-overlapping SPI-RAM region below the browser's top 512 bytes;
  the VGM loader now includes that region in its capacity calculation.
- Kept only the currently selected 64-byte wave page in AVR RAM. `0xC6` writes
  update the full SPI-RAM image, and `0x8F` reloads the selected page.
- Corrected the WonderSwan noise tap table and LFSR feedback calculation.
- Reset newly enabled channel wave positions to sample 31, matching the hardware
  counter's enable behavior more closely.
- Added `NO_CHANNELS=1`, matching the current UzeMOD custom-mixer configuration
  and removing the unused stock synthesizer channel state.
- Replaced the old single-pitch `WSTEST.VGM` with a clearly stepped eight-note
  melody diagnostic.
- Added `WSPAGES.VGM`, which writes and revisits 12 wave pages to test full
  WonderSwan sound-RAM retention.

# Checkpoint 3

- Restored the project-local VSYNC custom mixer from UzeMOD.
- The Makefile now builds `soundMixerCustom.o` from `../soundMixerCustom.s`
  instead of the kernel `soundMixerVsync.s`.
- This provides `mix_buf`, `mix_pos`, `mix_bank`, `process_music`, and the audio
  output symbols without enabling the standard multi-channel mixer.

# Checkpoint 2

- Added local fallback definitions for UzeNet EEPROM block IDs 32 and 33.
- Removed the unused `UMPrintRam()` helper.
- Added pre-load and streaming VGM size checks.
- Corrected signed mouse movement and combined buttons from both ports.

# Initial WonderSwan conversion

- Corrected the project/build name from UzeVBP to UzeWSP.
- Replaced stale Virtual Boy playback code with WonderSwan `0xBC` register and
  `0xC6` memory command handling.
- Corrected the WonderSwan register map, wave addressing, command byte order,
  pitch divider, VGM SPI-RAM location, and non-WonderSwan file rejection.
