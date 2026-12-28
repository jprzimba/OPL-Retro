# MAME Core

Initial MAME emulator core **built into OPL itself** (no external ELF).

Current scope:

- CPS1 video and QSound audio support.
- Supported QSound sets:
  - Cadillacs and Dinosaurs: `dino`, `dinou`, `dinoa`, `dinoj`
  - Warriors of Fate / Sangokushi II: `wof`, `wofr1`, `wofu`, `wofa`, `wofj`
  - The Punisher: `punisher`, `punisheru`, `punisherh`, `punisherj`
  - Saturday Night Slam Masters / Muscle Bomber: `slammast`, `slammastu`, `mbomberj`, `mbombrd`, `mbombrdj`
- Split clone sets automatically load their parent archive from the same folder when present.
- Audio uses the Kabuki-decrypted QSound Z80 driver (8 MHz, 250 Hz timer IRQ) and a QSound DL-1425 HLE DSP with embedded mix/filter/ADPCM tables, resampled to 48 kHz stereo for `audsrv`.

Source files:

- `core/mame/cps1.c` - CPS1 bus, memory map, inputs, EEPROM and frame timing
- `core/mame/cps1_m68k.c` - Motorola 68000 CPU core
- `core/mame/cps1_video.c` - CPS-A/CPS-B, palette, tilemaps, sprites and RGB555 output
- `core/mame/cps1_qsound.c` - Kabuki Z80/QSound scheduler, sample resampling and cycle timing
- `core/mame/qsound.c` - QSound DL-1425 HLE DSP (voices, ADPCM, FIR, echo and delay lines)
- `core/mame/cps1_rom.c` - archived ROM matching and loading
- `core/mame/mame_ps2.c` - PS2 integration (archive loading, 48 kHz stereo audio and video output)
- `core/mame/mame_titles.c` - MAME game title lookup from the bundled XML database
- `core/mame/mame.xml` - CPS1 game title database extracted from the MAME Arcade XML database
- `core/mame/cps1.h` - CPS1 machine state and internal APIs
- `core/mame/mame.h` - API used by the RETRO tab

## Usage

1. Copy one or more supported CPS1 QSound ROM archives (for example `dino.zip` or `wofa.zip` plus its `wof.zip` parent) to `RETRO/mame`.
2. In the **RETRO** tab of OPL, select `mame`, then the game and press X/Cross.
3. Press R2 in-game to toggle the diagnostics overlay. It also shows averaged per-frame profiling: 68000, Z80, QSound DSP, rendering, audio and audio-wait times in milliseconds, plus total frame time.

## Controls

| CPS1 | PS2 Controller |
| --- | --- |
| D-Pad | D-Pad |
| Button 1 | Square |
| Button 2 | Cross (X) |
| Button 3 | Circle |
| Button 4 | Triangle |
| Button 5 | L1 |
| Button 6 | R1 |
| Coin 1 | Select |
| Start 1 | Start |
| Diagnostics overlay | R2 |
| Exit game | Start + Select |

Cadillacs and Dinosaurs, Warriors of Fate and The Punisher use buttons 1-6 as mapped above; Slam Masters uses buttons 1-3. The diagnostics overlay shows CPU state, CPS1 video registers, current FPS and per-frame profiling.
