#include "cps1.h"

#include <string.h>
#if defined(_EE)
	#include <timer.h>
#endif

Cps1State g_cps1;

static inline uint8_t cps1_wram_read8(uint32_t offset) {
	return g_cps1.workram[(offset ^ 1u) & 0xFFFFu];
}

static inline uint16_t cps1_wram_read16(uint32_t offset) {
	uint32_t i = offset & 0xFFFFu;

	if ((i & 1u) == 0u) {
		return *(const uint16_t*)(const void*)(g_cps1.workram + i);
	}
	return (uint16_t)(((uint16_t)cps1_wram_read8(i) << 8) | cps1_wram_read8((i + 1u) & 0xFFFFu));
}

static inline void cps1_wram_write8(uint32_t offset, uint8_t value) {
	g_cps1.workram[(offset ^ 1u) & 0xFFFFu] = value;
}

static inline void cps1_wram_write16(uint32_t offset, uint16_t value) {
	uint32_t i = offset & 0xFFFFu;

	if ((i & 1u) == 0u) {
		*(uint16_t*)(void*)(g_cps1.workram + i) = value;
		return;
	}
	cps1_wram_write8(i, (uint8_t)(value >> 8));
	cps1_wram_write8((i + 1u) & 0xFFFFu, (uint8_t)value);
}

int cps1_profile_enabled;
uint64_t cps1_profile_m68k;
uint64_t cps1_profile_z80;
uint64_t cps1_profile_dsp;

#define CPS1_CPU_CYCLES_PER_LINE 768
#define CPS1_SCANLINES 262
#define CPS1_VBLANK_LINE 240

enum {
	CPS1_EEPROM_RESET = 0,
	CPS1_EEPROM_WAIT_START,
	CPS1_EEPROM_WAIT_COMMAND,
	CPS1_EEPROM_READING_DATA,
	CPS1_EEPROM_WAIT_DATA,
	CPS1_EEPROM_WAIT_COMPLETION
};

static void cps1_eeprom_set_state(int state) {
	g_cps1.eeprom_state = (uint8_t)state;
	g_cps1.eeprom_do = (state == CPS1_EEPROM_READING_DATA) ? 0 : 1;
}

static void cps1_eeprom_execute_command(void) {
	uint32_t address = g_cps1.eeprom_accum & 0x7Fu;

	g_cps1.eeprom_addr = (uint8_t)address;
	g_cps1.eeprom_op = (uint8_t)((g_cps1.eeprom_accum >> 7) & 3u);
	g_cps1.eeprom_bits = 0;
	if (g_cps1.eeprom_op == 2u) {
		cps1_eeprom_set_state(CPS1_EEPROM_READING_DATA);
	} else if (g_cps1.eeprom_op == 1u) {
		cps1_eeprom_set_state(CPS1_EEPROM_WAIT_DATA);
	} else if (g_cps1.eeprom_op == 3u) {
		g_cps1.eeprom_data[address] = 0xFF;
		cps1_eeprom_set_state(CPS1_EEPROM_WAIT_COMPLETION);
	} else {
		switch ((address >> 5) & 3u) {
			case 1:
				for (int i = 0; i < 128; i++) {
					g_cps1.eeprom_data[i] = 0xFF;
				}
				break;
			case 2:
				for (int i = 0; i < 128; i++) {
					g_cps1.eeprom_data[i] = 0xFF;
				}
				break;
			default:
				break;
		}
		cps1_eeprom_set_state(CPS1_EEPROM_WAIT_COMPLETION);
	}
}

static void cps1_eeprom_write_data(void) {
	if ((g_cps1.eeprom_op == 1u) && (g_cps1.eeprom_addr < 128)) {
		g_cps1.eeprom_data[g_cps1.eeprom_addr] = (uint8_t)(g_cps1.eeprom_shift & 0xFFu);
	}
	cps1_eeprom_set_state(CPS1_EEPROM_WAIT_COMPLETION);
}

