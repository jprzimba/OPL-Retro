# MAME Audio Performance Analysis

## Scope and evidence

This report covers the CPS1/QSound core currently integrated in OPL. The source
was inspected on 2026-12-29. No PS2 runtime, ROM set, or profiler capture was
available in the host workspace, so this report does not claim a measured FPS
or cycle improvement. Values marked *derived* come from the implementation;
the profiler overlay is the required source of hardware measurements.

## Executive summary

Audio is executed synchronously by the main emulation loop. QSound generation
and resampling are therefore on the frame-critical path, and the call to
`audsrv_wait_audio()` can additionally block that same path while the IOP/SPU2
consumer catches up. The implementation does not create an audio thread or
perform an explicit EE-side SPU2 DMA; `audsrv` owns that transport.

The source already avoids several common costs: QSound samples are generated
once per video frame in a batch, audio is accumulated in a static ring, output
is produced in a two-frame batch, and the sample count uses an exact fractional
accumulator. The remaining high-confidence performance risk is synchronous
audio submission/back-pressure, followed by the QSound DSP and Z80 work itself.
The actual balance must be captured on physical PS2 hardware with the R2
diagnostics overlay enabled.

## Audio pipeline

1. `cps1_run_frame()` advances the 68000 and Z80. QSound register writes are
   recorded as timestamped events and pending DSP samples are flushed at the
   end of the frame (`core/mame/cps1_qsound.c:2136`).
2. `qsound_flush_pending()` runs the HLE DL-1425 path for every pending native
   QSound sample. The DSP includes voice mixing, ADPCM, echo, FIR filtering and
   delay lines (`core/mame/qsound.c`).
3. `cps1_qsound_fill_audio()` linearly interpolates the native approximately
   24.038 kHz stream to 48 kHz stereo using integer fixed-point arithmetic.
4. `mame_ps2.c` requests 804 or 805 stereo frames per video frame (derived from
   `48000 * 262 * 768 / 12000000 = 804.864`). Two frames are submitted as one
   transfer, then `audsrv_wait_audio(bytes)` is called before
   `audsrv_play_audio()`.

There are no mutexes, extra audio threads, floating-point mixing operations or
per-sample heap allocations in this path. The static audio buffer is 2048
stereo frames (8192 bytes), aligned to 64 bytes.

## Bottlenecks and responsible functions

### Critical: synchronous submission/back-pressure

`audsrv_wait_audio()` in `core/mame/mame_ps2.c` runs on the emulation thread.
Its time is explicitly accumulated as `prof_acc_wait`. Any IOP/SPU2 queue
pressure directly becomes a frame-time spike or FPS loss. This is the first
thing to compare between audio-disabled and audio-enabled runs.

### High: QSound DSP cost

`qsound_flush_pending()` calls `qsound_update_sample()` for every native sample.
The normal QSound path processes 16 PCM voices, three ADPCM voices, echo,
stereo mixing, delay lines and either two 95-tap FIR filters or the mode-2
filter set. The 95-tap pair is already processed together in
`qsound_fir95_pair()`.

### High: Z80 emulation and sound-driver scheduling

`cps1_qsound_run_cycles()` executes the sound CPU for each frame. The core has
several validated loop shortcuts, but this work is enabled by the sound path
and must be separated from DSP time using the existing `z80` and `dsp` overlay
fields.

### Medium: linear resampling

`cps1_qsound_fill_audio()` performs two fixed-point interpolations and a ring
operation per 48 kHz output frame. It is substantially cheaper than a general
purpose resampler, but is still on the main loop and should be measured before
changing it.

## Synchronization, buffering and SPU2

The QSound ring is a producer/consumer buffer inside the EE process and has
2048 mono samples per channel. It is not thread-safe because the current design
has one producer/consumer execution context. The PS2 integration uses `audsrv`
for the IOP/SPU2 side; no direct SPU2 DMA setup is present in the MAME core.
Consequently, DMA sizes and IOP service time are implementation details of the
installed `audsrv` version, not values that can be inferred from this source.
They must be captured with PS2-side instrumentation or audsrv documentation.

