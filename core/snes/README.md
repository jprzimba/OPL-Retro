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
(798/799 at 60.0988 Hz). The 3:2 48 kHz output is at unity gain and matches
the S-DSP full-scale level. On the PS2 the frontend is only a playback stage
(`audsrv` is configured for 48 kHz stereo S16): the frame's pairs are queued
into `audsrv` untouched, the same fixed-per-frame scheme as the Mega Drive
core, so pitch always matches the core output. Scaling the pair count from
the measured frame period (varispeed) is deliberately not done: audsrv's
IOP ring is ~53 ms and `audsrv_wait_audio()` sleeps the EE thread until the
data drains, so more audio per slower frame throttles the emulator further
(positive feedback that locks the game far below its natural speed). When a
heavy game runs below 60 FPS the fixed-rate output leaves small underrun
gaps instead of pitch-shifting, as on the Mega Drive core. The core output
(and the host WAV) is unchanged by the playback stage.

## ROM loading

`snes_load_rom()` strips an optional 512-byte copier header
(`size % 0x8000 == 512`), scores LoROM vs HiROM headers (map mode, checksum
complement, reset vector, printable title), reads the SRAM size byte and
then resets the machine. The ROM buffer stays owned by the caller.


## Performance notes (PS2)

The EE runs at 295 MHz with a 16 KB instruction cache and an 8 KB data
cache, so both instruction count and code/data footprint matter:

* **PPU scratchpad**: the hot per-line tables (token rows, window masks,
  CGRAM shadow, subscreen blend table, bit-spread tables) live in the 16 KB
  EE scratchpad at `0x70000000`, outside the data cache, and are built once
  by `ppu_reset()`; their write sites keep CGRAM/window state in sync, so
  there is no per-frame scratchpad rebuild.
* **PPU background renderer**: `ppu_render_bg_ee` in `snes_mmi.S` renders a
  full scanline for 2/4/8 bpp, tile_size 0, no mosaic/hires/offset-per-tile
  in hand-written R5900 assembly. It fetches map entries and bitplanes,
  expands them through the two 256-entry bit-spread tables in the
  scratchpad, converts the eight packed indices to 16-bit tokens with MMI
  (`PEXTLB` / `PCGTH` / `PCPYLD` / `PCPYH` / `POR` / `PAND`) and stores
  them with unaligned `SDL`/`SDR` pairs. Rows are pre-cleared with aligned
  `SQ` stores so transparent tile rows only skip to the next chunk. The EE
  build uses a compact fast wrapper and moves the generic/hires/mosaic path
  to a separate cold function.
* **PPU line batching**: visible lines only mark pending lines when the
  frame starts; while no PPU register/VRAM/OAM/CGRAM write happens, all
  224 lines are rendered together at the start of VBlank from one shared
  register snapshot. A mid-frame write flushes the pending lines with the
  old state before the write and falls back to immediate rendering for the
  rest of that frame (exact old behaviour). This keeps the CPU/SPC/DSP and
  PPU hot code/data sets from evicting each other on every scanline without
  copying a snapshot per line.
* **PPU compositor**: the common 3-main/1-sub, brightness 15, backdrop
  add-math case (with a uniform-enabled colour-math window, including the
  gameplay window configuration used by Super Mario World) runs in
  `ppu_composite_fast_ee` (R5900 assembly): 128-bit loads of the layer
  tokens, biased `PMAXH` max of the three main layers, transparent-lane
  subscreen selection, parallel 8-pixel gather, and direct GPR lane
  extraction (no scratch store-load stall) plus one gather from the
  combined 512-entry table (CGRAM shadow followed by the subscreen additive
  blend table, rebuilt with MMI `PADDH`/`PSUBH` only when CGRAM changed).
  `PSLLH` shifts all eight token lanes at once before the gather so no
  per-lane shift is needed.
  Other modes use the C compositor with the same token rows.
* **DMA**: GP-DMA writes to PPU/APU B-bus registers bypass snes_bus_write classification and A-bus reads use a direct WRAM/ROM fast path.
* **PPU OBJ**: OAM is evaluated once per frame per scanline list and cached
  per sprite; each scanline clears its token row with 32 `SQ` zero stores
  and skips fully transparent tile rows (zero tiles are ~50-70% of SMW BG chunks); tab/tbase work is deferred until a row is known non-empty.
