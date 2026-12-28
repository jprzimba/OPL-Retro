# Changelog

> Copyright 2026, Ifcaro, jimmikaelkael & jprzimba
> Licenced under Academic Free License version 3.0  
> Review OpenUsbLd README & LICENSE files for further details.

## Version 1.1.0

Based on Open PS2 Loader 1.2.0 Beta.

### RETRO

- Added a new MAME emulator core with initial CPS1 support, starting with Cadillacs and Dinosaurs (dino).
- Added support for additional CPS1 QSound games: Warriors of Fate (wof/wofr1/wofu/wofa/wofj), The Punisher (punisher/punisheru/punisherh/punisherj), Saturday Night Slam Masters / Muscle Bomber (slammast/slammastu/mbomberj/mbombrd/mbombrdj), and clone parent-archive loading from split MAME sets.
- Added CPS1 QSound audio with a Kabuki-decrypted Z80 sound driver, QSound DL-1425 HLE DSP, exact 8 MHz/250 Hz timing and 48 kHz stereo output.
- Added compact CPS1 Z80 wait/shift-loop fast paths and PS2 diagnostics profiling (M68/Z80/DSP/REN/AUD/WAI/TOT) to measure per-frame audio and CPU costs.
- Added MAME controls for six buttons, Start, coin/Select, and an R2-toggled diagnostics overlay with FPS, CPU and CPS1 video state.
- Fixed CPS1 visible-area cropping and graphics bitplane decoding, and optimized CPS1 tilemap/sprite rendering and 68000 CPU fast paths for PS2 performance.
- Fixed CPS1 sprite ordering and CPS-B foreground tile priority masks so barrels, doors, walls and building fronts correctly occlude characters.
- MAME game list now resolves titles from the bundled MAME XML database and from archive contents, fixing ROM names not appearing for renamed archives.

## Version 1.0.0

Based on Open PS2 Loader 1.2.0 Beta.

### RETRO

- Further improved Mortal Kombat 3 performance with 68000 decompressor, sprite-script and controller fast paths, batching VDP fills and tile writes, compact plane rendering, and Z80 sound-driver wrappers.
- Further improved Mortal Kombat 1, 2 and 3 performance with compact Z80 call/return/stack/ALU fast paths, interrupt-safe branch/call fusions, PS2-tailored Z80 handler splitting to reduce instruction-cache pressure, and a 68000 CLR fast path.
- Improved Mortal Kombat 1 and 3 performance with 68000 fast paths for DBF self-loops and CMP/TST long-address polling loops.
- Sped up the 68000 dispatcher for every game by evaluating loop fast-path gates only for opcode lines that can match.
- Fixed 3 Ninjas Kick Back and Mortal Kombat 1/2 hangs by advancing the Z80 on reset release and adding VDP H/V counter reads.
- Implemented YM2612 timer/status support and fixed Z80 banked work RAM reads, restoring Contra: Hard Corps audio.
- Added 68000 idle/wait-loop fast paths and VDP window panel rendering to improve Gunstar Heroes and Contra: Hard Corps performance.
- Optimized 3 Ninjas Kick Back with deferred inline VDP rendering, cached sprite parsing, and Z80 EXX/wait-loop fast paths.
- Fixed Mortal Kombat 3 PS2 framebuffer corruption by reallocating the texture when switching between 256- and 320-pixel modes.
- Fixed 68000 immediate-to-SR/CCR semantics and supervisor/user stack pointer switching.
- Added Super Street Fighter II mapper support and non-power-of-two ROM mapping, fixing Super Street Fighter II boot and multitasking.
- Fixed Super Street Fighter II audio levels and PS2 performance with segment-based ROM access and Z80 hot-path optimization.
- Restored 60 FPS headroom on PS2 by keeping the Z80/audio hot path within the EE instruction cache.
- Optimized PS2 Mega Drive audio/rendering with compact Z80/YM2612 hot paths, restored Z80 opcode fast paths for Shinobi III 60 FPS headroom and 256-wide framebuffer uploads.
- Set Mega Drive playback to full master volume and added a saturated playback-stage gain so game audio better matches OPL menu and TV loudness.
- Improved Mega Drive audio and performance for Sonic 1, 2 and 3.
- Added HBlank, Z80 interrupt and interlace mode 2 support to the Mega Drive emulator core.
- Fixed Z80 DD/FD prefix register handling (IXH/IXL/IYH/IYL), restoring Sonic 2, Sonic 3 and Sonic & Knuckles music and sound effects.
- Fixed standalone Sonic & Knuckles boot by exposing the empty lock-on slot as open bus.
- Added Mega Drive ROM loading from `.zip`, `.rar` and `.7z` archives.
- Fixed controller port bit 7 and 6-button pad phase 3 data.
- Grouped the RETRO tab by console folder (`RETRO/<console>`), showing console folders first and opening the game list when selected.
- Sped up RETRO game list loading by avoiding per-ROM `stat` calls during directory scanning and only watching scanned console folders for changes.
- Made the Mega Drive diagnostics overlay start hidden and toggle with Select.
- Added the RETRO tab with its own icon and updated tab strip graphics for five tabs.
- Added a built-in Mega Drive/Genesis emulator under `core/megadrive` (no external emulator ELF required).
- Added ROM scanning in `RETRO/megadrive` for `.bin`, `.md`, and `.smd` files.
- Added cover art support at `ART/megadrive/<rom-name>.png`.
- Added Mega Drive controller input and Start + Select to exit back to OPL.
- Initial emulator core includes a 68000 CPU interpreter, VDP rendering, DMA, and controller support (audio not yet implemented).

