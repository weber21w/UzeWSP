# UzeWSP

UzeWSP is an Uzebox player for uncompressed WonderSwan VGM files. It loads a `.VGM` from SD into SPI RAM and renders the WonderSwan's four sound channels into Uzebox's 15,720 Hz unsigned 8-bit audio buffer.

## Status

This revision replaces the nonfunctional Virtual Boy/WonderSwan hybrid core with a WonderSwan-specific implementation.

Implemented:

- VGM header parsing and 44.1 kHz wait conversion
- WonderSwan VGM command `0xBC` register writes
- WonderSwan VGM command `0xC6` memory writes
- Four wavetable channels
- Channel 2 direct PCM mode with independent full/half left/right routing
- Channel 3 frequency sweep
- Channel 4 noise and WonderSwan LFSR tap modes
- VGM looping
- 1x and 2x playback
- Rejection of non-WonderSwan VGM files
- SPI-RAM file-size checks before loading and during streaming
- Joypad or SNES mouse UI control from either controller port
- GD3 current-song title display with a looping horizontal scroller

Current limitations:

- `.VGZ` is not supported on Uzebox; decompress it to `.VGM` first.
- Stereo is collapsed to mono using the WonderSwan internal-speaker mix and `0x91` range selection.
- Hyper Voice (`0x95`) is stored but not yet synthesized.
- The full 16 KiB WonderSwan sound RAM is backed by SPI RAM; only the active 64-byte wave page is cached in AVR RAM.
- `vgm/WSTEST.VGM` is a generated looping eight-note melody. `vgm/WSPAGES.VGM` cycles through 12 separately written wave pages to verify sound-RAM retention. `vgm/WSMIX.VGM` enables all four wavetable channels at once to expose clipping or range-shift errors. All diagnostics contain long GD3 titles for testing the title scroller. The original `TELEROB1.VGM` and `SPIROU-*.VGM` files were moved under `legacy_non_wonderswan/` because they target Virtual Boy and Game Boy hardware, respectively.

## Requirements

- Uzebox with SPI RAM; 128 KiB is the intended minimum
- FAT16/FAT32 SD card
- A packrom build with `dependency=` support
- Uzebox source tree with this directory at `demos/UzeWSP`

The first 4 KiB of SPI RAM is reserved for the file browser. The VGM is loaded above that area. The top 512 bytes remain reserved for browser state, and the 16 KiB immediately below them holds the WonderSwan sound-RAM image. On 128 KiB hardware, the practical maximum VGM size is approximately 107.5 KiB.

The browser records each file's FAT directory size and rejects files larger than
the detected SPI-RAM capacity before loading. The loader also checks every read
block, so a changed or stale directory entry cannot overrun SPI RAM.

## Song-title display

After a VGM loads, UzeWSP reads the first English track-title string from its
GD3 metadata. Unsupported UTF-16 characters are displayed as `?`. If the file
has no usable GD3 title, the player displays its selected filename instead.

Titles up to 18 characters remain stationary. Longer titles hold at their
starting position for 120 frames, advance one character every eight frames,
wrap through a three-space gap, and repeat. The persistent title occupies 64
bytes in the already-reserved top 512 bytes of SPI RAM; the existing
`accum_span` scratch buffer is reused as its display cache.

## Build

```text
uzebox-master/
└── demos/
    └── UzeWSP/
        ├── UzeWSP.c
        ├── UzeWSP.h
        └── default/
            └── Makefile
```

```bash
cd uzebox-master/demos/UzeWSP/default
make clean
make
```

Use unmodified upstream Uzebox commit `0d8af44` or newer. The Makefile enables `NO_CHANNELS=1` and uses the project-owned PCM mixer.

The build produces a padded `UzeWSP.uze` containing the generated `vgm/WSTEST.VGM` diagnostic through packrom's `dependency=` support. Override it with `make BUNDLED_VGM=/path/to/song.vgm`.

Copy only **`UZEWSP.UZE`** to the SD-card root and launch it. The bundled melody starts automatically; no separate runtime music or data file is required. Optional additional WonderSwan VGM files can be selected with the browser.

A build against unmodified upstream uses 37,442 bytes flash and 2,126 bytes static SRAM.

## Check a VGM before embedding or selecting it

```bash
python3 tools/vgm_inspect.py vgm/WSTEST.VGM
python3 tools/vgm_inspect.py vgm/WSPAGES.VGM
python3 tools/vgm_inspect.py vgm/WSMIX.VGM
python3 tools/vgm_inspect.py path/to/song.vgm
```

A usable file should report `identified chip: WonderSwan` and normally contain `BC` and/or `C6` writes.

## Main corrections in this revision

- Project/build name changed from `UzeVBP` to `UzeWSP`.
- Removed stale Virtual Boy VSU declarations and playback code.
- Replaced the invented per-channel register layout with WonderSwan ports `0x80` through `0x95`.
- Corrected wavetable addressing to `(wave_page << 6) + channel*16 + sample/2`.
- Backed the complete 16 KiB wave-memory space in SPI RAM instead of discarding pages from a small AVR cache.
- Corrected `0xC6` memory-address byte order.
- Replaced the clipping-prone signed channel sum with the WonderSwan's unsigned
  left/right mixer model, speaker range shift, and corrected voice-PCM routing.
- Removed an erroneous `* 32` from pitch generation.
- Moved the VGM load base from the impossible 256 KiB address to a valid 128 KiB layout.
- Removed the unused UART buffers from the build.
- Reused the existing 524-byte mixer scratch area for SD loading instead of placing a 512-byte buffer on the AVR stack.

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
