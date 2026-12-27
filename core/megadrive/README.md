# Core Mega Drive

Emulador de Mega Drive/Genesis **integrado ao próprio OPL** (sem ELF externo).

O código-fonte fica em:

- `core/megadrive/m68k.c` — núcleo do CPU Motorola 68000
- `core/megadrive/md.c` — barramento, memória, VDP, DMA, controles e renderização
- `core/megadrive/md.h` — estado da máquina
- `core/megadrive/md_ps2.c` — integração PS2 (carrega ROM, usa OPL pad/renderman)
- `core/megadrive/megadrive.h` — API usada pela aba RETRO

## Uso

1. Copie as ROMs de Mega Drive (`.bin`, `.md` ou `.smd`) para `RETRO/megadrive`.
2. Copie as capas para `ART/megadrive/<nome-da-rom>.png`.
3. Na aba **RETRO** do OPL, selecione a ROM e pressione X/Cruz.

## Controles

| Mega Drive | Controle PS2 |
| --- | --- |
| Direcional | Direcional |
| A | Quadrado / L2 |
| B | X / L1 |
| C | Círculo / R1 |
| Start | Start |
| Select | Toggle diagnostics overlay |
| Sair do jogo | Start + Select |
