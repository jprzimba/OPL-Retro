# Repository Agent Instructions

## Pull Requests

- Always write pull request titles and descriptions in English.
- Do not use Portuguese or any other language for PR metadata, even if the conversation or commit context is in another language.
- Every PR must also bump/update the application version (the `VERSION`, `SUBVERSION`, and `PATCHLEVEL` values in `Makefile`) and add a corresponding entry to `CHANGELOG`.

## Testing

- Do not run tests or benchmarks in PCSX2. Use host benchmarks and host regression tests only.
- Final FPS and runtime validation on real PS2 hardware is done by the user.