### GENERAL

- Added `AGENTS.md` with repository and PR language guidelines.
- Updated README workflow badges.
- Added `jprzimba` to CREDITS and documented the per-PR version bump rule in AGENTS.md.
- Updated language strings and project version to 1.0.0.

<details>
<summary><b>Original OPL changelog (Version 0.9.3 and below)</b></summary>

## Version 0.9.3

### CORE

- New RDB-based DECI2 Debugging System.
- Refactored and optimized core modules.
- New CDVDMAN streaming mechanism for better performance.
- Kinder, gentler, and hopefully better IGR mechanism
- Added support for the DTL-T10000, for debugging.
- Updated USB drivers - support drives greater than 1TB but less than 2TB in capacity, plus better reliability.
- Eliminated the need for user-configurable delays in USB support.
- Improved performance and stability of SMB support.
- VMC Fix - Slot2 should no longer clone Slot1 and vice versa
- Removed obsolete Compatibility Modes and needless GSM video modes.
- New PS2RD Cheat Engine port by Doctorxyz.
- Per-Game GSM Support.
- New super-slim EE core, making mode 1 (Alt EE core) obsolete.
- Added Accurate Reads mode, for emulating the reading speed and behaviour of the CD/DVD drive.
- The CallBack Timer (CBT) setting now uses a standardized value and was merged into Accurate Reads mode.
- Added a workaround for some clone network adaptors.
- Mode 7 "IOP threading hack" removed, as the new streaming mechanism has taken care of all related issues.
- New compatibility mode: "high module storage". For games that need OPL to store its modules elsewhere, to avoid a memory conflict.
- Improved reading performance of the cdrom device.
- Improved reliability of some CDVDMAN functions, for more consistent behaviour.
- Improved DVD-DL support.
- Changed "Disable DVD-DL" to "Emulate DVD-DL" to better explain what it does. It's to emulate DVD-DL support, for DVD9 rips (games with their 2 layers compacted into 1).
- Fixed support for SMB usernames and passwords that are longer than 16 characters (limit extended to 31).
- Fixed renaming functionality for USBExtreme games.
- Various fixes for games.

### GUI

