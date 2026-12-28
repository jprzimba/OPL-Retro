# AGENTS.md

# OPL Multi-Emulator Development Guidelines

## 1. Project Mission

This project extends Open PS2 Loader (OPL) with support for multiple retro gaming emulators, initially starting with Sega Mega Drive / Genesis.

Future integrations may include additional retro gaming systems.

The primary objective is to deliver a highly optimized, stable, accurate and reliable emulation experience on real PlayStation 2 hardware.

Every code modification must prioritize:

1. Maximum performance on real PS2 hardware.
2. High-quality and accurate audio reproduction.
3. Full compatibility with supported games.
4. Low memory consumption.
5. Stable frame rates and consistent frame pacing.
6. Clean, maintainable and modular architecture.
7. Preservation of previously working functionality.

**Performance improvements must never come at the expense of game compatibility or audio accuracy.**

---

## 2. Mandatory Development Principles

Before modifying any code:

- Understand the existing implementation.
- Identify dependencies and affected components.
- Inspect the current architecture.
- Understand how the emulator interacts with OPL.
- Identify potential compatibility risks.
- Check whether the affected code is shared with other emulators or OPL itself.

Never modify code without understanding its purpose.

Never assume that a shorter implementation is automatically faster.

Never replace a working implementation with an unverified alternative.

Avoid unnecessary rewrites, architectural changes and unrelated refactoring.

Prefer small, isolated and measurable improvements.

---

## 3. PlayStation 2 Hardware Optimization

All optimizations must consider the actual limitations of the PlayStation 2.

Target hardware:

- Emotion Engine (EE): 128-bit MIPS III-based CPU.
- Vector Units: VU0 and VU1.
- Graphics Synthesizer (GS): 4 MB embedded video memory.
- Main RAM: 32 MB RDRAM.
- IOP: MIPS-based I/O processor.
- Sound Processing Unit 2 (SPU2): hardware audio processing.
- DMA controllers.
- Hardware timers and interrupts.

### Performance requirements

- Optimize CPU-intensive emulation routines.
- Minimize unnecessary memory allocations.
- Avoid excessive memory copying.
- Reduce expensive function calls in critical loops.
- Optimize cache usage and memory alignment.
- Avoid unnecessary synchronization.
- Minimize DMA overhead.
- Avoid excessive interrupt handling.
- Use efficient integer operations whenever appropriate.
- Avoid floating-point calculations in performance-critical paths when an accurate alternative exists.
- Optimize memory access patterns.
- Avoid unnecessary rendering operations.
- Avoid excessive texture transfers.
- Reuse buffers whenever possible.

### Critical rule

Never introduce optimizations that depend on assumptions about hardware behavior without validating them on actual PS2 hardware.

PCSX2 results are useful but do not replace physical hardware testing.

---

## 4. Frame Rate and Frame Pacing

The primary target is:

- 60 FPS for NTSC games.
- 50 FPS for PAL games.

The emulator must preserve the original game's timing.

Requirements:

- Avoid frame drops.
- Avoid inconsistent frame pacing.
- Avoid unnecessary frame synchronization.
- Avoid CPU bottlenecks.
- Avoid rendering operations that block emulation.
- Avoid audio processing that reduces rendering performance.

Do not force 60 FPS on games originally designed for 50 FPS.

Do not accelerate or slow down gameplay to achieve a target frame rate.

Performance must be measured during:

- Idle gameplay.
- Normal movement.
- Scenes with multiple sprites.
- Scenes with visual effects.
- Scenes with significant audio activity.
- Transitions and boss battles.

An optimization is not successful if it improves average FPS but introduces significant frame-time spikes.

---

## 5. Audio Quality and Accuracy

Audio quality is a critical project requirement.

Never sacrifice audio accuracy to improve performance.

Preserve:

