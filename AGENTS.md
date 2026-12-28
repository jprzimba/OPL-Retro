# Repository Agent Instructions

## Pull Requests

- Always write pull request titles and descriptions in English.
- Do not use Portuguese or any other language for PR metadata, even if the conversation or commit context is in another language.
- Every PR must add a corresponding entry to `CHANGELOG`.

## Testing

- Do not run tests or benchmarks in PCSX2. Use host benchmarks and host regression tests only.
- Every change must be validated with the host regression tests before being committed or pushed, preserving bit-identical audio and framebuffer output against the baseline.
- Do not regress compatibility or performance of already-optimized titles (Sonic the Hedgehog, Sonic 2, Sonic & Knuckles, Shinobi III, Contra Hard Corps, Gunstar Heroes, 3 Ninjas Kick Back, Mortal Kombat 1/2/3), including deep-run checks. Re-run host benchmarks for affected titles when changing shared emulation or rendering paths.
- Final FPS and runtime validation on real PS2 hardware is done by the user.
