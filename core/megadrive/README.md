# Core Mega Drive

Coloque o ELF do emulador de Mega Drive nesta pasta, na raiz do dispositivo
(por exemplo: `mass0:/core/megadrive/`).

O OPL procura automaticamente um arquivo `.elf` na pasta `core/megadrive`.
Nomes preferidos:

1. `emulator.elf`
2. `megadrive.elf`
3. `boot.elf`
4. `pgen.elf`
5. `picodrive.elf`
6. `genesis.elf`
7. `retroarch.elf`
8. Qualquer outro `*.elf` presente na pasta

Por padrão, ao selecionar uma ROM na aba RETRO, o OPL executa o emulador e
passa o caminho completo da ROM como primeiro argumento (`argv[1]`).

Exemplo:

```text
mass0:/RETRO/megadrive/Sonic.md
mass0:/core/megadrive/emulator.elf -> argv[1] = mass0:/RETRO/megadrive/Sonic.md
```

## Configuração opcional

Crie `core/megadrive/emulator.cfg` para escolher o ELF ou alterar os argumentos:

```ini
elf=emulator.elf
args="%ROM%"
```

- `elf`: nome do ELF dentro de `core/megadrive` ou caminho completo com `mass0:`.
- `args`: argumentos passados ao emulador. Use `%ROM%` para o caminho da ROM.
- Se `args` não for definido, o padrão é `"%ROM%"`.