- Original sound effects.
- Background music.
- Correct playback speed.
- Original pitch.
- Correct stereo positioning.
- Audio synchronization.
- Channel balance.
- Sound effect timing.
- Music transitions.
- Accurate audio mixing.

### Audio optimization

- Minimize audio buffer latency without introducing instability.
- Avoid unnecessary sample conversions.
- Optimize mixing routines.
- Avoid unnecessary buffer copies.
- Reuse audio buffers.
- Minimize synchronization overhead.
- Prevent buffer underruns and overruns.
- Avoid audio thread starvation.
- Ensure consistent sample production.
- Prevent audio distortion and clipping.
- Avoid audible clicks, pops and interruptions.

### Audio compatibility

Never change the original sound generation logic without testing its impact on existing games.

Any modification to audio timing, mixing, resampling or buffering must be validated.

An emulator that runs faster but produces distorted, delayed or incorrect audio is considered a regression.

---

## 6. Game Compatibility Preservation

This is one of the most important project rules.

**Previously tested and working games must remain working after every modification.**

Maintain a compatibility regression database.

For each tested game, record:

- Game title.
- ROM filename.
- Region.
- ROM checksum when available.
- Video behavior.
- Audio behavior.
- Input behavior.
- Save functionality, when supported.
- Known limitations.
- Compatibility status.

### Compatibility rules

- Never remove existing game-specific workarounds without proving they are unnecessary.
- Never change CPU timing without compatibility testing.
- Never change memory mapping without validation.
- Never change interrupt behavior without validation.
- Never alter audio timing without testing.
- Never change sprite priorities or rendering behavior without visual comparisons.
- Never introduce game-specific regressions.
- Never assume that fixing one game cannot break another.

When a regression is discovered:

1. Identify the exact modification responsible.
2. Reproduce the problem.
3. Compare the previous and modified implementations.
4. Fix the regression.
5. Retest the affected game.
6. Retest other games that use the same functionality.

If compatibility cannot be guaranteed, preserve the previous implementation or introduce an optional compatibility path.

---

## 7. Emulator Architecture and Mandatory Core Directory

The project must support multiple emulators without creating unnecessary dependencies between them.

**Every emulator must be implemented inside its own dedicated subdirectory under the project's `core/` directory.**

This directory structure is mandatory for all current and future emulator integrations:

```text
core/
├── megadrive/
├── <future-emulator>/
└── <another-emulator>/
```

Examples:

- Sega Mega Drive / Genesis: `core/megadrive/`
- Any future emulator: `core/<system-name>/`

The existing Mega Drive emulator is already located at `core/megadrive/`. Use it as the reference for the project structure, while preserving each emulator's own requirements and architecture.

### Mandatory directory rules

- Never create a new emulator implementation outside `core/`.
- Never place emulator-specific source files directly in the OPL root or in another emulator's directory.
- Keep each emulator's CPU, video, audio, memory, input, configuration, and system-specific code inside its own `core/<system-name>/` directory whenever applicable.
- Do not mix code from different emulators in the same core directory.
- Do not rename or move an existing core directory without a clear technical reason and an explicit migration of all affected build files, include paths, and references.
- Update the relevant build configuration and integration points whenever a new core is added.
- Keep shared OPL integration and genuinely reusable cross-emulator utilities outside individual emulator cores, in the project's appropriate shared locations.
- Do not duplicate shared functionality inside every core when a stable shared implementation is appropriate.
- A new emulator must remain isolated and must not introduce dependencies that can break `core/megadrive/` or other existing cores.

Recommended architecture:

- Shared OPL integration layer.
- Emulator-specific CPU implementation.
- Emulator-specific video subsystem.
- Emulator-specific audio subsystem.
- Emulator-specific memory management.
- Emulator-specific input handling.
- Emulator-specific configuration.
- Shared utilities only when genuinely appropriate.

Do not introduce Mega Drive-specific assumptions into shared OPL code.

Do not allow optimizations for one emulator to break another emulator.

