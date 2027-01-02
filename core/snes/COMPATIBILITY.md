# SNES core - compatibility regression record

Every game that has been run must stay working after each modification.
Record: title, ROM, region, checksum, video/audio/input/save behaviour,
known limitations and status.

## Super Mario World (U)

| Field | Value |
| --- | --- |
| Title | Super Mario World (U) |
| ROM file | `games/Super Mario World (U) [!].zip` (inner file `smw.smc`, 512-byte copier header) |
| Region | NTSC-U (LoROM, map mode `$20`, SRAM `$0800` = 2 KB, reset vector `$8000`) |
| ROM size | 524288 bytes after the header strip |
| CRC32 | `B19ED489` (SHA-1 `6b47bb75d16514b6a476aa0c73a683a2a4c18765`) |
| Header checksum | `$A0DA` / complement `$5F25` |
| Test host | `pc/snestest` harness (MSVC build), 1500 frames = 25 s |

### Observed behaviour

| Frame | Result |
| --- | --- |
| 0 - 60 | Black screen (boot, APU handshake, forced blank) |
| ~120 - 180 | "-Nintendo- Presents" text renders correctly |
| ~210 - 240 | Fade out driven by the NMI handler (`$2100` brightness ramp) |
| ~260 | APU driver re-sync, HDMA channel 7 enabled, level data loaded |
| 600 | Title screen: logo, bushes, Mario sprite, wooden frame, copyright line |
| 900 - 1500 | Attract/demo mode running (sprite movement, score pop-ups) |

* Video: mode 1 background + OBJ + windows + colour math + HDMA all active;
  256x224 image, correct palette, no visible glitches.
* Audio: `snes_sound_generate()` returns 798/799 pairs per frame
  (1198033 pairs over 1500 frames = 798.7 average), WAV has no gaps.
* Input: auto-joypad latches `$4219 = $0F` (ID nibble) with no buttons held.
* Save: SRAM is emulated in memory only (not persisted) - known limitation.
* NMI/IRQ/HDMA: `nmitimen` reaches `$A1`, `hdmaen` reaches `$80`.

### Fixes found with this record

1. **SPC700 relative branches were off by one** (`spc_branch()` consumed the
   offset byte after using it), which broke the IPL boot handshake and left
   the game waiting at `$8082`.
2. **`snes_sound_generate()` returned `max_pairs` instead of the produced
   count**, padding every frame with stale buffer contents.
3. **WRAM bank `7F` aliased bank `7E`** in `snes_bus_read/write` (the bank
   offset was missing), so `7E:xxxx` and `7F:xxxx` collided and corrupted the
   game's code table - the crash showed up as a `BRK` through the `$FFFF`
   vector.
4. **`HVBJOY.$4212` bit 6 was stuck high at dot 0** (dot 0 was treated as
   H-Blank), so `LDY #$20 / BIT $4212 / BVS` wait loops never exited.
   Starting a game in Super Mario World hung on a black screen; only the
   active segment boundaries at dot 0 and dot 274 were sampled, and both
   read as H-Blank. Removing the dot-0 condition lets the count clear at
   the start of the active display.
5. **Audio compared against Snes9x 1.63** exposed several core sound bugs
   that host bit-identical WAV checks had preserved: the BRR filter decoded
   with a 2-bit shifted selector, ADSR2 sustain level/rate were taken from
   ADSR1, the voice interpolation cursor was biased/decoded at the wrong
   threshold, and the 3:2 output resampler consumed three outputs per input
   pair (dropping half the DSP ring). Fixing these, plus removing the PS2 3x
   playback gain (which clipped the now-correct level), restored the missing
   sustain and high-frequency content and roughly matched Snes9x loudness
   and spectral balance.
6. **PS2 playback varispeed tracker throttled the emulator (v14)**: the
   playback stage scaled the frame's pair count by the measured frame
   period, but `audsrv_wait_audio()` sleeps the EE thread until the IOP
   drains the queued bytes, so a filled audsrv ring made slower frames
   produce more audio, which blocked longer and locked the emulator far
   below its natural speed with pitch-shifted audio. Replaced with the
   Mega Drive scheme: queue the core's exact 798/799 pairs per frame with
   no stretching, so pitch always matches the core output and the blocking
   stays bounded by audsrv's ~53 ms ring. Core output and host WAV are
   unchanged; hardware re-test pending (expect: full-speed games back at
   60 FPS, correct pitch, small underrun gaps only in games that genuinely
   run below 60 FPS).
