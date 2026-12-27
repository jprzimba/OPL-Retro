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
| A | Quadrado |
| B | X (Cruz) |
| C | Círculo |
| X | Triângulo |
| Y | L1 |
| Z | R1 |
| Start | Start |
| Select | Toggle diagnostics overlay |
| Sair do jogo | Start + Select |

Os botões L2 e R2 não são usados. O emulador também responde ao protocolo de leitura de 6 botões (X/Y/Z) usado por jogos compatíveis.

## Áudio

O áudio é gerado pelo próprio emulador (Z80, YM2612 com FM/DAC e SN76489 PSG) e enviado em PCM estéreo de 48 kHz para o `audsrv` do PS2.