static void cps1_eeprom_cs_rising(void) {
	if (g_cps1.eeprom_state == CPS1_EEPROM_RESET) {
		cps1_eeprom_set_state(CPS1_EEPROM_WAIT_START);
	}
}

static void cps1_eeprom_cs_falling(void) {
	cps1_eeprom_set_state(CPS1_EEPROM_RESET);
}

static void cps1_eeprom_clk_rising(void) {
	switch (g_cps1.eeprom_state) {
		case CPS1_EEPROM_WAIT_START:
			if (g_cps1.eeprom_di != 0) {
				g_cps1.eeprom_bits = 0;
				g_cps1.eeprom_accum = 0;
				cps1_eeprom_set_state(CPS1_EEPROM_WAIT_COMMAND);
			}
			break;
		case CPS1_EEPROM_WAIT_COMMAND:
			g_cps1.eeprom_accum = (g_cps1.eeprom_accum << 1) | (uint32_t)g_cps1.eeprom_di;
			g_cps1.eeprom_bits++;
			if (g_cps1.eeprom_bits == 9u) {
				cps1_eeprom_execute_command();
			}
			break;
		case CPS1_EEPROM_READING_DATA: {
			int bit_index = g_cps1.eeprom_bits++;

			if ((bit_index & 7) == 0) {
				g_cps1.eeprom_shift = (uint32_t)g_cps1.eeprom_data[g_cps1.eeprom_addr & 0x7Fu] << 24;
			} else {
				g_cps1.eeprom_shift = (g_cps1.eeprom_shift << 1) | 1u;
			}
			g_cps1.eeprom_do = (uint8_t)((g_cps1.eeprom_shift >> 31) & 1u);
			break;
		}
		case CPS1_EEPROM_WAIT_DATA:
			g_cps1.eeprom_shift = (g_cps1.eeprom_shift << 1) | (uint32_t)g_cps1.eeprom_di;
			g_cps1.eeprom_bits++;
			if (g_cps1.eeprom_bits == 8u) {
				cps1_eeprom_write_data();
			}
			break;
		default:
			break;
	}
}

static void cps1_eeprom_write(uint16_t value) {
	uint8_t new_cs = (uint8_t)((value >> 7) & 1u);
	uint8_t new_clk = (uint8_t)((value >> 6) & 1u);
	uint8_t new_di = (uint8_t)(value & 1u);

	if ((g_cps1.eeprom_cs == 0) && (new_cs != 0)) {
		cps1_eeprom_cs_rising();
	} else if ((g_cps1.eeprom_cs != 0) && (new_cs == 0)) {
		cps1_eeprom_cs_falling();
	}
	g_cps1.eeprom_di = new_di;
	if ((new_cs != 0) && (g_cps1.eeprom_clk == 0) && (new_clk != 0)) {
		cps1_eeprom_clk_rising();
	}
	g_cps1.eeprom_clk = new_clk;
	g_cps1.eeprom_cs = new_cs;
}

static uint16_t cps1_dsw_read(uint32_t offset) {
	uint8_t in = 0xFF;

	switch (offset & 3u) {
		case 0:
			in = g_cps1.input_system;
			break;
		case 1:
			in = g_cps1.dsw[0];
			break;
		case 2:
			in = g_cps1.dsw[1];
			break;
		case 3:
			in = g_cps1.dsw[2];
			break;
		default:
			break;
	}
	return (uint16_t)(((uint16_t)in << 8) | 0xFFu);
}

uint8_t cps1_read8(uint32_t address) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr < CPS1_MAIN_ROM_SIZE) {
		if ((g_cps1.main_rom != NULL) && (addr < g_cps1.main_rom_size)) {
			return g_cps1.main_rom[addr ^ 1u];
		}
		return 0xFF;
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		uint16_t word = g_cps1.gfxram[(addr - 0x900000u) >> 1];
		return (addr & 1u) ? (uint8_t)word : (uint8_t)(word >> 8);
	}
	if (addr >= 0xFF0000u) {
		return cps1_wram_read8(addr - 0xFF0000u);
	}
	{
		uint16_t word = cps1_read16(addr & ~1u);
		return (addr & 1u) ? (uint8_t)word : (uint8_t)(word >> 8);
	}
}

