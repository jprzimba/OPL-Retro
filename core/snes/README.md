# SNES / Super Famicom core

Super Nintendo emulator core for OPL Retro, modelled on `core/megadrive/`.
It targets real PlayStation 2 hardware: the Emotion Engine runs a full
65816 + PPU + SPC700 + S-DSP emulation at 60.0988 Hz (NTSC) while audio is
resampled to 48 kHz for `audsrv`.

## Files

| File | Owner | Contents |
| --- | --- | --- |
| `snes.h` | OPL | Public API: `snes_run()`, `snes_get_error()` |
| `snes_machine.h` | contract | Shared state (`g_snes`) and subsystem interfaces |
| `snes.c` | machine | Bus/memory map, DMA/HDMA, frame timing, joypad, ROM loader, audio output |
| `cpu65816.c` | CPU | Full 65816 interpreter (emulation + native mode, decimal mode, interrupts) |
| `snes_ppu.c` | video | PPU registers, VRAM/OAM/CGRAM, BG modes 0-7, OBJ, windows, colour math |
| `spc700.c` | audio | SPC700 CPU, APU ports/timers, IPL ROM, master-clock -> SPC-cycle sync |
| `s_dsp.c` | audio | S-DSP voices, BRR, ADSR/GADSR, Gaussian interpolation, echo, noise, mixing |
| `snes_ps2.c` | OPL | Pad, renderman texture, audsrv, archive loading, diagnostics overlay |
| `snes_font5x7.h` | overlay | 5x7 bitmap font used by the diagnostics overlay |

## Memory map

* **WRAM**: `7E-7F:0000-FFFF` plus the `00-3F/80-BF:0000-1FFF` mirror.
* **B-Bus**: `00-3F/80-BF:2100-21FF` (PPU, APU ports, WRAM port).
* **Joypad**: `00-3F/80-BF:4016/4017`.
* **CPU I/O**: `00-3F/80-BF:4200-421F`, DMA registers at `4300-437F`.
* **Cartridge**: LoROM (`00-3F/80-BF:8000-FFFF`, `40-7D/C0-FF:0000-FFFF`) or
  HiROM (`00-3F/80-BF:8000-FFFF` upper half, `40-7D/C0-FF:0000-FFFF`),
  selected from the header by `snes_load_rom()`.
* **SRAM**: LoROM `70-7D/F0-FF:0000-7FFF` (+ `00-3F:6000-7FFF`), HiROM
  `20-3F/A0-BF:6000-7FFF`.
* Anything else reads back the last byte on the bus (open bus).

## Timing model

The frame is 262 scanlines x 341 dots x 4 master cycles (21477272 Hz).

* The CPU runs in segments split at dot 0, the H/V timer IRQ dot, the start
  of H-Blank (dot 274) and the end of the line. Each segment grants its
  master cycles as `cpu.budget`; DMA, HDMA and the per-line DRAM refresh
  charge cycles against that budget, and any overflow is carried into the
  following segments so a long transfer stalls the CPU for as long as it
  really does on hardware.
* Visible lines 1..224 are rendered at the start of the line, which is
  exactly the register state left by the previous line (its H-Blank HDMA
  transfers and late CPU writes included).
* NMI is raised at line 225; the H/V timer IRQ fires at the programmed
  dot/line (`$4207/$4208` in dots, `$4209/$420A` in lines).
* HDMA loads its table at line 0 and transfers once per visible line at
  dot 274, using the hardware line-counter/repeat-flag rules.
* Auto-joypad polling starts 33 dots into the first V-Blank line, takes
  4224 master cycles, and latches the pad into `$4218-$421F`.
* The SPC700 is advanced with a master-clock accumulator
  (`apu_sync()`), so audio never drifts from video.

## Audio

The S-DSP pushes 32 kHz stereo pairs into a 4096-pair ring. Each frame
`snes_sound_generate()` drains it and resamples 3:2 to 48 kHz using an
integer accumulator, returning the exact pair count for the frame
(798/799 at 60.0988 Hz). `snes_ps2.c` feeds that count straight to
`audsrv`, which keeps sound locked to the emulated frame clock instead of
wall-clock time.

## ROM loading

`snes_load_rom()` strips an optional 512-byte copier header
(`size % 0x8000 == 512`), scores LoROM vs HiROM headers (map mode, checksum
complement, reset vector, printable title), reads the SRAM size byte and
then resets the machine. The ROM buffer stays owned by the caller.


## Performance notes (PS2)

