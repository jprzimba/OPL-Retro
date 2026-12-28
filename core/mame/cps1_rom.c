#include "cps1.h"

#include <stdlib.h>
#include <string.h>

#define CPS1_REQUIRED_MAIN 0x007u
#define CPS1_REQUIRED_GFX 0x7f8u
#define CPS1_REQUIRED_AUDIO 0xf800u
#define CPS1_REQUIRED_ALL (CPS1_REQUIRED_MAIN | CPS1_REQUIRED_GFX | CPS1_REQUIRED_AUDIO)

typedef struct
{
	uint32_t crc;
	uint8_t kind;
	uint8_t lane;
	uint32_t offset;
} cps1_rom_entry_t;

enum {
	CPS1_ROM_MAIN = 0,
	CPS1_ROM_GFX,
	CPS1_ROM_SOUND,
	CPS1_ROM_SAMPLE
};

static const cps1_rom_entry_t cps1_dino_roms[] = {
	{ 0x8f4e585e, CPS1_ROM_MAIN, 0, 0x000000 },
	{ 0x9278aa12, CPS1_ROM_MAIN, 0, 0x080000 },
	{ 0x66d23de2, CPS1_ROM_MAIN, 0, 0x100000 },
	{ 0x8da4f917, CPS1_ROM_GFX, 0, 0x000000 },
	{ 0x6c40f603, CPS1_ROM_GFX, 1, 0x000000 },
	{ 0x09c8fc2d, CPS1_ROM_GFX, 2, 0x000000 },
	{ 0x637ff38f, CPS1_ROM_GFX, 3, 0x000000 },
	{ 0x470befee, CPS1_ROM_GFX, 0, 0x200000 },
	{ 0x22bfb7a3, CPS1_ROM_GFX, 1, 0x200000 },
	{ 0xe7599ac4, CPS1_ROM_GFX, 2, 0x200000 },
	{ 0x211b4b15, CPS1_ROM_GFX, 3, 0x200000 },
	{ 0x605fdb0b, CPS1_ROM_SOUND, 0, 0x000000 },
	{ 0x60927775, CPS1_ROM_SAMPLE, 0, 0x000000 },
	{ 0x770f4c47, CPS1_ROM_SAMPLE, 0, 0x080000 },
	{ 0x2f273ffc, CPS1_ROM_SAMPLE, 0, 0x100000 },
	{ 0x2c67821d, CPS1_ROM_SAMPLE, 0, 0x180000 }
};

static uint32_t cps1_found_mask;
static int cps1_gfx_decoded;