uint16_t cps1_read16(uint32_t address) {
	uint32_t addr = address & 0xFFFFFFu;

	if (addr < CPS1_MAIN_ROM_SIZE) {
		if ((g_cps1.main_rom != NULL) && ((addr + 1u) < g_cps1.main_rom_size)) {
			if ((addr & 1u) == 0u) {
				return *(const uint16_t*)(const void*)(g_cps1.main_rom + addr);
			}
			return (uint16_t)(((uint16_t)g_cps1.main_rom[(addr ^ 1u) & 0xFFFFFFFFu] << 8) | g_cps1.main_rom[((addr + 1u) ^ 1u)]);
		}
		return 0xFFFF;
	}
	if ((addr >= 0x800000u) && (addr < 0x800008u)) {
		return g_cps1.input_players;
	}
	if ((addr >= 0x800018u) && (addr < 0x800020u)) {
		return cps1_dsw_read((addr - 0x800018u) >> 1);
	}
	if ((addr >= 0x800186u) && (addr < 0x800188u)) {
		return (uint16_t)(((uint16_t)g_cps1.input_extra << 8) | g_cps1.input_extra);
	}
	if ((addr >= 0x800100u) && (addr < 0x800140u)) {
		return g_cps1.cps_a_regs[(addr - 0x800100u) >> 1];
	}
	if ((addr >= 0x800140u) && (addr < 0x800180u)) {
		const Cps1MachineConfig* cfg = g_cps1.config;
		uint32_t offset = (addr - 0x800140u) >> 1;

		if (cfg != NULL) {
			if ((cfg->cpsb_addr >= 0) && (offset == (uint32_t)(cfg->cpsb_addr >> 1))) {
				return (uint16_t)cfg->cpsb_value;
			}
			if ((cfg->mult_result_lo >= 0) && (offset == (uint32_t)(cfg->mult_result_lo >> 1))) {
				uint32_t product = (uint32_t)g_cps1.cps_b_regs[cfg->mult_factor1 >> 1] * (uint32_t)g_cps1.cps_b_regs[cfg->mult_factor2 >> 1];

				return (uint16_t)product;
			}
			if ((cfg->mult_result_hi >= 0) && (offset == (uint32_t)(cfg->mult_result_hi >> 1))) {
				uint32_t product = (uint32_t)g_cps1.cps_b_regs[cfg->mult_factor1 >> 1] * (uint32_t)g_cps1.cps_b_regs[cfg->mult_factor2 >> 1];

				return (uint16_t)(product >> 16);
			}
		}
		return 0xFFFF;
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		return g_cps1.gfxram[(addr - 0x900000u) >> 1];
	}
	if ((addr >= 0xF00000u) && (addr <= 0xF0FFFFu)) {
		uint32_t offset = (addr - 0xF00000u) >> 1;

		if ((g_cps1.sound_raw != NULL) && (offset < CPS1_Z80_OPCODE_SIZE)) {
			return (uint16_t)(g_cps1.sound_raw[offset] | 0xFF00u);
		}
		return 0x0000;
	}
	if ((addr >= 0xF18000u) && (addr <= 0xF19FFFu)) {
		return (uint16_t)(g_cps1.qsound_shared[0][(addr - 0xF18000u) >> 1] | 0xFF00u);
	}
	if ((addr >= 0xF1C000u) && (addr <= 0xF1C007u)) {
		switch (addr & 6u) {
			case 0:
				return (uint16_t)(((uint16_t)g_cps1.input_p2 << 8) | g_cps1.input_p2);
			case 2:
				return (uint16_t)(((uint16_t)g_cps1.input_p3 << 8) | g_cps1.input_p3);
			case 4:
				return 0xFFFF;
			default:
				return (uint16_t)g_cps1.eeprom_do;
		}
	}
	if ((addr >= 0xF1E000u) && (addr <= 0xF1FFFFu)) {
		return (uint16_t)(g_cps1.qsound_shared[1][(addr - 0xF1E000u) >> 1] | 0xFF00u);
	}
	if (addr >= 0xFF0000u) {
		return cps1_wram_read16(addr - 0xFF0000u);
	}
	return 0xFFFF;
}