- Improved the behaviour of the auto-refresh option.
- GSM moved to Game Options menu since its a Per-Game option now.
- Infamous "Blockhead Grande" theme bug SQUARSHED! (Themes should now get loaded correctly, regardless of display settings).
- New logo design by Berion, new changed icons by El_Patas.
- Better error reporting and help messages in general.
- Network settings are now saved in `opl_network.cfg`.
- Improved stability, design and UI responsiveness.
- Added missing icon hints.
- Fixed the problem with the HDLDump server being difficult to shut down properly.
- Fixed HDD corruption caused by deleting a game from the HDD unit.
- Added a new network update mechanism, which allows game compatibility records to be automatically downloaded from the OPL-CL service.
- SMB server can now be specified by its NetBIOS name.
- IP address configuration can be set automatically with DHCP, although it is still recommended to reserve an IP address for the PS2 in the network because the DHCP reservation will not be ever renewed while in-game.
- Renamed "Enable Delete and Rename" to "Enable Write Operations".
- Changed the delete and modify VMC controls to be disabled instead of hidden, when writes are disabled.
- ISO disc images no longer strictly need to be named in a special format. Simply put your ISO files in your CD and DVD folders and OPL will find them.
- Renamed compatibility modes to have actual names.
- Game history will now be updated; the "towers" behind the "SONY Computer Entertainment" boot screen should continue to grow.
- Added support for OTF fonts.
- Added support for fonts stored on the HDD unit (root of +OPL partition; `hdd0:+OPL/`) and USB device (root of device; `mass0:/`).

### GAME FIXES & COMPATIBILITY IMPROVEMENTS

- New patch: Choujikuu Yousai Macross
- New patch: Super Robot Wars IMPACT
- Drive state of `sceCdStandby` has been changed to PAUSE: Check iTV
- New patch: Ratchet and Clank: Up Your Arsenal
- New patch: The Oneechanbara
- New patch: The Oneechanpuruu
- New streaming mechanism for better playability: Various BEMANI games
- Initialization is performed for search functions: Lifeline

## Version 0.9.2

rev672

### CORE

- Merged OPL/OPLGSM codebase
- GSM Core 0.36.R - don't worry; 0.38 will be coming back better than ever!
- GSM Core no longer supports 576p, 1080p, Skip FMVs - this is temporary.
- GSM Core is now IGR and CodeBreaker/PS2rd compatible!
- GSM no longer included in Childproof builds.
- Unified Makefile builds from single source tree via `GSM=0/1` argument (ala VMC/No VMC)
- The integrated LibFreeType was removed, upgraded, and moved into the PS2SDK
- Upgraded LIBPNG, ATAD, HDPro, and DEV9 Module Code
- Added code for the power-off RPC, for older games. They should be compatible now.
- Added power-off processing code. Games should be able to power-off the console now.
- Optimzed CDVDMAN and CDVDFSV
- Support for PSX (DVR) units
- Built-in TLB reinitialization mechanism - no more EECORE hooking and patching.
- Added compatibility mode 7 - "IOP Threading Hack".
- Replaced SMAP driver.
- Modified SMSTCPIP.
- Ported a version of ETH Mode types from doctorxyz's OPLGSM.
- Retired the built-in kernel update for Protokernel consoles (SCPH-10000 and SCPH-15000).

### GUI

- New "Show GSM on Main Menu" toggle in "Settings" (GSM Builds Only)
- New "GSM Settings" on Main Menu - easier navigation! (GSM Builds Only)
- Fixed issue with HDLSERV and GSM Settings not showing up immediately.
- Full Ethernet controls - can disable Auto-Negotiation and force a mode.
- Some things were are worded differently as less words carry more freight.
- Removed redundant UDMA modes - PS2 will never handle UDMA 5 and UDMA 6.
- Updated SMB support to give better error messages.
- Network error codes changed slightly - 300 for connection errors, 301 for logon errors, 302 for ECHO isalive
  test failing, and 303 for share opening errors.

### COMPATIBILITY

- Kingdom Hearts 2 Final Mix (Gummi Fix)
- Baldar's Gate Series (HDD)
- Champions of Norrath (HDD)
- New Mode 7 fixes stuttering with games such as DDR and Pop'N Music (HDD ONLY!)

## Version 0.9

### Core