uint32_t cps1_crc32(const uint8_t* data, uint32_t size) {
	uint32_t crc = 0xFFFFFFFFu;

	for (uint32_t i = 0; i < size; i++) {
		crc ^= data[i];
		for (int bit = 0; bit < 8; bit++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t) - (int32_t)(crc & 1u));
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

int cps1_alloc_roms(void) {
	if (g_cps1.main_rom == NULL) {
		g_cps1.main_rom = (uint8_t*)malloc(CPS1_MAIN_ROM_SIZE);
	}
	if (g_cps1.gfx_rom == NULL) {
		g_cps1.gfx_rom = (uint8_t*)malloc(CPS1_GFX_SIZE);
	}
	if (g_cps1.sound_rom == NULL) {
		g_cps1.sound_rom = (uint8_t*)malloc(CPS1_SOUND_ROM_SIZE);
	}
	if (g_cps1.sample_rom == NULL) {
		g_cps1.sample_rom = (uint8_t*)malloc(CPS1_SAMPLE_ROM_SIZE);
	}
	if (g_cps1.sound_opcodes == NULL) {
		g_cps1.sound_opcodes = (uint8_t*)malloc(CPS1_Z80_OPCODE_SIZE);
	}
	if ((g_cps1.main_rom == NULL) || (g_cps1.gfx_rom == NULL) || (g_cps1.sound_rom == NULL) || (g_cps1.sample_rom == NULL) || (g_cps1.sound_opcodes == NULL)) {
		cps1_free_roms();
		return -1;
	}
	g_cps1.main_rom_size = CPS1_MAIN_ROM_SIZE;
	g_cps1.gfx_rom_size = CPS1_GFX_SIZE;
	g_cps1.sound_rom_size = CPS1_SOUND_ROM_SIZE;
	g_cps1.sample_rom_size = CPS1_SAMPLE_ROM_SIZE;
	g_cps1.sound_opcodes_size = CPS1_Z80_OPCODE_SIZE;
	return 0;
}

void cps1_free_roms(void) {
	free(g_cps1.main_rom);
	free(g_cps1.gfx_rom);
	free(g_cps1.sound_rom);
	free(g_cps1.sample_rom);
	free(g_cps1.sound_opcodes);
	g_cps1.main_rom = NULL;
	g_cps1.gfx_rom = NULL;
	g_cps1.sound_rom = NULL;
	g_cps1.sample_rom = NULL;
	g_cps1.sound_opcodes = NULL;
	g_cps1.main_rom_size = 0;
	g_cps1.gfx_rom_size = 0;
	g_cps1.sound_rom_size = 0;
	g_cps1.sample_rom_size = 0;
	g_cps1.sound_opcodes_size = 0;
}

void cps1_romset_begin(void) {
	cps1_found_mask = 0;
	cps1_gfx_decoded = 0;
	if (g_cps1.main_rom != NULL) {
		memset(g_cps1.main_rom, 0xFF, g_cps1.main_rom_size);
	}
	if (g_cps1.gfx_rom != NULL) {
		memset(g_cps1.gfx_rom, 0x00, g_cps1.gfx_rom_size);
	}
	if (g_cps1.sound_rom != NULL) {
		memset(g_cps1.sound_rom, 0x00, g_cps1.sound_rom_size);
	}
	if (g_cps1.sample_rom != NULL) {
		memset(g_cps1.sample_rom, 0x00, g_cps1.sample_rom_size);
	}
	if (g_cps1.sound_opcodes != NULL) {
		memset(g_cps1.sound_opcodes, 0x00, g_cps1.sound_opcodes_size);
	}
}

static void cps1_load_main_rom(const uint8_t* data, uint32_t size, uint32_t offset) {
	uint32_t i;

	if ((offset + size) > CPS1_MAIN_ROM_SIZE) {
		return;
	}
	/* MAME ROM_LOAD16_WORD_SWAP: store each 16-bit word in 68k byte order. */
	for (i = 0; i + 1u < size; i += 2u) {
		g_cps1.main_rom[offset + i] = data[i + 1u];
		g_cps1.main_rom[offset + i + 1u] = data[i];
	}
	if (i < size) {
		g_cps1.main_rom[offset + i] = data[i];
	}
}

static void cps1_load_gfx_rom(const uint8_t* data, uint32_t size, uint32_t offset, uint32_t lane) {
	uint32_t groups = size / 2u;

	/* MAME ROM_LOAD64_WORD: 16-bit words spaced every 8 bytes. */
	for (uint32_t i = 0; i < groups; i++) {
		uint32_t dst = offset + i * 8u + lane * 2u;
		if ((dst + 1u) >= CPS1_GFX_SIZE) {
			break;
		}
		g_cps1.gfx_rom[dst] = data[i * 2u];
		g_cps1.gfx_rom[dst + 1u] = data[i * 2u + 1u];
	}
}

static void cps1_load_sound_rom(const uint8_t* data, uint32_t size) {
	if ((size != 0x20000u) || (g_cps1.sound_rom == NULL)) {
		return;
	}
	/* MAME ROM_LOAD 0x8000 at 0 + ROM_CONTINUE 0x18000 at 0x10000. */
	memcpy(g_cps1.sound_rom, data, 0x8000u);
	memcpy(g_cps1.sound_rom + 0x10000u, data + 0x8000u, 0x18000u);
}

int cps1_romset_add(const uint8_t* data, uint32_t size) {
	uint32_t crc;

	if ((data == NULL) || (g_cps1.main_rom == NULL) || (g_cps1.gfx_rom == NULL) || (g_cps1.sound_rom == NULL) || (g_cps1.sample_rom == NULL)) {
		return -1;
	}
	crc = cps1_crc32(data, size);
	for (uint32_t i = 0; i < (uint32_t)(sizeof(cps1_dino_roms) / sizeof(cps1_dino_roms[0])); i++) {
		const cps1_rom_entry_t* entry = &cps1_dino_roms[i];

		if (entry->crc != crc) {
			continue;
		}
		if (entry->kind == CPS1_ROM_MAIN) {
			if (size != 0x80000u) {
				return -1;
			}
			cps1_load_main_rom(data, size, entry->offset);
		} else if (entry->kind == CPS1_ROM_GFX) {
			if (size != 0x80000u) {
				return -1;
			}
			cps1_load_gfx_rom(data, size, entry->offset, entry->lane);
		} else if (entry->kind == CPS1_ROM_SOUND) {
			if (size != 0x20000u) {
				return -1;
			}
			cps1_load_sound_rom(data, size);
		} else {
			if (size != 0x80000u) {
				return -1;
			}
			memcpy(g_cps1.sample_rom + entry->offset, data, size);
		}
		cps1_found_mask |= (1u << i);
		return 1;
	}
	return 0;
}

int cps1_romset_finish(void) {
	if (cps1_found_mask != CPS1_REQUIRED_ALL) {
		return -1;
	}
	if (!cps1_gfx_decoded) {
		cps1_video_decode_gfx_rom();
		cps1_gfx_decoded = 1;
	}
	cps1_qsound_decode_opcodes();
	return 0;
}

uint32_t cps1_romset_found_mask(void) {
	return cps1_found_mask;
}

uint32_t cps1_romset_required_mask(void) {
	return CPS1_REQUIRED_ALL;
}