Keep emulator-specific code isolated whenever possible.

Shared functionality must have clearly defined interfaces and ownership.

---

## 8. Memory Management

The PlayStation 2 has only 32 MB of main RAM.

Memory usage must be carefully controlled.

Requirements:

- Avoid unnecessary dynamic allocations.
- Prefer static or preallocated buffers where appropriate.
- Reuse memory whenever possible.
- Avoid memory fragmentation.
- Prevent memory leaks.
- Avoid large temporary buffers.
- Monitor stack usage.
- Check allocation failures.
- Release resources correctly.
- Avoid duplicating ROM data unnecessarily.

Any new memory allocation must have a clear justification.

Never increase memory consumption significantly without measuring the impact.

---

## 9. Code Quality and Safety

All code must follow these principles:

- Always follow the repository's `.clang-format` style and format all C/C++ source and header files (`.c`, `.cpp`, `.h`, `.hpp`) with `clang-format` before committing.
- Keep implementations simple and efficient.
- Avoid duplicated functionality.
- Avoid unnecessary abstractions.
- Use descriptive names.
- Document complex hardware-specific optimizations.
- Handle errors correctly.
- Avoid undefined behavior.
- Avoid unsafe pointer operations.
- Validate buffer boundaries.
- Prevent integer overflow.
- Preserve existing coding conventions.
- Avoid introducing unnecessary dependencies.

Do not disable warnings simply to make compilation succeed.

Do not hide errors.

Do not introduce placeholder implementations into production code.

---

## 10. Benchmarking and Performance Validation

Every significant performance modification must be measurable in host.

Record:

- Average FPS.
- Minimum FPS.
- Frame-time consistency.
- CPU usage when measurable.
- Memory consumption.
- Audio stability.
- Audio latency.
- Loading time.

Compare results before and after modifications.

Use identical game scenes and conditions whenever possible.

### Performance acceptance criteria

An optimization should:

- Improve measurable performance, or
- Reduce memory consumption, or
- Improve audio stability, or
- Improve frame pacing, or
- Improve code reliability without reducing existing performance.

Never claim an optimization is successful without evidence.

---

## 11. Testing Requirements

Every modification must be tested according to its impact.

### Minimum regression tests

- Previously working games.
- Games with intensive sprite rendering.
- Games with intensive sound effects.
- Games with continuous background music.
- Games with different screen modes.
- Games with different regional timing.
- Games with unusual hardware behavior.

### Hardware testing

Prioritize real PlayStation 2 hardware.

Never use PCSX2 for testing, tests need to done in host:

Physical PS2 testing remains mandatory for hardware-specific changes whenever possible.

---

## 12. Forbidden Development Practices

Never:

- Sacrifice compatibility for performance.
- Sacrifice audio quality for FPS.
- Remove working functionality without justification.
- Rewrite stable subsystems unnecessarily.
- Introduce unverified optimizations.
- Assume emulator compatibility based only on PCSX2.
- Ignore memory limitations.
- Ignore audio synchronization.
- Modify unrelated OPL functionality.
- Delete existing compatibility workarounds without testing.
- Report untested features as completed.
- Claim performance improvements without benchmarks.
- Introduce regressions knowingly.

---


## 13. Final Priority Hierarchy

When making technical decisions, always follow this priority order:

1. **Game compatibility and correctness.**
2. **Audio accuracy and quality.**
3. **Stable frame rate and frame pacing.**
4. **CPU performance.**
5. **Memory efficiency.**
6. **Rendering efficiency.**
7. **Code maintainability.**

Performance is important, but compatibility and correctness must never be sacrificed.

---

## 14. Golden Rule

Every modification must leave the project in an equal or better state.

The objective is not simply to make emulators run on PlayStation 2.

The objective is to make them run as efficiently as possible while preserving the original gaming experience.

**Optimize aggressively, validate carefully, preserve compatibility, and never sacrifice audio quality.**