- various fixes
- added configurable USB delay (increase this value to avoid stucking on yellow or orange screen when using USB mode)
- added delay to CDVDMAN functions (initially for Shadow Heart 2)
- compatibility mode 7 which is unused now (remove useless code)
- update to comply with the latest PS2SDK
- added better cd tray emulation (fixes A2M games)
- fix for DVD9 games
- added HD Pro support

### GUI

- various fixes
- Disabled auto-refresh of game list by default
- layout adjustment
- added hidden options to be able to define your own device delay before loading ART/config files
- added skinnable start, select and action buttons
- language files update
- added "list share" feature: select one share from the list and connect it to display the games
- added ETH Prefix
- Support for Right-to-Left scripting (Hebrew, Arabic, Syriac, Tifinar, ... languages)
- automatically create the CFG folder
- Configuration related to DNAS/VMC/DMA/COMPAT are now saved in single per game files on each media
- added a delay before loading per-game config file (same as Art, to not spam when navigating very fast)
- hints now display either "Info" or "Run"
- added loading attributes from a per-game file
- added information page
- Mode setting (PAL/NTSC/Auto)
- Longer first-press delay for pads - more comfy controls on max repeat speed
- short ELF name in App list (looks better for most themes)
- Added option to specify the HDD spin down time out
- Added theme support for multiple fonts
- configurable IGR path (limited to 32 characters)
- switch default background mode to "Art"

## Version 0.8

### Core

- secure authentication for the SMB module (to enable security and write access)
- various SMB tweaks (NBSS keep-alive, small ingame speed-up)
- improved NAS support for more devices (WD MyBook, Digitus NAS, ...)
- added an embedded HDLServer into OPL to install HDD games
- various debugging output option (to help debug failing games)
- add compatibility for new external USB HDD with 1k/2k/4k cluster file
- add full compatibility for old PS2 consoles (10k JAP)
- ISO format added for USB too (still there is the 4Gb file limit, which is not present on SMB)
- new compatibility modes
- childproof mode (settings are locked)
- alternate startup mode, for loading/saving configuration files from USB and HDD (no need for MC in this case)
- added new menu to launch external ELF applications
- added VMC (Virtual Memory Card) support
- improved general compatibility (many specific games now working for the first time)

### GUI

- new multi-threaded and redesigned GUI
- support for Cover, Icon and Background Art
- skinnable interface using theme
- added "rename" and "delete" functionalities for games lists

## Version 0.7

- Improved network startups and various fixes
- Added internal HDD support (HDL format)
- Added the ability to choose the default menu (USB, NET, HDD games)
- Added the ability to use a valid disc ID for online games
- Added a fix for modchip freezing (maybe not all modchips)
- Many new game compatibility fixes
- Added IGR (In Game Reset) with a disable per game option
- Added Alphabetical Sorting
- Changed Settings categories
- Added page scrolling (R1/L1)
- Added support for user language files
- Network support added for PS3
- Zipped Theme support
- Added PCMCIA support for the 18K

## Version 0.6

- Switched to whole new IOP core
- Changed some compatibility modes effect
- Added compatibility for DVD9 layer1
- Improved overall speed for both SMB/USB
- Support for more embedded NAS devices
- Support for multiple partitions

## Version 0.5

- Added compatibility modes
- isofs/cdvdman now use disc type
- cdvdman now has streams
- Added network support
- Static interface available
- Added language support
- It works in PS3 with PS2 emulation by software

## Version 0.41

- Added theme support
- Now uses latest usb driver from svn

## Version 0.4

- New interface
- Core and drivers 100% open source

## Version 0.3

- Discontinued (open usb loader starts)

## Version 0.2b

- It uses a embedded free USBD module.
- Select video mode

## Version 0.2

- Replace USB Advance's reset function for a reset using "rom0:UDNL rom0:EELOADCNF" as argument.
- It works in PS3 with PS2 emulation by software

## Version 0.1

- Replaces ExtraeModulo() function instead of run after that.

## Version 0.0

- Initial version

</details>