* **APU**: `apu_sync()` runs once per frame plus before every CPU access
  to `$2140-$2143`. Master time is converted once per sync into a 32-bit
  SPC cycle budget, so the per-access tick is a simple decrement; timers are
  advanced lazily from `spc_total` only on timer register accesses; the DSP
  receives `spc_total - dsp_done_total` cycles per sync. `spc700.c` is built
  at `-O2` for the hot SPC700 interpreter (~11.4 KB) while the full cold
  256-opcode switch is forced to `-Os` (~9 KB), keeping the hot path smaller
  and faster than the all-`-Os` build.
* **S-DSP**: per-voice volume, pitch, ADSR/GAIN derived rates and direct
  gain levels are cached when DSP registers are written; sustain level/rate
  come from ADSR2 and the BRR filter selector is the 2-bit field at bits
  2-3 of the block header (0 = none, 4/8/12); the playback cursor is kept
  as `interp_pos + 0x1000`, decodes at `0x5000` and clamps at `0x8fff` to
  match the reference 4-sample window. BRR block end flags and Gaussian
  pool indices are cached; silent released voices set a per-voice mask and
  are skipped before touching the pool; the hot register flags are hoisted
  out of the voice loop. DSP sample batches are deferred across the frequent
  CPU APU-port `apu_sync()` calls and flushed only before a DSP register
  read/write or at end of frame, so port polling does not switch into the
  DSP for a couple of samples at a time. Master-time to SPC-cycle conversion
  uses an exact 32-bit chunked remainder (no 64-bit software divide per port
  sync).
* **CPU**: a 256-entry per-bank ROM/WRAM mapping (1 KB total) plus inline
  WRAM-mirror/7E/7F checks keeps CPU data access inside the EE's 8 KB data
  cache; program fetch uses a cached PBR bank pointer/mask. The interpreter
  keeps the hottest addressing/ALU/branch opcodes in a compact inline fast
  path (~8 KB) and moves the rest of the 256-opcode decoder into a separate
  cold function, with the same timing modifiers. The FastROM cycle
  multiplier for the current PBR is cached and only refreshed on
  PBR/MEMSEL changes, NZ/CMP flag updates are branchless, and the idle-loop
  detector first checks the target opcode through the cached bank pointer
  so taken branches do not call into the out-of-line peek helper unless the
  target begins with one of the three single-read opcodes. Host validation
  confirms bit-identical frames and audio against the corrected reference.
* **Build**: `snes.c` and `snes_ppu.c` use `-O2`; `cpu65816.c` uses `-Os`
  with a compact hot path (~8 KB); `spc700.c` uses `-O2` for the hot
  interpreter (~11.4 KB) with the cold 256-opcode switch forced to `-Os`
  (~9 KB); `s_dsp.c` and `snes_ps2.c` use `-O3`; `snes_mmi.S` supplies the
  R5900 MMI and full-line kernels.

Host validation (`pc/snestest`, Super Mario World frames 600/1200): output
is pixel-identical to the reference frames and the 48 kHz WAV is
bit-identical across the optimization rounds.  The diagnostics overlay (R2)
shows per-frame timings measured with the EE COP0 cycle counter:
`ms EMU (core) / SND (resample) / AUD (audsrv) / DRAW (renderman)`,
`PPU (total/bg/cmp/obj)`, `CPU / APU (dsp/spc)` split lines and per-frame
CPU instruction / idle-loop-skip counts (`INS` / `SKIP`).  Timings are
nested: `EMU` wraps the frame, `PPU` includes `bg/cmp/obj`, and `CPU`
includes APU port syncs recorded in `APU` as well.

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
* `-wr addr:len@frame` - log every write into a range (trace build only)
* `-i frame:mask:duration` - hold pad buttons `mask` (hex) for N frames
  (e.g. `-i 900:1000:5` presses START; used to validate title -> file
  select -> gameplay transitions).

`cpu65816.c` and `snes.c` contain the hooks for these, guarded by
`SNES_CPU_TRACE` / `SNES_BUS_TRACE`; normal builds (and the PS2 Makefile)
do not define them, so the production code is unaffected.

See `COMPATIBILITY.md` for the regression record.