uint32_t cps1_read32(uint32_t address) {
	uint32_t hi = cps1_read16(address);
	uint32_t lo = cps1_read16(address + 2u);

	return (hi << 16) | lo;
}

void cps1_write8(uint32_t address, uint8_t value) {
	uint32_t addr = address & 0xFFFFFFu;

	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		uint32_t index = (addr - 0x900000u) >> 1;
		uint16_t word = g_cps1.gfxram[index];

		if (addr & 1u) {
			word = (uint16_t)((word & 0xFF00u) | value);
		} else {
			word = (uint16_t)((word & 0x00FFu) | ((uint16_t)value << 8));
		}
		g_cps1.gfxram[index] = word;
		return;
	}
	if (addr >= 0xFF0000u) {
		cps1_wram_write8(addr - 0xFF0000u, value);
		return;
	}
	{
		uint32_t aligned = addr & ~1u;
		uint16_t word = cps1_read16(aligned);

		if (addr & 1u) {
			word = (uint16_t)((word & 0xFF00u) | value);
		} else {
			word = (uint16_t)((word & 0x00FFu) | ((uint16_t)value << 8));
		}
		cps1_write16(aligned, word);
	}
}

void cps1_write16(uint32_t address, uint16_t value) {
	uint32_t addr = address & 0xFFFFFFu;

	if ((addr >= 0x800030u) && (addr < 0x800038u)) {
		return;
	}
	if ((addr >= 0x800100u) && (addr < 0x800140u)) {
		uint32_t offset = (addr - 0x800100u) >> 1;

		if (offset < 32u) {
			g_cps1.cps_a_regs[offset] = value;
			if (offset == 5u) {
				cps1_rebuild_palette();
			}
		}
		return;
	}
	if ((addr >= 0x800140u) && (addr < 0x800180u)) {
		uint32_t offset = (addr - 0x800140u) >> 1;

		if (offset < 32u) {
			g_cps1.cps_b_regs[offset] = value;
		}
		return;
	}
	if ((addr >= 0x800180u) && (addr < 0x8001A0u)) {
		/* Sound command latches (audio is not implemented in this stage). */
		return;
	}
	if ((addr >= 0x900000u) && (addr <= 0x92FFFFu)) {
		g_cps1.gfxram[(addr - 0x900000u) >> 1] = value;
		return;
	}
	if ((addr >= 0xF18000u) && (addr <= 0xF19FFFu)) {
		g_cps1.qsound_shared[0][(addr - 0xF18000u) >> 1] = (uint8_t)(value & 0xFFu);
		return;
	}
	if ((addr >= 0xF1C000u) && (addr <= 0xF1C007u)) {
		switch (addr & 6u) {
			case 4:
				return;
			case 6:
				cps1_eeprom_write(value);
				break;
			default:
				break;
		}
		return;
	}
	if ((addr >= 0xF1E000u) && (addr <= 0xF1FFFFu)) {
		g_cps1.qsound_shared[1][(addr - 0xF1E000u) >> 1] = (uint8_t)(value & 0xFFu);
		return;
	}
	if (addr >= 0xFF0000u) {
		cps1_wram_write16(addr - 0xFF0000u, value);
		return;
	}
}

void cps1_write32(uint32_t address, uint32_t value) {
	cps1_write16(address, (uint16_t)(value >> 16));
	cps1_write16(address + 2u, (uint16_t)value);
}