The two-frame batch reduces call frequency and keeps nominal latency below two
video frames. It does not make the wait asynchronous: the producer can still
stall when the audsrv queue is full.

## Existing profiling and required measurements

Toggle R2 in-game. The overlay reports averaged milliseconds for 68000, Z80,
QSound DSP, rendering, audio generation, audio wait, and total frame time.
Profiling is enabled only while the overlay is visible, and the accumulators
use `GetTimerSystemTime()` over a one-second window.

Record, for the same game and scene:

- audio disabled: FPS, total frame time and video time;
- audio enabled: the same values plus Z80, DSP, audio and wait time;
- minimum/maximum frame time over a repeatable 30-second scene;
- audible underruns, crackle, pitch/stereo errors and input behavior;
- PS2 model, video standard, ROM set and checksum.

The key diagnosis is `audio wait` versus `audio generation`: a large wait value
indicates audsrv/SPU2 back-pressure; a large generation value indicates QSound
or resampling CPU cost. A large Z80 value indicates sound-driver emulation,
not SPU2 transport.

## Implemented optimizations found in the current tree

- deferred/batched QSound DSP generation with a timestamped write log;
- fixed-size static audio ring and aligned output buffer;
- integer fixed-point interpolation to 48 kHz;
- two-frame audsrv submission batching;
- exact fractional audio-rate accumulation to avoid drift;
- hot-path FIR pair processing and several validated Z80 loop shortcuts;
- optional low-overhead per-subsystem profiling.

This change also corrects the profiler accounting in `mame_ps2.c`: transport
wait time is now reported only in `audio wait`, while `audio` includes audio
generation and the actual `audsrv_play_audio()` call. This changes diagnostics,
not the audio data path.

The PS2 integration also no longer silently discards a pending audio batch if
the fixed buffer limit is reached, and submits the final partial batch during
normal exit. These are correctness fixes; they do not claim an FPS gain.

With the PS2SDK at `C:\ps2dev`, `audsrv_available()` was confirmed in the EE
header. The normal two-frame submission path now checks available ring space
and calls `audsrv_play_audio()` without blocking when enough space exists. If
the IOP ring is full, the local batch is retained; the existing bounded
overflow guard uses `audsrv_wait_audio()` only as a fallback before reusing the
local buffer. This reduces normal producer stalls without dropping audio, but
must still be measured on physical hardware.

These changes are source-confirmed, but their FPS benefit is not claimed here
without a PS2 capture and before/after comparison.

## Prioritized optimization checklist

- [ ] **Critical:** capture `audio wait` on real PS2 and determine whether
  `audsrv_wait_audio()` is the dominant cost.
- [ ] **Critical:** capture audio-enabled versus disabled frame-time variance;
  check for queue underrun/overrun symptoms.
- [ ] **High:** if wait dominates, replace blocking submission with a bounded
  non-blocking/circular producer queue supported by the target audsrv API;
  preserve audio timing and cap latency.
- [ ] **High:** if DSP dominates, profile voice/FIR/echo portions separately
  before considering fixed-point or cache-layout changes.
- [ ] **High:** if Z80 dominates, validate existing loop shortcuts per ROM set
  and retain a compatibility fallback.
- [ ] **Medium:** measure whether the linear resampler is material before
  changing its interpolation quality.
- [ ] **Medium:** instrument audsrv transfer size, queue depth and IOP service
  time if the target SDK exposes those counters.
- [ ] **Low:** investigate cache alignment/layout only after timing evidence.
- [ ] **Hardware-specific:** validate all transport changes on physical PS2;
  PCSX2 is not a substitute for this validation.

## Compatibility and remaining limitations

No ROM, framebuffer, audio capture, host benchmark, or physical-PS2 result was
available for this investigation. Therefore compatibility, audio quality,
before/after FPS, DMA overhead and 60 FPS achievement remain unverified.
The next change should be driven by the overlay measurements, with regression
testing across the supported CPS1 sets and real-PS2 validation before claiming
an optimization is successful.