The EE runs at 295 MHz with a 16 KB instruction cache and an 8 KB data
cache, so both instruction count and code/data footprint matter:

* **PPU scratchpad**: the hot per-line tables (token rows, window masks,
  CGRAM shadow, bit-spread tables, composite output) live in the 16 KB EE
  scratchpad at `0x70000000`, outside the data cache, and are rebuilt or
  refreshed at the start of every frame (`ppu_frame_begin()`). The D-cache
  is then free for VRAM, WRAM and ROM lines.
* **PPU background renderer**: tile spans are emitted in tile-grid order
  into a 272-token staging row (per-layer shift `hofs & 7` is applied by
  the compositor). Bitplanes are combined into one palette-index byte per
  pixel with two 256-entry bit-spread tables, then expanded to eight 16-bit
  tokens by `ppu_emit_tokens8_ee` in `snes_mmi.S` using R5900 MMI
  (`PEXTLB` / `PCGTH` / `PCPYH` / `POR` / `PAND` / `SQ`); host builds use
  the scalar equivalent.
* **PPU compositor**: unrolled layer priority selection, one-subscreen
  fast path, direct CGRAM output table for brightness 15, and short
  circuits for pixels colour math cannot touch.
* **APU**: `apu_sync()` runs once per frame plus before every CPU access
  to `$2140-$2143`, so SPC700/S-DSP code stays out of the per-scanline
  working set while port timing stays exact. SPC cycles are batched into
  one `dsp_run()` per sync; timers use an inline prescaler; DSP rate
  counters avoid per-sample modulo; released silent voices are skipped.
* **CPU**: inline fast bus paths for WRAM/ROM (I/O, SRAM and open bus fall
  back to the full bus), always-inline small helpers, and generic
  fast-forward of idle wait loops (a taken backward branch whose body is
  a single side-effect-free read of WRAM or HVBJOY, e.g. `LDA $10 / BEQ -4`
  or `BIT $4212 / BPL -5`): the rest of the CPU segment is consumed at once
  because the condition cannot change before the next segment boundary.
* **Build**: emulation cores use `-Os` (16 KB I-cache: the 65816 and SPC700
  interpreters must stay small), `s_dsp.c` uses `-O2`, `snes_ps2.c` uses
  `-O3`; `snes_mmi.S` supplies the R5900 MMI kernel.
* **SPC700 timers**: advanced lazily from `spc_total` on timer register
  accesses instead of on every SPC cycle.

Host profiling (`pc/snestest`, frames 600-900 of Super Mario World):
`10.5 M -> ~3.7 M` TSC ticks per frame (~2.8x).  The diagnostics overlay
(R2) now also shows per-frame timings measured with the EE COP0 cycle
counter: `ms EMU (core) / SND (resample) / AUD (audsrv) / DRAW (renderman)`
and `CORE PPU / CPU / APU` for the three core sections (CPU includes APU
port sync time).

## Known limitations (v1)

* NTSC only, 224 visible lines (no overscan/interlace output).
* Hires modes (5/6, SETINI bit 1) are approximated to 256 px.
* No SRAM persistence (saves are not written back to disk yet).
* Per-PC-bank FastROM approximation for wait states.
* Direct APU port access is not serialised beyond `apu_sync()`.
* Multiply/divide (`$4202-$4206`) complete immediately instead of after
  8/16 cycles.
* No light-gun (`$4201` counter latch), no SA-1/S-DD1/DSP-1/SPC7110
  coprocessors.

## Host testing

`pc/snestest/` builds the core with a host compiler and dumps PPM frames
plus a 48 kHz WAV:

```
cd pc/snestest
build.cmd                       # MSVC, or `make` with gcc
build.cmd trace                 # additionally enables the -t / -wr tracing options
bin\snestest.exe rom.smc -n 240 -d 60 -o frame -w out.wav
```

Useful debug switches (see the header of `pc/snestest/main.c`):

* `-v` - machine state after every frame (PC, P, S, PPU registers, ring).
* `-t start:count` - instruction trace from frame `start` (trace build only).
* `-m addr:len@frame` - hex dump of memory after a frame (e.g. `-m 7f8000:96@261`).
* `-wr addr:len@frame` - log every write into a range (trace build only).

`cpu65816.c` and `snes.c` contain the hooks for these, guarded by
`SNES_CPU_TRACE` / `SNES_BUS_TRACE`; normal builds (and the PS2 Makefile)
do not define them, so the production code is unaffected.

See `COMPATIBILITY.md` for the regression record.