void cps1_set_input(uint8_t in0, uint16_t in1, uint8_t in2, uint8_t in3, uint8_t extra) {
	g_cps1.input_system = in0;
	g_cps1.input_players = in1;
	g_cps1.input_p2 = in2;
	g_cps1.input_p3 = in3;
	g_cps1.input_extra = extra;
}

void cps1_reset(void) {
	memset(g_cps1.workram, 0, sizeof(g_cps1.workram));
	memset(g_cps1.gfxram, 0, sizeof(g_cps1.gfxram));
	memset(g_cps1.cps_a_regs, 0, sizeof(g_cps1.cps_a_regs));
	memset(g_cps1.cps_b_regs, 0, sizeof(g_cps1.cps_b_regs));
	memset(g_cps1.obj_buf, 0, sizeof(g_cps1.obj_buf));
	memset(g_cps1.qsound_shared, 0, sizeof(g_cps1.qsound_shared));
	memset(g_cps1.palette_rgb, 0, sizeof(g_cps1.palette_rgb));
	g_cps1.qsound_shared[0][0xFFF] = 0x77;

	g_cps1.cps_a_regs[0] = 0x9200;
	g_cps1.cps_a_regs[1] = 0x9000;
	g_cps1.cps_a_regs[2] = 0x9040;
	g_cps1.cps_a_regs[3] = 0x9080;
	g_cps1.cps_a_regs[4] = 0x9100;

	g_cps1.input_system = 0xFF;
	g_cps1.input_players = 0xFFFF;
	g_cps1.input_p2 = 0xFF;
	g_cps1.input_p3 = 0xFF;
	g_cps1.input_extra = 0xFF;
	g_cps1.dsw[0] = 0xFF;
	g_cps1.dsw[1] = 0xFF;
	g_cps1.dsw[2] = 0xFF;

	g_cps1.eeprom_cs = 0;
	g_cps1.eeprom_clk = 0;
	g_cps1.eeprom_di = 0;
	g_cps1.eeprom_do = 1;
	g_cps1.eeprom_state = CPS1_EEPROM_RESET;
	g_cps1.eeprom_bits = 0;
	g_cps1.eeprom_addr = 0;
	g_cps1.eeprom_op = 0;
	g_cps1.eeprom_accum = 0;
	g_cps1.eeprom_shift = 0;
	memset(g_cps1.eeprom_data, 0xFF, sizeof(g_cps1.eeprom_data));
	g_cps1.frame_count = 0;
	g_cps1.fault = 0;

	cps1_video_reset();
	cps1_m68k_reset();
	cps1_qsound_reset();
}

void cps1_run_frame(void) {
#ifdef _EE
	int profile = cps1_profile_enabled;
#endif
	for (int line = 0; line < CPS1_SCANLINES; line++) {
#ifdef _EE
		uint64_t t0 = profile ? GetTimerSystemTime() : 0;
#endif
		if (line == CPS1_VBLANK_LINE) {
			cps1_update_video_bases();
			cps1_latch_sprites();
			cps1_m68k_set_irq(2);
		}
		cps1_m68k_run(CPS1_CPU_CYCLES_PER_LINE);
#ifdef _EE
		if (profile) {
			uint64_t now = GetTimerSystemTime();
			cps1_profile_m68k += now - t0;
			t0 = now;
		}
#endif
		cps1_qsound_run_cycles((CPS1_CPU_CYCLES_PER_LINE * 8) / 12);
#ifdef _EE
		if (profile) {
			cps1_profile_z80 += GetTimerSystemTime() - t0;
		}
#endif
		if (g_cps1.cpu.fault) {
			g_cps1.fault = 1;
			break;
		}
	}
#ifdef _EE
	{
		uint64_t t0 = profile ? GetTimerSystemTime() : 0;
		cps1_qsound_end_frame();
		if (profile) {
			cps1_profile_dsp += GetTimerSystemTime() - t0;
		}
	}
#else
	cps1_qsound_end_frame();
#endif
	g_cps1.frame_count++;
}
