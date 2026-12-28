# MAME Core

Initial MAME emulator core **built into OPL itself** (no external ELF).

Current scope:

- CPS1 video-only support.
- First supported set: Cadillacs and Dinosaurs World 930201 (`dino`).
- Audio (Z80 / QSound) is not implemented yet.

Source files:

- `core/mame/cps1.c` - CPS1 bus, memory map, inputs, EEPROM and frame timing
- `core/mame/cps1_m68k.c` - Motorola 68000 CPU core
- `core/mame/cps1_video.c` - CPS-A/CPS-B, palette, tilemaps, sprites and RGB555 output
- `core/mame/cps1_rom.c` - archived ROM matching and loading
- `core/mame/mame_ps2.c` - PS2 integration (archive loading and video output)
- `core/mame/mame_titles.c` - MAME game title lookup from the bundled XML database
- `core/mame/mame.xml` - CPS1 game title database extracted from the MAME Arcade XML database
- `core/mame/cps1.h` - CPS1 machine state and internal APIs
- `core/mame/mame.h` - API used by the RETRO tab

## Usage

1. Copy the `dino.zip` ROM set to `RETRO/mame`.
2. In the **RETRO** tab of OPL, select `mame`, then the game and press X/Cross.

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

Cadillacs and Dinosaurs uses buttons 1-3; buttons 4-6 are mapped for future CPS1/MAME games. The diagnostics overlay shows CPU state, CPS1 video registers and current FPS.
